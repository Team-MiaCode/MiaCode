#pragma once

#include "audio/PreviewAudioBackend.h"
#include "audio/bass/BassMixer.h"
#include "audio/bass/BassVoice.h"
#include "audio/playback/AudioProgram.h"
#include "audio/playback/SfxScheduler.h"

#include <QHash>
#include <array>
#include <memory>

namespace miacode::audio {

class PlaybackSession final : public preview_audio::PreviewAudioBackend
{
public:
    using PausePreviewResult = preview_audio::PausePreviewResult;
    using RetainedPlaybackMode = preview_audio::RetainedPlaybackMode;
    using RetainedBgmState = preview_audio::RetainedBgmState;
    enum class Phase { Stopped, Prepared, Playing, Paused, Closed };

    enum class OutputMode { Realtime, Decode, Silent };
    explicit PlaybackSession(OutputMode mode = OutputMode::Realtime);
    int renderFrames(float* samples, int frames);
    ~PlaybackSession() override;
    QString backendId() const override { return QStringLiteral("bass"); }
    bool canBePrimary(QString* reason = nullptr) const override;
    int nativeErrorCode() const noexcept override { return lastErrorCode_; }
    void clearNativeErrorCode() noexcept override { lastErrorCode_ = 0; }
    void setWarmupResolvedPaths(const QString&, const QString&, const QString&) override {}
    void reloadAssets(const PreviewAudioSettings& settings) override;
    bool audioEngineInitialized() const override { return mixer_.valid(); }
    void setChartPath(const QString& path) override;
    void setBackgroundTrackOffsetSeconds(double seconds) override;
    void setBackgroundTrackPlaybackRate(double rate) override;
    void applyPlaybackRateAtChartSecond(double rate, double chartSecond) override;
    void applyLevels(const PreviewAudioSettings& settings) override;
    void configureTimeline(const QVector<TimelineNoteMarker>& notes, double playbackRate,
                           const PreviewTimingSettings& timing) override;
    void clearTimeline() override;
    void setPlaybackTransactionId(quint64 id) override { transactionId_ = id; }
    double preparePreviewPlaybackTransaction(double second, bool resume, double rate) override;
    void commitPreparedPreviewPlayback() override;
    void cancelPreparedPreviewPlayback() override;
    double preparedStartSecond() const override { return positionSeconds_; }
    void applyPausedPreviewState(const QVector<TimelineNoteMarker>& notes, bool changed, double second,
                                double rate, const PreviewTimingSettings& timing) override;
    double startPreviewPlaybackTransaction(double second, bool resume, double rate) override;
    PausePreviewResult capturePausedPreviewTransaction() override;
    PausePreviewResult pausePreviewPlaybackTransaction() override;
    double resumeRetainedPreviewPlaybackTransaction() override;
    double seekRetainedPreviewPlaybackTransaction(double second, bool continuePlaying) override;
    void resetRetainedPreviewPlaybackTransaction(double second) override;
    void clearRetainedPreviewPlaybackTransaction() override { stopAll(); }
    RetainedPlaybackMode retainedPlaybackMode() const override;
    RetainedBgmState retainedBgmState() const override;
    double authoritativePlaybackSecond() const override;
    void stopSfxVoices() override;
    void invalidateOutputDevice() override;
    void setOutputDeviceId(const QString& id) override;
    QString activeOutputDeviceId() const override { return mixer_.deviceId(); }
    qint64 lastCommitMonotonicNs() const override { return commitMonotonicNs_; }
    double syncPreviewPlaybackClockTransaction(double) override { return authoritativePlaybackSecond(); }
    void resetCursor(double second, bool) override;
    void drainEvents(double) override;
    void pauseTouchholdVoices() override;
    void restoreTouchholdVoices(double second) override;
    void syncBackgroundTrack(double) override {}
    bool hasBackgroundTrack() const override { return musicAsset_ != nullptr; }
    bool isBackgroundTrackRunning() const override { return music_ && music_->running(); }
    void startBackgroundTrack(double second) override;
    void seekBackgroundTrack(double second) override;
    void pauseBackgroundTrack() override;
    double backgroundPlaybackSecond() const override;
    bool audition(const QString& kind, double gain) override;
    void stopAll() override;
    void prepareForShutdown() override;
    preview_audio::PreviewAudioHealthSample sampleHealth() override;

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

    BassMixer mixer_;
    std::array<std::unique_ptr<BassVoice>, kSoundCount> voices_;
    std::unique_ptr<BassVoice> music_;
    SfxScheduler scheduler_;
    AudioProgram program_;
    QVector<TimelineNoteMarker> notes_;
    PreviewAudioSettings settings_;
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
