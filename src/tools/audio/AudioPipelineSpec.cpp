#include "audio/AudioService.h"
#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/devices/OutputDevicePolicy.h"
#include "audio/offline/OfflineAudioRenderer.h"
#include "audio/playback/PlaybackSession.h"
#include "audio/playback/SfxScheduler.h"
#include "audio/runtime/AudioThread.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QEventLoop>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

#include "bass.h"
#include "bassmix.h"

namespace {

using namespace miacode::audio;

constexpr int kSampleRate = 48000;
constexpr int kBlockFrames = 4800; // 0.1s at 48 kHz
constexpr int kWavHeaderBytes = 44;

struct SpecContext {
    QTextStream& out;
    int failures = 0;

    void expect(bool condition, const char* label) {
        out << (condition ? "[PASS] " : "[FAIL] ") << label << Qt::endl;
        if (!condition) {
            ++failures;
        }
    }
};

bool writeConstantMonoWav(const QString& path, quint32 sampleCount, qint16 amplitude) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    QDataStream wav(&file);
    wav.setByteOrder(QDataStream::LittleEndian);

    const quint32 dataBytes = sampleCount * sizeof(qint16);
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + dataBytes);
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << quint32(kSampleRate) << quint32(kSampleRate * 2)
        << quint16(2) << quint16(16);
    wav.writeRawData("data", 4);
    wav << dataBytes;

    for (quint32 i = 0; i < sampleCount; ++i) {
        wav << amplitude;
    }
    return true;
}

bool writeMinimalChart(const QString& path) {
    QFile chart(path);
    if (!chart.open(QIODevice::WriteOnly)) {
        return false;
    }
    chart.write("&title=AudioPipelineSpec\n&first=0\n&inote_1=(120){4}1,2,3,4,E\n");
    return true;
}

int findFirstAudibleFrame(const std::vector<float>& stereoPcm) {
    const auto it = std::find_if(stereoPcm.begin(), stereoPcm.end(),
                                 [](float sample) { return std::abs(sample) > 0.01f; });
    return static_cast<int>(std::distance(stereoPcm.begin(), it) / 2);
}

int runVoiceDeviceIsolation(const QString& trackPath, QTextStream& out) {
    SpecContext spec{out};
    // Keep this native device setup separate from the production runtime configuration.
    if (!BASS_Init(-1, kSampleRate, 0, nullptr, nullptr)) {
        return 77;
    }
    const DWORD outputDevice = BASS_GetDevice();
    const auto releaseOutput = qScopeGuard([&] {
        BASS_SetDevice(outputDevice);
        BASS_Free();
    });

    const HSTREAM master = BASS_Mixer_StreamCreate(
        kSampleRate, 2, BASS_STREAM_DECODE | BASS_SAMPLE_FLOAT | BASS_MIXER_NONSTOP);
    if (master == 0 || !BASS_Init(0, kSampleRate, BASS_DEVICE_NOSPEAKER, nullptr, nullptr)) {
        return 1;
    }
    const auto releaseDecode = qScopeGuard([] {
        if (BASS_SetDevice(0)) {
            BASS_Free();
        }
    });

    BassVoice music;
    BassVoice sound;
    const auto asset = AudioAsset::load(trackPath, false);
    spec.expect(music.open(asset, master, true) && sound.open(asset, master, false),
                "music and sound voices open while the decode device is selected");
    spec.expect(BASS_GetDevice() == 0, "voice creation restores the caller's decode device selection");
    spec.expect(BASS_ChannelGetDevice(music.sourceHandle()) == outputDevice
                    && BASS_ChannelGetDevice(sound.sourceHandle()) == outputDevice,
                "music and sound voices belong to their master output device");

    BASS_SetDevice(0);
    BASS_Free();
    spec.expect(music.trigger(1.0) && sound.trigger(1.0),
                "releasing the waveform decode device preserves both playback voices");
    std::vector<float> pcm(kBlockFrames * 2);
    const DWORD rendered = BASS_ChannelGetData(master, pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
    spec.expect(rendered == pcm.size() * sizeof(float) && findFirstAudibleFrame(pcm) < kBlockFrames,
                "the playback mixer remains audible after waveform device teardown");
    return spec.failures == 0 ? 0 : 1;
}

void testVoiceDeviceIsolation(SpecContext& spec, const QString& trackPath) {
    QProcess process;
    process.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--voice-device-isolation"), trackPath});
    if (!process.waitForFinished(5000)) {
        process.kill();
        process.waitForFinished();
        spec.expect(false, "voice device isolation finishes within its deadline");
        return;
    }
    if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 77) {
        spec.out << "[SKIP] a second native device is unavailable for voice isolation" << Qt::endl;
        return;
    }
    spec.out << process.readAllStandardOutput();
    spec.out << process.readAllStandardError();
    spec.expect(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
                "waveform device teardown remains isolated from music and sound playback");
}

int measureScheduledOnsetFrame(const QString& trackPath, double triggerSecond) {
    BassMixer mixer;
    if (!mixer.openDecode()) {
        return -1;
    }

    BassVoice voice;
    if (!voice.open(AudioAsset::load(trackPath, false), mixer.handle(), false)) {
        return -1;
    }

    SfxScheduler scheduler;
    {
        const BassMixer::Lock lock(mixer);
        if (!scheduler.installSyncsLocked(mixer, {0.0, 1.0, 0, mixer.bytesPerSecond()},
                                          {{triggerSecond, &voice, false, true, 1.0, 0.0}})) {
            return -1;
        }
    }

    std::vector<float> pcm(kBlockFrames * 2);
    BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
    return findFirstAudibleFrame(pcm);
}

void testSfxScheduleWindow(SpecContext& spec, const QString& trackPath) {
    BassMixer mixer;
    BassVoice voice;
    spec.expect(mixer.openDecode() && voice.open(AudioAsset::load(trackPath, false), mixer.handle(), false),
                "windowed scheduling uses a decoded voice");
    SfxScheduler scheduler;
    const ClockMapping clock{0.0, 1.0, mixer.decodePosition(), mixer.bytesPerSecond()};
    const std::vector<ScheduledVoiceAction> actions{
        {0.02, &voice}, {0.12, &voice}, {0.22, &voice}, {0.32, &voice}, {0.42, &voice}};
    {
        const BassMixer::Lock lock(mixer);
        spec.expect(scheduler.installSyncsLocked(mixer, clock, actions, clock.mixerBytePositionAt(0.1))
                        && !scheduler.needsExtension(clock.mixerBytePositionAt(0.1))
                        && scheduler.needsExtension(clock.mixerBytePositionAt(0.2)),
                    "only the initial window is armed");
    }
    std::vector<float> block(kBlockFrames * 2);
    const auto renderBlock = [&] {
        const auto bytes = static_cast<DWORD>(block.size() * sizeof(float));
        spec.expect(BASS_ChannelGetData(mixer.handle(), block.data(), bytes) == bytes,
                    "the mixer advances one scheduling block");
    };
    renderBlock();
    spec.expect(scheduler.triggeredActionCount() == 1, "the initial window fires once");
    {
        const BassMixer::Lock lock(mixer);
        spec.expect(scheduler.extendLocked(mixer.decodePosition(), clock.mixerBytePositionAt(0.4)),
                    "the next window attaches to the running mixer");
    }
    renderBlock();
    renderBlock();
    spec.expect(scheduler.triggeredActionCount() == 3, "extending preserves exact event order and count");
    scheduler.cancel();
    renderBlock();
    renderBlock();
    spec.expect(scheduler.triggeredActionCount() == 3, "cancel retires armed and future events together");
}

void testDenseSfxScheduling(SpecContext& spec, const QString& trackPath) {
    BassMixer mixer;
    spec.expect(mixer.openDecode(), "offline mixer uses the independent decode device");

    BassVoice voice;
    spec.expect(voice.open(AudioAsset::load(trackPath, false), mixer.handle(), false),
                "prepared voice attaches");

    SfxScheduler scheduler;
    std::vector<ScheduledVoiceAction> actions;
    actions.reserve(64);
    for (int index = 0; index < 64; ++index) {
        actions.push_back({0.020 + index / static_cast<double>(kSampleRate), &voice, false, true, 1.0, 0.0});
    }

    {
        const BassMixer::Lock lock(mixer);
        spec.expect(scheduler.installSyncsLocked(
                        mixer, {0.0, 1.0, mixer.decodePosition(), mixer.bytesPerSecond()}, actions),
                    "dense events arm before mixing starts");
    }

    std::vector<float> pcm(kBlockFrames * 2);
    const DWORD bytesRead =
        BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
    spec.expect(bytesRead == pcm.size() * sizeof(float),
                "mixer produces the requested block without GUI ticks");
    spec.expect(scheduler.triggeredActionCount() == 64, "every event in one dense block fires independently");

    const int onsetFrame = findFirstAudibleFrame(pcm);
    spec.out << "onset_frame=" << onsetFrame << Qt::endl;
    spec.expect(onsetFrame >= 960 && onsetFrame < 1100,
                "dense retriggers stay inside their scheduled output block");

    scheduler.cancel();
    {
        const BassMixer::Lock lock(mixer);
        voice.pause();
    }

    const quint64 countBeforeDrain = scheduler.triggeredActionCount();
    BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
    spec.expect(scheduler.triggeredActionCount() == countBeforeDrain,
                "cancellation retires all callback storage before reuse");
}

void testSameFrameVoiceHandoff(SpecContext& spec, const QString& trackPath) {
    BassMixer mixer;
    BassVoice voice;
    if (!mixer.openDecode() || !voice.open(AudioAsset::load(trackPath, false), mixer.handle(), false)) {
        spec.expect(false, "the handoff test opens a shared voice");
        return;
    }

    SfxScheduler scheduler;
    {
        const BassMixer::Lock lock(mixer);
        spec.expect(voice.trigger(1.0), "the original voice starts before the handoff");
        spec.expect(scheduler.installSyncsLocked(
                        mixer, {0.0, 1.0, mixer.decodePosition(), mixer.bytesPerSecond()},
                        {{0.020, &voice, true, true, 1.0, 0.0},
                         {0.020 + 0.25 / kSampleRate, &voice, false, true, 1.0, 0.0}}),
                    "the pause and trigger round to one scheduled frame");
    }

    std::vector<float> pcm(kBlockFrames * 2);
    BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
    spec.expect(scheduler.triggeredActionCount() == 2 && voice.isPlaying()
                    && std::abs(pcm[(kBlockFrames - 1) * 2]) > 0.01f,
                "the new voice stays audible when two touchhold segments share a mixer frame");
}

void testResamplerSampleOffset(SpecContext& spec, const QString& trackPath) {
    const int immediateOnset = measureScheduledOnsetFrame(trackPath, 0.0);
    const int delayedOnset = measureScheduledOnsetFrame(trackPath, 0.020);
    spec.out << "immediate_onset=" << immediateOnset << " delayed_onset=" << delayedOnset << Qt::endl;
    spec.expect(immediateOnset >= 0 && delayedOnset - immediateOnset == 960,
                "scheduled sound keeps the exact sample offset through the resampler");
}

void testOutputRouteChange(SpecContext& spec) {
    using namespace device_change;
    const auto speakers = QStringLiteral("speakers");
    const auto headphones = QStringLiteral("headphones");
    spec.expect(!shouldInvalidateOutputRoute(Change::DefaultOutputChanged, headphones, {}, headphones),
                "a late default notification keeps the prewarmed endpoint");
    spec.expect(shouldInvalidateOutputRoute(Change::DefaultOutputChanged, headphones, {}, speakers),
                "a different default endpoint interrupts playback");
    spec.expect(!shouldInvalidateOutputRoute(Change::DefaultOutputChanged, headphones, speakers, speakers),
                "an explicit endpoint survives an unrelated default change");
    spec.expect(shouldInvalidateOutputRoute(Change::OutputListChanged, headphones, speakers, speakers),
                "device renumbering invalidates the active route");
}

void testLiveOutputWakeup(SpecContext& spec) {
    BassMixer output;
    if (!output.open()) {
        spec.out << "[SKIP] physical output wake-up requires an available device" << Qt::endl;
        return;
    }

    spec.expect(BASS_ChannelPause(output.handle()) != FALSE && !output.isRunning(),
                "a live output can enter the idle paused state without freeing its assets");
    spec.expect(output.ensureRunning(), "explicit playback revalidates and resumes an idle output");
}

void testSessionTransportAndRecovery(SpecContext& spec, const QString& chartPath) {
    std::vector<float> pcm(kBlockFrames * 2);

    PlaybackSession session(PlaybackSession::OutputMode::Decode);
    session.setChartPath(chartPath);
    session.reloadAssets({});
    spec.expect(session.outputAvailable() && session.hasMusic(),
                "session prepares normalized music on BASS_FX");

    session.startPlayback(0.0, false, 1.0);
    spec.expect(session.renderFrames(pcm.data(), kBlockFrames) == kBlockFrames, "session renders music");

    const auto pause = session.pausePlayback(0.125);
    spec.expect(std::abs(pause.pauseSecond - 0.1) < 0.0001, "pause captures the common mixer chart position");

    const double musicBefore = session.musicChartPosition();
    TimelineNoteMarker marker;
    marker.type = QStringLiteral("tap");
    marker.second = 0.8;
    const QVector<TimelineNoteMarker> notes{marker};

    session.configureTimeline(notes, 1.0, {});
    PreviewTimingSettings adjustedTiming;
    adjustedTiming.answerOffsetSeconds = 0.01;
    session.configureTimeline(notes, 1.0, adjustedTiming);
    spec.expect(session.chartPosition() == pause.pauseSecond && session.musicChartPosition() == musicBefore,
                "chart and timing configuration preserve the retained native pause position");

    for (int block = 0; block < 100; ++block) {
        session.renderFrames(pcm.data(), kBlockFrames);
    }
    spec.expect(std::abs(session.musicChartPosition() - musicBefore) < 0.0001,
                "an extended paused mixer never consumes the retained music source");

    session.resumePlayback(0.125);
    session.renderFrames(pcm.data(), kBlockFrames);
    spec.expect(std::abs(session.chartPosition() - 0.2) < 0.0001,
                "resume reanchors the unchanged source and schedule together");

    session.seekPlayback(0.5, true);
    session.changePlaybackRate(0.5, 0.5);
    session.renderFrames(pcm.data(), kBlockFrames);
    spec.out << "half_rate_chart=" << session.chartPosition() << " music=" << session.musicChartPosition()
             << Qt::endl;
    spec.expect(std::abs(session.chartPosition() - 0.55) < 0.0001,
                "seek and live tempo changes share the mixer anchor");

    session.pausePlayback();
    session.resetPlayback(0.75);
    session.configureTimeline(notes, 0.5, adjustedTiming);
    spec.expect(session.resumePlayback() == 0.75,
                "an explicit paused seek remains authoritative after timeline configuration");

    session.renderFrames(pcm.data(), kBlockFrames);
    spec.expect(std::abs(session.chartPosition() - 0.8) < 0.0001,
                "retained resume advances from the explicitly selected audio position");

    session.pausePlayback();
    session.invalidateOutputDevice();
    session.resumePlayback();
    spec.expect(session.outputAvailable() && session.isMusicRunning(),
                "an explicit resume rebuilds output from retained immutable assets");
}

void testPausedNavigationOverridesAnchor(SpecContext& spec, const QString& chartPath) {
    std::vector<float> pcm(kBlockFrames * 2);

    PlaybackSession session(PlaybackSession::OutputMode::Decode);
    session.setChartPath(chartPath);
    session.reloadAssets({});
    session.startPlayback(0.2, false, 1.0);
    session.renderFrames(pcm.data(), kBlockFrames);

    session.pausePlayback(0.325);
    session.setPlaybackRate(0.5);
    spec.expect(std::abs(session.resumePlayback(0.325) - 0.3) < 0.0001,
                "paused tempo changes retain the relation between host and native pause positions");

    session.pausePlayback(0.325);
    spec.expect(session.resumePlayback(1.0) == 1.0,
                "moving the paused timeline overrides the old native pause position");

    session.renderFrames(pcm.data(), kBlockFrames);
    spec.expect(std::abs(session.chartPosition() - 1.05) < 0.0001,
                "music and the sound program advance from the moved playhead");
}

void testHealthSamplingAcrossRates(SpecContext& spec, const QString& chartPath) {
    std::vector<float> pcm(kBlockFrames * 2);

    for (const double rate : {0.25, 0.5, 1.0, 2.0}) {
        PlaybackSession session(PlaybackSession::OutputMode::Decode);
        session.setChartPath(chartPath);
        session.reloadAssets({});
        session.startPlayback(0.25, false, rate);

        const auto baseline = session.sampleHealth();
        for (int block = 0; block < 5; ++block) {
            session.renderFrames(pcm.data(), kBlockFrames);
            const auto sample = session.sampleHealth();
            const double expectedPosition = 0.25 + (block + 1) * 0.1 * rate;
            spec.expect(sample.continuityEpoch == baseline.continuityEpoch
                            && std::abs(session.chartPosition() - expectedPosition) < 0.0001,
                        "health sampling preserves continuous playback at each supported tempo");
        }
    }
}

void testPlaybackPastMusicEnd(SpecContext& spec, const QString& chartPath) {
    PlaybackSession session(PlaybackSession::OutputMode::Decode);
    session.setChartPath(chartPath);
    session.reloadAssets({});

    for (const double second : {2.0, 2.05}) {
        try {
            session.seekPlayback(second, true);
            std::vector<float> pcm(kBlockFrames * 2);
            const int rendered = session.renderFrames(pcm.data(), kBlockFrames);
            spec.expect(session.outputAvailable() && !session.isMusicRunning()
                            && rendered == kBlockFrames && session.chartPosition() > second,
                        "the mixer keeps advancing at and past the end of music");
        } catch (const std::exception& error) {
            spec.out << error.what() << Qt::endl;
            spec.expect(false, "seeking beyond music prepares the remaining chart");
        }
    }

    session.seekPlayback(0.5, true);
    spec.expect(session.isMusicRunning(), "seeking back into the track resumes music");
}

void testSilentPlaybackSession(SpecContext& spec, const QString& chartPath) {
    PlaybackSession session(PlaybackSession::OutputMode::Silent);
    session.setChartPath(chartPath);
    session.reloadAssets({});

    const double preparedSecond = session.preparePlayback(0.75, false, 1.0);
    session.commitPlayback();
    spec.expect(!session.outputAvailable() && preparedSecond == 0.75,
                "unavailable output still prepares and commits a silent transport");

    session.resetPlayback(1.0);
    spec.expect(session.resumePlayback() == 1.0,
                "silent playback retains explicit pause and resume coordinates");
}

void testPreparedPlaybackDeviceCutoff(SpecContext& spec, const QString& chartPath) {
    auto cutoff = std::make_shared<BassOutputCutoff>();
    PlaybackSession session(AudioOutputMode::Decode, cutoff);
    session.setChartPath(chartPath);
    session.reloadAssets({});
    session.setPlaybackGeneration(1);
    session.preparePlayback(0.25, false, 1.0);

    cutoff->setPlaybackBoundary(2);
    session.commitPlayback();
    std::vector<float> pcm(kBlockFrames * 2);
    session.renderFrames(pcm.data(), kBlockFrames);
    spec.expect(!session.isMusicRunning() && session.lastCommitMonotonicNs() == 0
                    && findFirstAudibleFrame(pcm) == kBlockFrames,
                "a cutoff between prepare and commit keeps the old playback silent");

    session.seekPlayback(0.5, true);
    session.reloadAssets({});
    session.resumePlayback(0.5);
    spec.expect(!session.outputAvailable() && !session.isMusicRunning(),
                "old seeks, reloads and resumes keep the cutoff boundary closed");

    session.setPlaybackGeneration(3);
    session.startPlayback(0.75, false, 1.0);
    session.renderFrames(pcm.data(), kBlockFrames);
    spec.expect(session.outputAvailable() && session.isMusicRunning()
                    && findFirstAudibleFrame(pcm) < kBlockFrames,
                "a new explicit playback request recovers audible output after the cutoff");
}

void testInFlightDeviceCutoff(SpecContext& spec, const QString& chartPath) {
    auto cutoff = std::make_shared<BassOutputCutoff>();
    std::mutex mutex;
    std::condition_variable completedCv;
    QHash<quint64, AudioCompletion> completions;
    bool seekMusicRunning = true;
    AudioThread* workerPointer = nullptr;
    AudioThread worker(AudioOutputMode::Decode, cutoff, [&](const AudioCompletion& completion) {
        const std::lock_guard lock(mutex);
        completions.insert(completion.identity.sequence, completion);
        if (completion.kind == CommandKind::SeekRetained) {
            seekMusicRunning = workerPointer->snapshot().musicRunning;
        }
        completedCv.notify_all();
    });
    workerPointer = &worker;

    const auto awaitCompletion = [&](quint64 sequence) {
        std::unique_lock lock(mutex);
        const bool completed = completedCv.wait_for(lock, std::chrono::seconds(3), [&] {
            return completions.contains(sequence);
        });
        spec.expect(completed, "device-cutoff race publishes its command completion");
        AudioCompletion result = completions.value(sequence);
        result.success = completed && result.success;
        return result;
    };

    AudioCommand load;
    load.kind = CommandKind::ReloadAssets;
    load.identity = {0, 1, 1, 1};
    load.payload = ReloadAssetsRequest{chartPath, true, {}};
    spec.expect(awaitCompletion(worker.post(load).sequence).success,
                "the cutoff race starts with a loaded music source");

    WorkerPostResult seekPost;
    WorkerPostResult cutoffPost;
    {
        // Hold the native wakeup boundary while the worker enters its seek.
        const BassOutputCutoff::ResumeGuard guard(*cutoff, 2);
        AudioCommand seek;
        seek.kind = CommandKind::SeekRetained;
        seek.identity = {0, 2, 1, 1};
        seek.payload = SeekRequest{0.5, true};
        seekPost = worker.post(std::move(seek));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));

        AudioCommand pause;
        pause.kind = CommandKind::DeviceChangePause;
        pause.identity = {0, 3, 1, 1, 1, 1};
        pause.payload = PauseRequest{0.5, false};
        cutoffPost = worker.postDeviceChangePauseBarrier(std::move(pause));
    }
    spec.expect(seekPost.accepted && cutoffPost.accepted,
                "the running seek and subsequent device cutoff are both accepted");
    const auto seekResult = awaitCompletion(seekPost.sequence);
    spec.expect(!seekResult.success && seekResult.error == CommandError::Stale && !seekMusicRunning,
                "the cutoff retires the old seek without publishing a successful music start");
    spec.expect(awaitCompletion(cutoffPost.sequence).success && !worker.snapshot().outputAvailable,
                "the device barrier releases the old output after retiring the seek");

    AudioCommand resume;
    resume.kind = CommandKind::ResumeRetained;
    resume.identity = {0, 4, 1, 2};
    resume.payload = PositionRequest{0.75};
    spec.expect(awaitCompletion(worker.post(std::move(resume)).sequence).success
                    && worker.snapshot().musicRunning,
                "explicit playback after the barrier creates a working music output");
}

void testOfflineRendererIsolation(SpecContext& spec, const QTemporaryDir& directory, const QString& chartPath,
                                  const QString& trackPath) {
    std::vector<float> pcm(kBlockFrames * 2);

    PlaybackSession live(PlaybackSession::OutputMode::Decode);
    live.setChartPath(chartPath);
    live.reloadAssets({});
    live.startPlayback(0.0, false, 1.0);
    live.renderFrames(pcm.data(), kBlockFrames);

    OfflineAudioRenderer renderer;
    const auto renderClip = [&](double offset, const QString& fileName) -> QByteArray {
        OfflineMixPlan plan;
        plan.durationSeconds = 0.2;
        plan.clips.push_back({trackPath, offset, 0.0, 0.1, 0.5, 0.0, 0.0, false, QStringLiteral("spec")});

        const QString outputPath = directory.filePath(fileName);
        QString error;
        spec.expect(renderer.renderToWav(plan, outputPath, &error),
                    "offline renderer completes a scheduled clip");

        QFile wavFile(outputPath);
        return wavFile.open(QIODevice::ReadOnly) ? wavFile.readAll() : QByteArray();
    };

    const QByteArray immediate = renderClip(0.0, QStringLiteral("immediate.wav"));
    const QByteArray delayed = renderClip(0.05, QStringLiteral("delayed.wav"));
    spec.expect(delayed.size() == kWavHeaderBytes + 9600 * 2 * 2,
                "offline WAV has the exact frame-aligned output length");

    const auto findWavOnsetFrame = [](const QByteArray& wavData) {
        for (int offset = kWavHeaderBytes; offset + 3 < wavData.size(); offset += 4) {
            if (std::abs(qFromLittleEndian<qint16>(wavData.constData() + offset)) > 100) {
                return (offset - kWavHeaderBytes) / 4;
            }
        }
        return -1;
    };
    spec.expect(findWavOnsetFrame(delayed) - findWavOnsetFrame(immediate) == 2400,
                "offline scheduling preserves the exact relative sample offset");

    const int middleOffset = kWavHeaderBytes + 4800 * 4;
    spec.expect(delayed.size() > middleOffset + 1
                    && std::abs(qFromLittleEndian<qint16>(delayed.constData() + middleOffset) - 4000) <= 2,
                "offline mixing preserves the established clip gain");

    live.renderFrames(pcm.data(), kBlockFrames);
    spec.expect(std::abs(live.chartPosition() - 0.2) < 0.0001,
                "offline export neither advances nor releases a live audio session");

    OfflineMixPlan invalidPlan;
    invalidPlan.durationSeconds = std::numeric_limits<double>::quiet_NaN();
    QString error;
    spec.expect(!renderer.renderToWav(invalidPlan, directory.filePath(QStringLiteral("invalid.wav")), &error)
                    && !error.isEmpty(),
                "invalid offline requests report an explicit failure");
    spec.expect(!renderClip(0.0, QStringLiteral("retried.wav")).isEmpty(),
                "offline rendering remains usable after a failed request");

    OfflineMixPlan introPlan;
    introPlan.durationSeconds = 0.2;
    introPlan.clips.push_back({trackPath, 0.05, 0.0, 0.1, 0.5, 0.0, 0.0, false, QStringLiteral("main")});
    introPlan.clips.push_back({trackPath, 0.0, 2.5, 0.2, 1.0, 0.0, 0.0, true, QStringLiteral("intro"),
                              PastEndPolicy::Skip});
    const QString introOutput = directory.filePath(QStringLiteral("intro-past-end.wav"));
    spec.expect(renderer.renderToWav(introPlan, introOutput, &error),
                "a normalized intro may start past the source end");
    QFile introWav(introOutput);
    spec.expect(introWav.open(QIODevice::ReadOnly) && introWav.readAll() == delayed,
                "the skipped intro leaves the remaining audio intact");
    introWav.close();

    introPlan.clips.last().pastEndPolicy = PastEndPolicy::Fail;
    error.clear();
    spec.expect(!renderer.renderToWav(introPlan, introOutput, &error) && !error.isEmpty(),
                "a required clip past the source end reports a mixing error");
}

bool testBrokenAssetRepair(SpecContext& spec, const QString& chartPath, const QString& trackPath) {
    QTemporaryDir repairDir;
    const QString repairedChart = repairDir.filePath(QStringLiteral("maidata.txt"));
    const QString repairedTrack = repairDir.filePath(QStringLiteral("track.wav"));

    if (!QFile::copy(chartPath, repairedChart)
        || !QFile::copy(trackPath, repairDir.filePath(QStringLiteral("answer.wav")))) {
        return false;
    }
    const QByteArray previousSfxDir = qgetenv("MIACODE_PREVIEW_SFX_DIR");
    const auto restoreSfxDir = qScopeGuard([&] {
        if (previousSfxDir.isNull()) {
            qunsetenv("MIACODE_PREVIEW_SFX_DIR");
        } else {
            qputenv("MIACODE_PREVIEW_SFX_DIR", previousSfxDir);
        }
    });
    qputenv("MIACODE_PREVIEW_SFX_DIR", repairDir.path().toUtf8());

    PlaybackSession session(PlaybackSession::OutputMode::Decode);
    session.setChartPath(repairedChart);
    std::vector<float> pcm(kBlockFrames * 2);
    session.reloadAssets({});
    TimelineNoteMarker firstNote;
    firstNote.type = QStringLiteral("tap");
    firstNote.second = 0.0;
    session.configureTimeline({firstNote}, 1.0, {});
    session.resetPlayback(0.0);
    session.startPlayback(0.0, true, 1.0);
    spec.expect(session.renderFrames(pcm.data(), kBlockFrames) == kBlockFrames
                    && findFirstAudibleFrame(pcm) < kBlockFrames,
                "Play includes the note at a newly selected position");
    session.resetPlayback(0.0);
    session.startPlayback(0.0, true, 1.0);
    session.pausePlayback(0.0);
    session.startPlayback(0.0, true, 1.0);
    spec.expect(session.renderFrames(pcm.data(), kBlockFrames) == kBlockFrames
                    && findFirstAudibleFrame(pcm) == kBlockFrames,
                "resuming at the same sample keeps the boundary note consumed");
    session.stopAll();
    session.clearTimeline();

    QFile brokenTrack(repairedTrack);
    for (const QByteArray& content : {QByteArray(), QByteArray("invalid WAV")}) {
        if (!brokenTrack.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || brokenTrack.write(content) != content.size()) {
            return false;
        }
        brokenTrack.close();

        session.clearNativeErrorCode();
        session.reloadAssets({});
        spec.expect(session.outputAvailable() && !session.hasMusic() && session.nativeErrorCode() != 0,
                    "a broken music asset reports its error and keeps the sound effects mixer");
        spec.expect(session.audition(QStringLiteral("answer"), 1.0)
                        && session.renderFrames(pcm.data(), kBlockFrames) == kBlockFrames
                        && findFirstAudibleFrame(pcm) < kBlockFrames,
                    "a valid sound effect stays audible without the music source");
    }
    if (!QFile::remove(repairedTrack) || !QFile::copy(trackPath, repairedTrack)) {
        return false;
    }
    session.startPlayback(0.0, false, 1.0);
    spec.expect(session.outputAvailable() && session.isMusicRunning()
                    && session.renderFrames(pcm.data(), kBlockFrames) == kBlockFrames,
                "explicit playback picks up a repaired same-path music asset");
    return true;
}

void testAsyncAudioService(SpecContext& spec, QCoreApplication& app, const QString& chartPath) {
    for (const auto mode : {AudioOutputMode::Silent, AudioOutputMode::Decode}) {
        AudioService service(mode);
        const bool silent = mode == AudioOutputMode::Silent;

        QHash<quint64, AudioService::Completion> completions;
        QEventLoop* waitingLoop = nullptr;
        quint64 awaitedSequence = 0;

        QObject::connect(&service, &AudioService::commandCompleted, &app,
                         [&](const AudioService::Completion& completion) {
                             completions.insert(completion.identity.sequence, completion);
                             if (waitingLoop != nullptr && completion.identity.sequence == awaitedSequence) {
                                 waitingLoop->quit();
                             }
                         });

        const auto awaitCompletion = [&](quint64 sequence) {
            if (!completions.contains(sequence)) {
                QEventLoop loop;
                QTimer timeout;
                timeout.setSingleShot(true);
                QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);

                awaitedSequence = sequence;
                waitingLoop = &loop;
                timeout.start(3000);
                loop.exec();
                waitingLoop = nullptr;
            }
            spec.expect(completions.contains(sequence),
                        "accepted asynchronous request publishes a completion");
            return completions.value(sequence);
        };

        service.setPlaybackTransactionId(1);

        const auto loaded = service.loadChart(chartPath, {});
        const auto loadResult = awaitCompletion(loaded.identity.sequence);
        spec.expect(loadResult.success && loadResult.audioEngineUnavailable == silent,
                    "the asynchronous service reports native and silent output availability");

        const auto invalid = awaitCompletion(service.commitPlayback().sequence);
        spec.expect(!invalid.success && invalid.commitMonotonicNs == 0,
                    "a commit without preparation reports a failed start");
        const auto start = service.startPlayback(-0.05, false, 1.0);
        const auto started = awaitCompletion(start.identity.sequence);
        spec.expect(started.success && started.commitMonotonicNs > 0 && started.value == -0.05
                        && started.audioEngineUnavailable == silent,
                    "a single start request confirms the negative playback lead-in");
        awaitCompletion(service.requestManualPause(1, 0.0).identity.sequence);

        const auto prepared = service.preparePlayback(0.75, false, 1.0);
        const auto prepareResult = awaitCompletion(prepared.identity.sequence);
        spec.expect(prepareResult.success && prepareResult.audioEngineUnavailable == silent
                        && prepareResult.value == 0.75,
                    "preparation publishes its requested position in both output modes");

        const auto reloaded = service.reloadAssets({});
        const auto committed = service.commitPlayback();
        spec.expect(awaitCompletion(reloaded.identity.sequence).success, "same-chart asset reload completes");
        const auto commitResult = awaitCompletion(committed.sequence);
        spec.expect(commitResult.success && commitResult.commitMonotonicNs > 0
                        && service.isMusicRunning() == !silent,
                    "playback commits after a same-chart asset reload between prepare and commit");

        const auto paused = service.requestManualPause(1, 1.25);
        const double expectedPause = silent ? 1.25 : 0.75;
        spec.expect(awaitCompletion(paused.identity.sequence).pauseResult.pauseSecond == expectedPause,
                    "pause confirms the native position or uses the silent host position");

        awaitCompletion(service.reloadAssets({}).identity.sequence);
        const auto resumed = service.startPlayback(1.25, true, 1.0);
        spec.expect(awaitCompletion(resumed.identity.sequence).value == expectedPause,
                    "an unchanged host playhead resumes the confirmed pause position after asset reload");
        spec.expect(silent || std::abs(service.musicChartPosition() - expectedPause) < 0.0001,
                    "the reloaded music source resumes at the saved native position");

        awaitCompletion(service.requestManualPause(1, 1.25).identity.sequence);
        const auto moved = service.resumePlayback(1.5);
        spec.expect(awaitCompletion(moved.identity.sequence).value == 1.5,
                    "wheel-style navigation starts from its new target without a preceding audio seek");

        awaitCompletion(service.requestManualPause(1, 1.5).identity.sequence);
        service.resetPlayback(0.5);
        const auto latestTarget = service.resumePlayback(1.75);
        spec.expect(awaitCompletion(latestTarget.identity.sequence).value == 1.75,
                    "the latest play target wins even when it supersedes an earlier queued seek");

        service.armDeviceChangeCutoffClock(1.75, 1.0, 1);
        const auto cutoff = service.requestDeviceChangeCutoff();
        spec.expect(cutoff.post.accepted && awaitCompletion(cutoff.identity.sequence).success,
                    "device cutoff completes in native and silent output modes");
        spec.expect(service.beginManualPlaybackAfterDeviceCutoff(),
                    "explicit play reopens the output recovery boundary");

        const auto recovered = service.preparePlayback(1.5, false, 1.0);
        spec.expect(awaitCompletion(recovered.identity.sequence).value == 1.5,
                    "playback can prepare again after a device cutoff");

        // Hold GUI delivery until both transitions have completed on the worker.
        const auto waitForWorker = [&](quint64 sequence) {
            NonGuiBarrierWaitStatus status = NonGuiBarrierWaitStatus::Timeout;
            std::thread waiter([&] {
                status = service.waitForCompletionForNonGui(sequence, std::chrono::seconds(3));
            });
            waiter.join();
            spec.expect(status == NonGuiBarrierWaitStatus::Completed, "worker finishes before GUI delivery");
        };
        bool observedStart = false;
        QObject::connect(&service, &AudioService::previewPlaybackStarted, &service,
                         [&](const AudioService::Completion& completion) {
                             observedStart = completion.success && service.isMusicRunning() == !silent;
                         });
        waitForWorker(service.startPlayback(0.25, false, 1.0).identity.sequence);
        const auto delayedPause = service.requestManualPause(1, 0.25);
        waitForWorker(delayedPause.identity.sequence);
        spec.expect(awaitCompletion(delayedPause.identity.sequence).success && observedStart
                        && !service.isMusicRunning(),
                    "a blocked GUI observes the start snapshot before the subsequent pause");

        service.prepareForShutdown();
    }
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    if (app.arguments().size() == 3 && app.arguments().at(1) == QLatin1String("--voice-device-isolation")) {
        return runVoiceDeviceIsolation(app.arguments().at(2), out);
    }
    SpecContext spec{out};

    QTemporaryDir directory;
    const QString trackPath = directory.filePath(QStringLiteral("track.wav"));
    const QString chartPath = directory.filePath(QStringLiteral("maidata.txt"));
    if (!writeConstantMonoWav(trackPath, kSampleRate * 2, 8000) || !writeMinimalChart(chartPath)) {
        return 1;
    }

    testVoiceDeviceIsolation(spec, trackPath);
    testSfxScheduleWindow(spec, trackPath);
    testDenseSfxScheduling(spec, trackPath);
    testSameFrameVoiceHandoff(spec, trackPath);
    testResamplerSampleOffset(spec, trackPath);
    testOutputRouteChange(spec);
    testLiveOutputWakeup(spec);
    testSessionTransportAndRecovery(spec, chartPath);
    testPausedNavigationOverridesAnchor(spec, chartPath);
    testHealthSamplingAcrossRates(spec, chartPath);
    testPlaybackPastMusicEnd(spec, chartPath);
    testSilentPlaybackSession(spec, chartPath);
    testPreparedPlaybackDeviceCutoff(spec, chartPath);
    testInFlightDeviceCutoff(spec, chartPath);
    testOfflineRendererIsolation(spec, directory, chartPath, trackPath);
    if (!testBrokenAssetRepair(spec, chartPath, trackPath)) {
        return 1;
    }
    testAsyncAudioService(spec, app, chartPath);

    return spec.failures == 0 ? 0 : 1;
}
