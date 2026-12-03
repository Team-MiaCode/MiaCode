#pragma once

#include "audio/AudioTypes.h"
#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/playback/AudioProgram.h"
#include "audio/playback/SfxScheduler.h"

#include <QHash>
#include <array>
#include <memory>

namespace miacode::audio {

class PlaybackSession final
{
public:
    using PausePreviewResult = miacode::audio::PausePreviewResult;
    using RetainedPlaybackMode = miacode::audio::RetainedPlaybackMode;
    using RetainedBgmState = miacode::audio::RetainedBgmState;
    enum class Phase { Stopped, Prepared, Playing, Paused, Closed };

    using OutputMode = miacode::audio::AudioOutputMode;
    explicit PlaybackSession(OutputMode mode = OutputMode::Realtime,
                             std::shared_ptr<class BassOutputCutoff> cutoff = {});
    int renderFrames(float* samples, int frames);
    ~PlaybackSession();
    QString engineId() const { return QStringLiteral("bass"); }
    int nativeErrorCode() const noexcept { return lastErrorCode_; }
    void clearNativeErrorCode() noexcept { lastErrorCode_ = 0; }
    void reloadAssets(const AudioSettings& settings);
    bool outputAvailable() const { return mixer_.valid(); }
    void setChartPath(const QString& path);
    void setBackgroundOffset(double seconds);
    void setPlaybackRate(double rate);
    void changePlaybackRate(double rate, double chartSecond);
    void applyLevels(const AudioSettings& settings);
    void configureTimeline(const QVector<TimelineNoteMarker>& notes, double playbackRate,
                           const PreviewTimingSettings& timing);
    void clearTimeline();
    void setPlaybackTransactionId(quint64 id) { transactionId_ = id; }
    double preparePlayback(double second, bool resume, double rate);
    void commitPlayback();
    void cancelPreparedPlayback();
    double preparedPosition() const { return positionSeconds_; }
    void applyPausedState(const QVector<TimelineNoteMarker>& notes, bool changed, double second,
                                double rate, const PreviewTimingSettings& timing);
    double startPlayback(double second, bool resume, double rate);
    PausePreviewResult capturePause();
    PausePreviewResult pausePlayback();
    double resumePlayback();
    double seekPlayback(double second, bool continuePlaying);
    void resetPlayback(double second);
    void clearPlayback() { stopAll(); }
    RetainedPlaybackMode retainedMode() const;
    RetainedBgmState retainedMusicState() const;
    double chartPosition() const;
    void stopSfxVoices();
    void invalidateOutputDevice();
    void setOutputDeviceId(const QString& id);
    QString activeOutputDeviceId() const { return mixer_.deviceId(); }
    qint64 lastCommitMonotonicNs() const { return commitMonotonicNs_; }
    double syncPreviewPlaybackClockTransaction(double) { return chartPosition(); }
    void resetCursor(double second, bool);
    void drainEvents(double);
    void pauseTouchholdVoices();
    void restoreTouchholdVoices(double second);
    void syncBackgroundTrack(double) {}
    bool hasMusic() const { return musicAsset_ != nullptr; }
    bool isMusicRunning() const { return music_ && music_->running(); }
    void startBackgroundTrack(double second);
    void seekBackgroundTrack(double second);
    void pauseBackgroundTrack();
    double musicChartPosition() const;
    bool audition(const QString& kind, double gain);
    void stopAll();
    void prepareForShutdown();
    miacode::audio::AudioHealthSample sampleHealth();

private:
    struct CachedAsset { QString stamp; std::shared_ptr<const AudioAsset> asset; };
    std::shared_ptr<const AudioAsset> asset(const QString& path, bool normalize);
    void loadAssets();
    bool ensureOutput();
    void clearVoices();
    void applyGainsLocked();
    void rebuildProgram();
    void repositionLocked(double second, bool preserveMusic);
    void startLocked(bool includeCurrent);
    void scheduleLocked(bool includeCurrent);
    void restoreTouchholdLocked(double second);
    double currentSecondLocked() const;
    void log(const QString& action, const QString& detail = {}) const;
    BassVoice* voice(SoundKind kind) const;

    std::shared_ptr<BassOutputCutoff> cutoff_;
    BassMixer mixer_;
    std::array<std::unique_ptr<BassVoice>, kSoundCount> voices_;
    std::unique_ptr<BassVoice> music_;
    SfxScheduler scheduler_;
    AudioProgram program_;
    QVector<TimelineNoteMarker> notes_;
    AudioSettings settings_;
    PreviewTimingSettings timing_;
    QHash<QString, CachedAsset> assetCache_;
    std::array<std::shared_ptr<const AudioAsset>, kSoundCount> soundAssets_;
    std::shared_ptr<const AudioAsset> musicAsset_;
    QString chartPath_;
    QString trackPath_;
    QString trackStamp_;
    QString outputDeviceId_;
    Phase phase_ = Phase::Stopped;
    ClockMapping clock_;
    double positionSeconds_ = 0.0;
    double playbackRate_ = 1.0;
    double backgroundOffsetSeconds_ = 0.0;
    OutputMode outputMode_ = OutputMode::Realtime;
    bool assetsLoaded_ = false;
    bool includeCurrentOnCommit_ = true;
    quint64 transactionId_ = 0;
    quint64 continuityEpoch_ = 0;
    qint64 commitMonotonicNs_ = 0;
    int lastErrorCode_ = 0;
};

}  // namespace miacode::audio
