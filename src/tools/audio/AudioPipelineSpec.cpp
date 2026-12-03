#include "audio/AudioService.h"
#include "audio/offline/OfflineAudioRenderer.h"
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
#include <QtEndian>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "bass.h"

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    int failures = 0;
    const auto expect = [&](bool condition, const char* label) {
        out << (condition ? "[PASS] " : "[FAIL] ") << label << Qt::endl;
        if (!condition) {
            ++failures;
        }
    };
    QTemporaryDir directory;
    const QString trackPath = directory.filePath(QStringLiteral("track.wav"));
    QFile track(trackPath);
    if (!track.open(QIODevice::WriteOnly)) {
        return 1;
    }
    QDataStream wav(&track);
    wav.setByteOrder(QDataStream::LittleEndian);
    constexpr quint32 sampleCount = 48000 * 2;
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + sampleCount * 2);
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << quint32(48000) << quint32(96000) << quint16(2)
        << quint16(16);
    wav.writeRawData("data", 4);
    wav << quint32(sampleCount * 2);
    for (quint32 i = 0; i < sampleCount; ++i) {
        wav << qint16(8000);
    }
    track.close();
    const QString chartPath = directory.filePath(QStringLiteral("maidata.txt"));
    QFile chart(chartPath);
    if (!chart.open(QIODevice::WriteOnly)) {
        return 1;
    }
    chart.write("&title=AudioPipelineSpec\n&first=0\n&inote_1=(120){4}1,2,3,4,E\n");
    chart.close();
    using namespace miacode::audio;
    std::vector<float> pcm(4800 * 2);
    {
        BassMixer mixer;
        expect(mixer.openDecode(), "offline mixer uses the independent decode device");
        BassVoice voice;
        expect(
            voice.open(AudioAsset::load(trackPath, false), mixer.handle(), false), "prepared voice attaches");
        SfxScheduler scheduler;
        std::vector<ScheduledVoiceAction> actions;
        for (int index = 0; index < 64; ++index) {
            actions.push_back({0.020 + index / 48000.0, &voice, false, true, 1.0, 0.0});
        }
        {
            const BassMixer::Lock lock(mixer);
            expect(scheduler.installSyncsLocked(
                       mixer, {0.0, 1.0, mixer.decodePosition(), mixer.bytesPerSecond()}, actions),
                "dense events arm before mixing starts");
        }
        const DWORD read =
            BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
        expect(read == pcm.size() * sizeof(float), "mixer produces the requested block without GUI ticks");
        expect(scheduler.triggeredActionCount() == 64, "every event in one dense block fires independently");
        const auto audible =
            std::find_if(pcm.begin(), pcm.end(), [](float value) { return std::abs(value) > 0.01f; });
        const int onsetFrame = static_cast<int>(std::distance(pcm.begin(), audible) / 2);
        out << "onset_frame=" << onsetFrame << Qt::endl;
        expect(onsetFrame >= 960 && onsetFrame < 1100,
            "dense retriggers stay inside their scheduled output block");
        scheduler.cancel();
        {
            const BassMixer::Lock lock(mixer);
            voice.pause();
        }
        const auto before = scheduler.triggeredActionCount();
        BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
        expect(scheduler.triggeredActionCount() == before,
            "cancellation retires all callback storage before reuse");
    }
    const auto onsetAt = [&](double second) {
        BassMixer mixer;
        if (!mixer.openDecode()) {
            return -1;
        }
        BassVoice sound;
        if (!sound.open(AudioAsset::load(trackPath, false), mixer.handle(), false)) {
            return -1;
        }
        SfxScheduler scheduler;
        {
            const BassMixer::Lock lock(mixer);
            if (!scheduler.installSyncsLocked(mixer, {0.0, 1.0, 0, mixer.bytesPerSecond()},
                    {{second, &sound, false, true, 1.0, 0.0}})) {
                return -1;
            }
        }
        BASS_ChannelGetData(mixer.handle(), pcm.data(), static_cast<DWORD>(pcm.size() * sizeof(float)));
        const auto onset =
            std::find_if(pcm.begin(), pcm.end(), [](float value) { return std::abs(value) > 0.01f; });
        return static_cast<int>(std::distance(pcm.begin(), onset) / 2);
    };
    const int immediateOnset = onsetAt(0.0);
    const int delayedOnset = onsetAt(0.020);
    out << "immediate_onset=" << immediateOnset << " delayed_onset=" << delayedOnset << Qt::endl;
    expect(immediateOnset >= 0 && delayedOnset - immediateOnset == 960,
        "scheduled sound keeps the exact sample offset through the resampler");
    {
        BassMixer output;
        if (output.open()) {
            expect(BASS_ChannelPause(output.handle()) != FALSE && !output.isRunning(),
                "a live output can enter the idle paused state without freeing its assets");
            expect(output.ensureRunning(), "explicit playback revalidates and resumes an idle output");
        } else {
            out << "[SKIP] physical output wake-up requires an available device" << Qt::endl;
        }
    }
    {
        PlaybackSession session(PlaybackSession::OutputMode::Decode);
        session.setChartPath(chartPath);
        session.reloadAssets({});
        expect(
            session.outputAvailable() && session.hasMusic(), "session prepares normalized music on BASS_FX");
        session.startPlayback(0.0, false, 1.0);
        expect(session.renderFrames(pcm.data(), 4800) == 4800, "session renders music");
        const auto pause = session.pausePlayback(0.125);
        expect(std::abs(pause.pauseSecond - 0.1) < 0.0001, "pause captures the common mixer chart position");
        const double musicBefore = session.musicChartPosition();
        TimelineNoteMarker marker;
        marker.type = QStringLiteral("tap");
        marker.second = 0.8;
        const QVector<TimelineNoteMarker> notes{marker};
        session.configureTimeline(notes, 1.0, {});
        PreviewTimingSettings adjustedTiming;
        adjustedTiming.answerOffsetSeconds = 0.01;
        session.configureTimeline(notes, 1.0, adjustedTiming);
        expect(session.chartPosition() == pause.pauseSecond && session.musicChartPosition() == musicBefore,
            "chart and timing configuration preserve the retained native pause position");
        for (int block = 0; block < 100; ++block) {
            session.renderFrames(pcm.data(), 4800);
        }
        expect(std::abs(session.musicChartPosition() - musicBefore) < 0.0001,
            "an extended paused mixer never consumes the retained music source");
        session.resumePlayback(0.125);
        session.renderFrames(pcm.data(), 4800);
        expect(std::abs(session.chartPosition() - 0.2) < 0.0001,
            "resume reanchors the unchanged source and schedule together");
        session.seekPlayback(0.5, true);
        session.changePlaybackRate(0.5, 0.5);
        session.renderFrames(pcm.data(), 4800);
        out << "half_rate_chart=" << session.chartPosition() << " music=" << session.musicChartPosition()
            << Qt::endl;
        expect(std::abs(session.chartPosition() - 0.55) < 0.0001,
            "seek and live tempo changes share the mixer anchor");
        session.pausePlayback();
        session.resetPlayback(0.75);
        session.configureTimeline(notes, 0.5, adjustedTiming);
        expect(session.resumePlayback() == 0.75,
            "an explicit paused seek remains authoritative after timeline configuration");
        session.renderFrames(pcm.data(), 4800);
        expect(std::abs(session.chartPosition() - 0.8) < 0.0001,
            "retained resume advances from the explicitly selected audio position");
        session.pausePlayback();
        session.invalidateOutputDevice();
        session.resumePlayback();
        expect(session.outputAvailable() && session.isMusicRunning(),
            "an explicit resume rebuilds output from retained immutable assets");
    }
    {
        PlaybackSession session(PlaybackSession::OutputMode::Decode);
        session.setChartPath(chartPath);
        session.reloadAssets({});
        session.startPlayback(0.2, false, 1.0);
        session.renderFrames(pcm.data(), 4800);
        session.pausePlayback(0.325);
        session.setPlaybackRate(0.5);
        expect(std::abs(session.resumePlayback(0.325) - 0.3) < 0.0001,
            "paused tempo changes retain the relation between host and native pause positions");
        session.pausePlayback(0.325);
        expect(session.resumePlayback(1.0) == 1.0,
            "moving the paused timeline overrides the old native pause position");
        session.renderFrames(pcm.data(), 4800);
        expect(std::abs(session.chartPosition() - 1.05) < 0.0001,
            "music and the sound program advance from the moved playhead");
    }
    for (const double rate : {0.25, 0.5, 1.0, 2.0}) {
        PlaybackSession session(PlaybackSession::OutputMode::Decode);
        session.setChartPath(chartPath);
        session.reloadAssets({});
        session.startPlayback(0.25, false, rate);
        const auto baseline = session.sampleHealth();
        for (int block = 0; block < 5; ++block) {
            session.renderFrames(pcm.data(), 4800);
            const auto sample = session.sampleHealth();
            expect(sample.continuityEpoch == baseline.continuityEpoch
                    && std::abs(session.chartPosition() - (0.25 + (block + 1) * 0.1 * rate)) < 0.0001,
                "health sampling preserves continuous playback at each supported tempo");
        }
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
        expect(
            session.resumePlayback() == 1.0, "silent playback retains explicit pause and resume coordinates");
    }
    {
        PlaybackSession live(PlaybackSession::OutputMode::Decode);
        live.setChartPath(chartPath);
        live.reloadAssets({});
        live.startPlayback(0.0, false, 1.0);
        live.renderFrames(pcm.data(), 4800);
        OfflineAudioRenderer renderer;
        const auto render = [&](double offset, const QString& name) {
            OfflineMixPlan plan;
            plan.durationSeconds = 0.2;
            plan.clips.push_back({trackPath, offset, 0.0, 0.1, 0.5, 0.0, 0.0, false, QStringLiteral("spec")});
            const QString path = directory.filePath(name);
            QString error;
            expect(renderer.renderToWav(plan, path, &error), "offline renderer completes a scheduled clip");
            QFile result(path);
            if (!result.open(QIODevice::ReadOnly)) {
                return QByteArray();
            }
            return result.readAll();
        };
        const QByteArray immediate = render(0.0, QStringLiteral("immediate.wav"));
        const QByteArray delayed = render(0.05, QStringLiteral("delayed.wav"));
        expect(delayed.size() == 44 + 9600 * 2 * 2, "offline WAV has the exact frame-aligned output length");
        const auto onset = [](const QByteArray& data) {
            for (int offset = 44; offset + 3 < data.size(); offset += 4) {
                if (std::abs(qFromLittleEndian<qint16>(data.constData() + offset)) > 100) {
                    return (offset - 44) / 4;
                }
            }
            return -1;
        };
        expect(onset(delayed) - onset(immediate) == 2400,
            "offline scheduling preserves the exact relative sample offset");
        const int middle = 44 + 4800 * 4;
        expect(delayed.size() > middle + 1
                && std::abs(qFromLittleEndian<qint16>(delayed.constData() + middle) - 4000) <= 2,
            "offline mixing preserves the established clip gain");
        live.renderFrames(pcm.data(), 4800);
        expect(std::abs(live.chartPosition() - 0.2) < 0.0001,
            "offline export neither advances nor releases a live audio session");
        OfflineMixPlan invalid;
        invalid.durationSeconds = std::numeric_limits<double>::quiet_NaN();
        QString error;
        expect(!renderer.renderToWav(invalid, directory.filePath(QStringLiteral("invalid.wav")), &error)
                && !error.isEmpty(),
            "invalid offline requests report an explicit failure");
        expect(!render(0.0, QStringLiteral("retried.wav")).isEmpty(),
            "offline rendering remains usable after a failed request");
    }
    {
        QTemporaryDir repaired;
        const QString repairedChart = repaired.filePath(QStringLiteral("maidata.txt"));
        const QString repairedTrack = repaired.filePath(QStringLiteral("track.wav"));
        QFile::copy(chartPath, repairedChart);
        QFile broken(repairedTrack);
        if (!broken.open(QIODevice::WriteOnly)) {
            return 1;
        }
        broken.close();
        PlaybackSession session(PlaybackSession::OutputMode::Decode);
        session.setChartPath(repairedChart);
        session.reloadAssets({});
        expect(!session.outputAvailable() && session.nativeErrorCode() != 0,
            "an unreadable music asset produces an explicit unavailable output");
        QFile::remove(repairedTrack);
        QFile::copy(trackPath, repairedTrack);
        session.startPlayback(0.0, false, 1.0);
        expect(session.outputAvailable() && session.renderFrames(pcm.data(), 4800) == 4800,
            "explicit playback picks up a repaired same-path music asset");
    }
    for (const auto mode : {AudioOutputMode::Silent, AudioOutputMode::Decode}) {
        AudioService service(mode);
        const bool silent = mode == AudioOutputMode::Silent;
        QHash<quint64, AudioService::Completion> completions;
        QEventLoop* waiting = nullptr;
        quint64 awaited = 0;
        QObject::connect(
            &service, &AudioService::commandCompleted, &app, [&](const AudioService::Completion& completion) {
                completions.insert(completion.identity.sequence, completion);
                if (waiting && completion.identity.sequence == awaited) {
                    waiting->quit();
                }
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
        expect(loadResult.success && loadResult.audioEngineUnavailable == silent,
            "the asynchronous service reports native and silent output availability");
        const auto prepared = service.preparePlayback(0.75, false, 1.0);
        const auto prepareResult = wait(prepared.identity.sequence);
        expect(prepareResult.success && prepareResult.audioEngineUnavailable == silent
                && prepareResult.value == 0.75,
            "preparation publishes its requested position in both output modes");
        const auto committed = service.commitPlayback();
        expect(wait(committed.sequence).success, "playback commits through the production control path");
        const auto paused = service.requestManualPause(1, 1.25);
        const double expectedPause = silent ? 1.25 : 0.75;
        expect(wait(paused.identity.sequence).pauseResult.pauseSecond == expectedPause,
            "pause confirms the native position or uses the silent host position");
        const auto resumed = service.resumePlayback(1.25);
        expect(wait(resumed.identity.sequence).value == expectedPause,
            "an unchanged host playhead resumes the confirmed native pause position");
        const auto pausedAgain = service.requestManualPause(1, 1.25);
        wait(pausedAgain.identity.sequence);
        const auto moved = service.resumePlayback(1.5);
        expect(wait(moved.identity.sequence).value == 1.5,
            "wheel-style navigation starts from its new target without a preceding audio seek");
        const auto pauseBeforeSeek = service.requestManualPause(1, 1.5);
        wait(pauseBeforeSeek.identity.sequence);
        service.resetPlayback(0.5);
        const auto latestTarget = service.resumePlayback(1.75);
        expect(wait(latestTarget.identity.sequence).value == 1.75,
            "the latest play target wins even when it supersedes an earlier queued seek");
        service.armDeviceChangeCutoffClock(1.75, 1.0, 1);
        const auto cutoff = service.requestDeviceChangeCutoff();
        expect(cutoff.post.accepted && wait(cutoff.identity.sequence).success,
            "device cutoff completes in native and silent output modes");
        expect(service.beginManualPlaybackAfterDeviceCutoff(),
            "explicit play reopens the output recovery boundary");
        const auto recovered = service.preparePlayback(1.5, false, 1.0);
        expect(wait(recovered.identity.sequence).value == 1.5,
            "playback can prepare again after a device cutoff");
        service.prepareForShutdown();
    }
    return failures == 0 ? 0 : 1;
}
