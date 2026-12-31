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

class BassOutputCutoff;

// Owns one playback pipeline (assets, mixer, music/SFX voices, clock mapping, and scheduler).
// All methods are called sequentially on the owning AudioThread.
class PlaybackSession final {
public:
    using PausePreviewResult = miacode::audio::PausePreviewResult;
    using RetainedPlaybackMode = miacode::audio::RetainedPlaybackMode;
    using RetainedBgmState = miacode::audio::RetainedBgmState;
    using OutputMode = AudioOutputMode;

    enum class Phase {
        Stopped,
        Prepared,
        Playing,
        Paused,
        Closed,
    };

    explicit PlaybackSession(OutputMode mode = OutputMode::Realtime,
                             std::shared_ptr<BassOutputCutoff> cutoff = {});
    ~PlaybackSession();

    // --- Lifecycle & output ---

    void reloadAssets(const AudioSettings& settings);
    void setOutputDeviceId(const QString& deviceId);
    void invalidateOutputDevice(std::optional<double> cutoffSecond = std::nullopt);
    void prepareForShutdown();
    int renderFrames(float* samples, int frames);

    // --- Configuration ---

    void setChartPath(const QString& path);
    void setBackgroundOffset(double offsetSeconds);
    void setPlaybackRate(double rate);
    void changePlaybackRate(double rate, double chartSecond);
    void applyLevels(const AudioSettings& settings);
    void configureTimeline(const QVector<TimelineNoteMarker>& notes, double rate,
                           const PreviewTimingSettings& timing);
    void clearTimeline();
    void setPlaybackTransactionId(quint64 transactionId) { transactionId_ = transactionId; }

    void setPlaybackGeneration(quint64 generation) { playbackGeneration_ = generation; }

    // --- Transport ---

    double preparePlayback(double second, bool resumeFromPause, double rate);
    void commitPlayback();
    void cancelPreparedPlayback();
    double startPlayback(double second, bool resumeFromPause, double rate);

    PausePreviewResult pausePlayback(std::optional<double> targetSecond = std::nullopt);
    double resumePlayback(std::optional<double> targetSecond = std::nullopt);
    double seekPlayback(double second, bool continuePlaying);
    void resetPlayback(double second);
    void clearPlayback() { stopAll(); }
    void stopAll();

    bool audition(const QString& kind, double gain);

    // --- State queries & diagnostics ---

    QString engineId() const { return QStringLiteral("bass"); }
    bool outputAvailable() const { return mixer_.isOpen(); }
    QString activeOutputDeviceId() const { return mixer_.deviceId(); }
    int nativeErrorCode() const noexcept { return lastErrorCode_; }
    void clearNativeErrorCode() noexcept { lastErrorCode_ = 0; }

    double preparedPosition() const { return position_; }
    double chartPosition() const;
    double musicChartPosition() const;
    bool hasMusic() const { return music_ != nullptr; }
    bool isMusicRunning() const { return music_ && music_->isPlaying(); }
    qint64 lastCommitMonotonicNs() const { return commitMonotonicNs_; }

    RetainedPlaybackMode retainedMode() const;
    RetainedBgmState retainedMusicState() const;
    bool hasRealtimePlayback() const;
    PlaybackClockSample playbackClock() const;
    void maintainPlayback();
    AudioHealthSample sampleHealth();

private:
    struct CachedAsset {
        QString stamp;
        std::shared_ptr<const AudioAsset> asset;
    };

    // Asset & output helpers
    std::shared_ptr<const AudioAsset> loadAsset(const QString& path, bool normalize);
    void loadAssets();
    void pruneUnusedCachedAssets();
    bool ensureOutput(bool refreshVoices = false);
    void attachVoices();
    int openVoiceLocked(std::size_t index);
    void refreshIntroVoice();
    void ensureMusicLocked();
    void clearVoices();
    void pauseAllSfxVoicesLocked();
    void applyGainsLocked();

    // Schedule & transport helpers
    void rebuildProgram();
    void swapProgramLocked(AudioProgram&& nextProgram);
    void setPositionLocked(double second, bool preserveMusic);
    void startLocked(bool includeCurrent);
    void scheduleLocked(bool includeCurrent);
    void restoreTouchholdLocked(double second);
    double positionLocked() const;
    BassVoice* voice(SoundKind kind) const;

    // Diagnostics & recovery helpers
    void drainDiagnostics();
    void recoverMusicSyncIfDrifted();
    void queryDeviceBufferSnapshot(AudioHealthSample& sample) const;
    void log(const QString& action, const QString& detail = {}) const;

    // Native audio resources
    std::shared_ptr<BassOutputCutoff> cutoff_;
    BassMixer mixer_;
    std::array<std::unique_ptr<BassVoice>, kSoundCount> voices_;
    std::unique_ptr<BassVoice> music_;
    SfxScheduler scheduler_;

    // Program & configuration
    AudioProgram program_;
    QVector<TimelineNoteMarker> notes_;
    AudioSettings settings_;
    PreviewTimingSettings timing_;

    // Loaded assets & cache
    QHash<QString, CachedAsset> assetCache_;
    std::array<std::shared_ptr<const AudioAsset>, kSoundCount> soundAssets_;
    std::shared_ptr<const AudioAsset> musicAsset_;
    QString chartPath_;
    QString musicPath_;
    QString musicStamp_;
    QString outputDeviceId_;

    // Transport & clock state
    Phase phase_ = Phase::Stopped;
    ClockMapping clock_;
    double position_ = 0.0;
    // Host coordinate captured at pause, before any subsequent paused timeline navigation.
    double pauseAnchor_ = 0.0;
    double playbackRate_ = 1.0;
    double backgroundOffsetSeconds_ = 0.0;
    OutputMode outputMode_ = OutputMode::Realtime;
    quint64 playbackGeneration_ = 0;
    bool assetsLoaded_ = false;
    bool includeCurrentOnCommit_ = true;

    // Diagnostics metadata
    quint64 transactionId_ = 0;
    quint64 continuityEpoch_ = 0;
    qint64 commitMonotonicNs_ = 0;
    quint64 lastMixerPosition_ = 0;
    qint64 lastMixerProgressNs_ = 0;
    int lastErrorCode_ = 0;
};

} // namespace miacode::audio
