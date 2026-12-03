#pragma once

#include "audio/AudioTypes.h"
#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/playback/AudioProgram.h"
#include "audio/playback/SfxScheduler.h"

#include <QHash>
#include <array>
#include <memory>
#include <optional>

namespace miacode::audio {

class PlaybackSession final
{
public:
    using PausePreviewResult = miacode::audio::PausePreviewResult;
    using RetainedPlaybackMode = miacode::audio::RetainedPlaybackMode;
    using RetainedBgmState = miacode::audio::RetainedBgmState;
    enum class Phase {
        Stopped,
        Prepared,
        Playing,
        Paused,
        Closed
    };

    using OutputMode = miacode::audio::AudioOutputMode;
    explicit PlaybackSession(
        OutputMode mode = OutputMode::Realtime, std::shared_ptr<class BassOutputCutoff> cutoff = {});
    int renderFrames(float* samples, int frames);
    ~PlaybackSession();

    QString engineId() const
    {
        return QStringLiteral("bass");
    }

    int nativeErrorCode() const noexcept
    {
        return lastErrorCode_;
    }

    void clearNativeErrorCode() noexcept
    {
        lastErrorCode_ = 0;
    }

    void reloadAssets(const AudioSettings& settings);

    bool outputAvailable() const
    {
        return masterMixer_.isOpen();
    }

    void setChartPath(const QString& path);
    void setBackgroundOffset(double offsetSeconds);
    void setPlaybackRate(double playbackRate);
    void changePlaybackRate(double playbackRate, double chartSecond);
    void applyLevels(const AudioSettings& settings);
    void configureTimeline(const QVector<TimelineNoteMarker>& noteMarkers, double playbackRate,
        const PreviewTimingSettings& timingSettings);
    void clearTimeline();

    void setPlaybackTransactionId(quint64 id)
    {
        transactionId_ = id;
    }

    double preparePlayback(double chartSeconds, bool resumeFromPause, double playbackRate);
    void commitPlayback();
    void cancelPreparedPlayback();

    double preparedPosition() const
    {
        return chartPositionSeconds_;
    }

    double startPlayback(double chartSeconds, bool resumeFromPause, double playbackRate);
    PausePreviewResult pausePlayback(std::optional<double> requestedChartSeconds = std::nullopt);
    double resumePlayback(std::optional<double> requestedChartSeconds = std::nullopt);
    double seekPlayback(double chartSeconds, bool continuePlaying);
    void resetPlayback(double chartSeconds);

    void clearPlayback()
    {
        stopAll();
    }

    RetainedPlaybackMode retainedMode() const;
    RetainedBgmState retainedMusicState() const;
    double chartPosition() const;
    void invalidateOutputDevice(std::optional<double> cutoffChartSeconds = std::nullopt);
    void setOutputDeviceId(const QString& id);

    QString activeOutputDeviceId() const
    {
        return masterMixer_.deviceId();
    }

    qint64 lastCommitMonotonicNs() const
    {
        return commitMonotonicNs_;
    }

    bool hasMusic() const
    {
        return musicAsset_ != nullptr;
    }

    bool isMusicRunning() const
    {
        return musicVoice_ && musicVoice_->isPlaying();
    }

    double musicChartPosition() const;
    bool audition(const QString& kind, double gain);
    void stopAll();
    void prepareForShutdown();
    miacode::audio::AudioHealthSample sampleHealth();

private:
    struct CachedAsset
    {
        QString contentStamp;
        std::shared_ptr<const AudioAsset> asset;
    };

    std::shared_ptr<const AudioAsset> loadCachedAsset(const QString& path, bool normalize);
    void loadAssets();
    void drainDiagnostics();
    bool ensureOutput();
    void clearVoices();
    void applyGainsLocked();
    void rebuildProgram();
    void setPositionLocked(double chartSeconds, bool preserveMusicPosition);
    void startSourcesLocked(bool includeCurrentEvents);
    void scheduleEventsLocked(bool includeCurrentEvents);
    void restoreTouchholdAtLocked(double chartSeconds);
    double currentChartSecondsLocked() const;
    void log(const QString& action, const QString& detail = {}) const;
    BassVoice* soundVoice(SoundKind kind) const;

    std::shared_ptr<BassOutputCutoff> outputCutoff_;
    BassMixer masterMixer_;
    std::array<std::unique_ptr<BassVoice>, kSoundCount> soundVoices_;
    std::unique_ptr<BassVoice> musicVoice_;
    SfxScheduler scheduler_;
    AudioProgram program_;
    QVector<TimelineNoteMarker> noteMarkers_;
    AudioSettings audioSettings_;
    PreviewTimingSettings timingSettings_;
    QHash<QString, CachedAsset> assetCache_;
    std::array<std::shared_ptr<const AudioAsset>, kSoundCount> soundAssets_;
    std::shared_ptr<const AudioAsset> musicAsset_;
    QString chartPath_;
    QString musicPath_;
    QString musicContentStamp_;
    QString outputDeviceId_;
    Phase playbackPhase_ = Phase::Stopped;
    ClockMapping clockMapping_;
    double chartPositionSeconds_ = 0.0;
    // Host coordinate corresponding to the retained audio pause, before later navigation.
    double hostPausePositionSeconds_ = 0.0;
    double playbackRate_ = 1.0;
    double backgroundOffsetSeconds_ = 0.0;
    OutputMode outputMode_ = OutputMode::Realtime;
    bool assetsLoaded_ = false;
    bool includeCurrentEventsOnCommit_ = true;
    quint64 transactionId_ = 0;
    quint64 continuityEpoch_ = 0;
    qint64 commitMonotonicNs_ = 0;
    int lastErrorCode_ = 0;
};

} // namespace miacode::audio
