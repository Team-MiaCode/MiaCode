#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/playback/PlaybackSession.h"
#include "audio/playback/SfxScheduler.h"

#include <QCoreApplication>
#include <QDataStream>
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
        expect(session.audioEngineInitialized() && session.hasBackgroundTrack(), "session prepares normalized music on BASS_FX");
        session.startPreviewPlaybackTransaction(0.0, false, 1.0);
        expect(session.renderFrames(pcm.data(), 4800) == 4800, "session renders music");
        const auto pause = session.pausePreviewPlaybackTransaction();
        expect(std::abs(pause.pauseSecond - 0.1) < 0.0001, "pause captures the common mixer chart position");
        const double musicBefore = session.backgroundPlaybackSecond();
        for (int block = 0; block < 100; ++block) session.renderFrames(pcm.data(), 4800);
        expect(std::abs(session.backgroundPlaybackSecond() - musicBefore) < 0.0001,
               "an extended paused mixer never consumes the retained music source");
        session.resumeRetainedPreviewPlaybackTransaction();
        session.renderFrames(pcm.data(), 4800);
        expect(std::abs(session.authoritativePlaybackSecond() - 0.2) < 0.0001,
               "resume reanchors the unchanged source and schedule together");
        session.seekRetainedPreviewPlaybackTransaction(0.5, true);
        session.applyPlaybackRateAtChartSecond(0.5, 0.5);
        session.renderFrames(pcm.data(), 4800);
        out << "half_rate_chart=" << session.authoritativePlaybackSecond()
            << " music=" << session.backgroundPlaybackSecond() << Qt::endl;
        expect(std::abs(session.authoritativePlaybackSecond() - 0.55) < 0.0001,
               "seek and live tempo changes share the mixer anchor");
        session.pausePreviewPlaybackTransaction();
        session.invalidateOutputDevice();
        session.resumeRetainedPreviewPlaybackTransaction();
        expect(session.audioEngineInitialized() && session.isBackgroundTrackRunning(),
               "an explicit resume rebuilds output from retained immutable assets");
    }
    {
        PlaybackSession session(PlaybackSession::OutputMode::Silent);
        session.setChartPath(chartPath);
        session.reloadAssets({});
        const double second = session.preparePreviewPlaybackTransaction(0.75, false, 1.0);
        session.commitPreparedPreviewPlayback();
        expect(!session.audioEngineInitialized() && second == 0.75,
               "unavailable output still prepares and commits a silent transport");
        session.resetRetainedPreviewPlaybackTransaction(1.0);
        expect(session.resumeRetainedPreviewPlaybackTransaction() == 1.0,
               "silent playback retains explicit pause and resume coordinates");
    }
    return failures == 0 ? 0 : 1;
}
