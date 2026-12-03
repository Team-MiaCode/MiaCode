#include "audio/AudioService.h"
#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/playback/PlaybackSession.h"
#include "audio/playback/SfxScheduler.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QEventLoop>
#include <QHash>
#include <QTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <vector>

#include "bass.h"

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    int failures = 0;
    const auto expect = [&](bool condition, const char* label) {
        out << (condition ? "[PASS] " : "[FAIL] ") << label << Qt::endl;
        if (!condition) ++failures;
    };
    QTemporaryDir directory;
    const QString trackPath = directory.filePath(QStringLiteral("track.wav"));
    QFile track(trackPath);
    if (!track.open(QIODevice::WriteOnly)) return 1;
    QDataStream wav(&track);
    wav.setByteOrder(QDataStream::LittleEndian);
    constexpr quint32 sampleCount = 48000 * 2;
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + sampleCount * 2);
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << quint32(48000)
        << quint32(96000) << quint16(2) << quint16(16);
    wav.writeRawData("data", 4);
    wav << quint32(sampleCount * 2);
    for (quint32 i = 0; i < sampleCount; ++i) wav << qint16(8000);
    track.close();
    const QString chartPath = directory.filePath(QStringLiteral("maidata.txt"));
    QFile chart(chartPath);
    if (!chart.open(QIODevice::WriteOnly)) return 1;
    chart.write("&title=AudioPipelineSpec\n&first=0\n&inote_1=(120){4}1,2,3,4,E\n");
    chart.close();
    using namespace miacode::audio;
    std::vector<float> pcm(4800 * 2);
    {
        BassMixer mixer;
        expect(mixer.openDecode(), "offline mixer uses the independent decode device");
        BassVoice voice;
        expect(voice.open(AudioAsset::load(trackPath, false), mixer.handle(), false), "prepared voice attaches");
        SfxScheduler scheduler;
        std::vector<ScheduledVoiceAction> actions;
        for (int index = 0; index < 64; ++index) {
            actions.push_back({0.020 + index / 48000.0, &voice, false, true, 1.0, 0.0});
        }
        {
            const BassMixer::Lock lock(mixer);
            expect(scheduler.armLocked(mixer, {0.0, 1.0, mixer.decodePosition(), mixer.bytesPerSecond()}, actions),
                   "dense events arm before mixing starts");
        }
        const DWORD read = BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
        expect(read == pcm.size() * sizeof(float), "mixer produces the requested block without GUI ticks");
        expect(scheduler.triggeredCount() == 64, "every event in one dense block fires independently");
        const auto audible = std::find_if(pcm.begin(), pcm.end(), [](float value) { return std::abs(value) > 0.01f; });
        const int onsetFrame = static_cast<int>(std::distance(pcm.begin(), audible) / 2);
        out << "onset_frame=" << onsetFrame << Qt::endl;
        expect(onsetFrame >= 960 && onsetFrame < 1100,
               "dense retriggers stay inside their scheduled output block");
        scheduler.cancel();
        {
            const BassMixer::Lock lock(mixer);
            voice.pause();
        }
        const auto before = scheduler.triggeredCount();
        BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
        expect(scheduler.triggeredCount() == before, "cancellation retires all callback storage before reuse");
    }
    const auto onsetAt = [&](double second) {
        BassMixer mixer;
        if (!mixer.openDecode()) return -1;
        BassVoice sound;
        if (!sound.open(AudioAsset::load(trackPath, false), mixer.handle(), false)) return -1;
        SfxScheduler scheduler;
        {
            const BassMixer::Lock lock(mixer);
            if (!scheduler.armLocked(mixer, {0.0, 1.0, 0, mixer.bytesPerSecond()},
                {{second, &sound, false, true, 1.0, 0.0}})) return -1;
        }
        BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
        const auto onset = std::find_if(pcm.begin(), pcm.end(), [](float value) { return std::abs(value) > 0.01f; });
        return static_cast<int>(std::distance(pcm.begin(), onset) / 2);
    };
    const int immediateOnset = onsetAt(0.0);
    const int delayedOnset = onsetAt(0.020);
    out << "immediate_onset=" << immediateOnset << " delayed_onset=" << delayedOnset << Qt::endl;
    expect(immediateOnset >= 0 && delayedOnset - immediateOnset == 960,
           "scheduled sound keeps the exact sample offset through the resampler");
    {
        PlaybackSession session(PlaybackSession::OutputMode::Decode);
        session.setChartPath(chartPath);
        session.reloadAssets({});
        expect(session.outputAvailable() && session.hasMusic(), "session prepares normalized music on BASS_FX");
        session.startPlayback(0.0, false, 1.0);
        expect(session.renderFrames(pcm.data(), 4800) == 4800, "session renders music");
        const auto pause = session.pausePlayback();
        expect(std::abs(pause.pauseSecond - 0.1) < 0.0001, "pause captures the common mixer chart position");
        const double musicBefore = session.musicChartPosition();
        for (int block = 0; block < 100; ++block) session.renderFrames(pcm.data(), 4800);
        expect(std::abs(session.musicChartPosition() - musicBefore) < 0.0001,
               "an extended paused mixer never consumes the retained music source");
        session.resumePlayback();
        session.renderFrames(pcm.data(), 4800);
        expect(std::abs(session.chartPosition() - 0.2) < 0.0001,
               "resume reanchors the unchanged source and schedule together");
        session.seekPlayback(0.5, true);
        session.changePlaybackRate(0.5, 0.5);
        session.renderFrames(pcm.data(), 4800);
        out << "half_rate_chart=" << session.chartPosition()
            << " music=" << session.musicChartPosition() << Qt::endl;
        expect(std::abs(session.chartPosition() - 0.55) < 0.0001,
               "seek and live tempo changes share the mixer anchor");
        session.pausePlayback();
        session.invalidateOutputDevice();
        session.resumePlayback();
        expect(session.outputAvailable() && session.isMusicRunning(),
               "an explicit resume rebuilds output from retained immutable assets");
    }
    {
        PlaybackSession session(PlaybackSession::OutputMode::Silent);
        session.setChartPath(chartPath);
        session.reloadAssets({});
        const double second = session.preparePlayback(0.75, false, 1.0);
        session.commitPlayback();
        expect(!session.outputAvailable() && second == 0.75,
               "unavailable output still prepares and commits a silent transport");
        session.resetPlayback(1.0);
        expect(session.resumePlayback() == 1.0,
               "silent playback retains explicit pause and resume coordinates");
    }
    {
        AudioService service(AudioOutputMode::Silent);
        QHash<quint64, AudioService::Completion> completions;
        QEventLoop* waiting = nullptr;
        quint64 awaited = 0;
        QObject::connect(&service, &AudioService::commandCompleted, &app,
            [&](const AudioService::Completion& completion) {
                completions.insert(completion.identity.sequence, completion);
                if (waiting && completion.identity.sequence == awaited) waiting->quit();
            });
        const auto wait = [&](quint64 sequence) {
            if (!completions.contains(sequence)) {
                QEventLoop loop;
                QTimer timeout;
                timeout.setSingleShot(true);
                QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
                awaited = sequence;
                waiting = &loop;
                timeout.start(3000);
                loop.exec();
                waiting = nullptr;
            }
            expect(completions.contains(sequence), "accepted asynchronous request publishes a completion");
            return completions.value(sequence);
        };
        service.setPlaybackTransactionId(1);
        const auto loaded = service.loadChart(chartPath, {});
        const auto loadResult = wait(loaded.identity.sequence);
        expect(loadResult.success && loadResult.audioEngineUnavailable,
               "output failure leaves the asynchronous service ready for silent playback");
        const auto prepared = service.preparePlayback(0.75, false, 1.0);
        const auto prepareResult = wait(prepared.identity.sequence);
        expect(prepareResult.success && prepareResult.audioEngineUnavailable && prepareResult.value == 0.75,
               "silent preparation publishes its requested position");
        const auto committed = service.commitPlayback();
        expect(wait(committed.sequence).success, "silent playback commits through the production control path");
        const auto paused = service.requestManualPause(1, 1.25);
        expect(wait(paused.identity.sequence).pauseResult.pauseSecond == 1.25,
               "silent pause uses the host's live monotonic position");
        const auto resumed = service.resumePlayback();
        expect(wait(resumed.identity.sequence).value == 1.25, "silent resume retains the confirmed pause position");
        service.armDeviceChangeCutoffClock(1.25, 1.0, 1);
        const auto cutoff = service.requestDeviceChangeCutoff();
        expect(cutoff.post.accepted && wait(cutoff.identity.sequence).success,
               "device cutoff completes even when no physical device exists");
        expect(service.beginManualPlaybackAfterDeviceCutoff(), "explicit play reopens the output recovery boundary");
        const auto recovered = service.preparePlayback(1.5, false, 1.0);
        expect(wait(recovered.identity.sequence).value == 1.5,
               "playback can prepare again after a silent device cutoff");
        service.prepareForShutdown();
    }
    return failures == 0 ? 0 : 1;
}
