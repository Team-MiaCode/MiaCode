#pragma once

#include "audio/devices/OutputDeviceCutoff.h"
#include "audio/runtime/AudioCommand.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>

#include <QObject>

namespace miacode::audio {
class AudioThread;
class BassOutputCutoff;
}

class AudioService : public QObject
{
    Q_OBJECT

public:
    using PausePreviewResult = miacode::audio::PausePreviewResult;
    using RetainedPlaybackMode = miacode::audio::RetainedPlaybackMode;
    using RetainedBgmState = miacode::audio::RetainedBgmState;
    using Completion = miacode::audio::AudioCompletion;

    struct DevicePauseRequest {
        miacode::audio::CommandIdentity identity;
        miacode::audio::WorkerPostResult post;
    };

    struct PauseSubmission {
        miacode::audio::CommandIdentity identity;
        miacode::audio::WorkerPostResult post;
        double visualFallbackSecond = 0.0;
    };

    struct AssetSubmission {
        miacode::audio::CommandIdentity identity;
        miacode::audio::WorkerPostResult post;
    };

    // The fallback is a snapshot only. The caller must wait for the completion
    // carrying this identity before treating the worker second as authoritative.
    struct PlaybackSubmission {
        miacode::audio::CommandIdentity identity;
        miacode::audio::WorkerPostResult post;
        double fallbackSecond = 0.0;
    };

    explicit AudioService(QObject* parent = nullptr);
    explicit AudioService(
        miacode::audio::AudioOutputMode mode,
        QObject* parent = nullptr);
    ~AudioService() override;

    AssetSubmission reloadAssets(const AudioSettings& settings);
    // Posts one asset-generation command that first applies chartPath, then
    // reloads its dependent BGM/SFX assets on the worker thread.
    AssetSubmission loadChart(const QString& chartPath, const AudioSettings& settings);
    bool outputAvailable() const;
    void setOutputDeviceId(const QString& deviceId);
    QString activeOutputDeviceId() const;
    void setBackgroundOffset(double seconds);
    void setPlaybackRate(double rate);
    void changePlaybackRate(double rate, double chartSecond);
    void applyLevels(const AudioSettings& settings);
    void configureTimeline(
        const QVector<TimelineNoteMarker>& noteMarkers,
        double playbackRate,
        const PreviewTimingSettings& timingSettings);
    void clearTimeline();
    void setPlaybackTransactionId(quint64 transactionId);

    // These return the most recent worker snapshot until their asynchronous command
    // completion arrives. They never wait for, or directly enter, the audio session.
    PlaybackSubmission preparePlayback(
        double startSecond,
        bool resumeFromPause,
        double playbackRate);
    miacode::audio::WorkerPostResult commitPlayback();
    void cancelPreparedPlayback();
    miacode::audio::WorkerPostResult applyPausedState(
        const QVector<TimelineNoteMarker>& noteMarkers,
        bool noteMarkersChanged,
        double pauseSecond,
        double playbackRate,
        const PreviewTimingSettings& timingSettings);
    PauseSubmission requestManualPause(quint64 transactionId, double wallSecond);
    DevicePauseRequest requestDeviceChangePause(
        quint64 transactionId,
        quint64 deviceSequence,
        quint64 pauseToken,
        double pauseSecond);
    // These three functions form the native device-change path. They are safe to
    // call from Core Audio's MTA callback: no QObject state is touched and the only
    // side effect is a thread-safe worker barrier post.  A call made while playback
    // is already paused posts a route-invalidation-only barrier so the next explicit
    // Play cannot retain the old endpoint.
    void armDeviceChangeCutoffClock(double startSecond, double playbackRate, quint64 transactionId);
    void disarmDeviceChangeCutoffClock();
    miacode::audio::OutputDeviceCutoff requestDeviceChangeCutoff();
    // The GUI calls this only for an explicit subsequent play request. The return
    // value forces that first request onto the cold Prepare path, never retained
    // resume, after a physical cutoff.
    bool beginManualPlaybackAfterDeviceCutoff();
    bool isDeviceCutoffActive() const noexcept;
    std::optional<Completion> takeCompletedDeviceChangeCutoff(quint64 sequence);
    PlaybackSubmission resumePlayback();
    PlaybackSubmission seekPlayback(double targetSecond, bool continuePlaying);
    void resetPlayback(double targetSecond);
    void clearPlayback();
    RetainedPlaybackMode retainedMode() const;
    RetainedBgmState retainedMusicState() const;
    quint64 playbackGeneration() const noexcept;
    quint64 assetGeneration() const noexcept;
    double chartPosition() const;
    bool hasMusic() const;
    bool isMusicRunning() const;
    double musicChartPosition() const;
    double audibleChartPosition(double fallbackSecond, double playbackRate) const;
    bool audition(const QString& kind, double gain = 1.0);
    void stopAll();

    // The only GUI-facing wait. Destructor shutdown uses the same sequence after
    // producer and callback delivery have been disabled.
    void prepareForShutdown();

    // These wrappers are intentionally available only for non-GUI command-line
    // tools. The worker rejects the facade-owning thread before it can wait.
    miacode::audio::NonGuiBarrierWaitStatus waitForReadyForNonGui(
        std::chrono::milliseconds timeout);
    miacode::audio::NonGuiBarrierWaitStatus waitForCompletionForNonGui(
        quint64 sequence,
        std::chrono::milliseconds timeout);

signals:
    void outputAvailableChanged(bool ready);
    void commandCompleted(const AudioService::Completion& completion);
    void previewPrepared(const AudioService::Completion& completion);
    void previewPlaybackStarted(const AudioService::Completion& completion);
    void previewPlaybackPaused(const AudioService::Completion& completion);
    void retainedPlaybackCompleted(const AudioService::Completion& completion);
    void auditionCompleted(const AudioService::Completion& completion);

private:
    struct CallbackState {
        std::atomic_bool deliveryEnabled{true};
    };

    struct DeviceChangeCutoffClock {
        bool armed = false;
        std::chrono::steady_clock::time_point anchoredAt;
        double startSecond = 0.0;
        double playbackRate = 1.0;
        quint64 transactionId = 0;
    };

    miacode::audio::WorkerPostResult post(miacode::audio::AudioCommand command);
    miacode::audio::WorkerPostResult postDeviceChangePauseBarrier(
        miacode::audio::AudioCommand command);
    miacode::audio::AudioCommand makeCommand(
        miacode::audio::CommandKind kind) const;
    quint64 advancePlaybackGeneration();
    void handleCompletion(const Completion& completion);
    void handleSnapshot(const miacode::audio::AudioSnapshot& snapshot);
    miacode::audio::AudioSnapshot lastSnapshot() const;
    PausePreviewResult lastPauseResult() const;
    void shutdownWorker();

    struct AudibleOffsetState {
        bool initialized = false;
        quint64 generation = 0;
        quint64 assetGeneration = 0;
        quint64 transactionId = 0;
        double offsetSeconds = 0.0;
        qint64 updatedAtNs = 0;
    };

    std::unique_ptr<miacode::audio::AudioThread> worker_;
    // Guards the one non-GUI producer (the native output notification) against worker
    // teardown. GUI methods stay on QObject's thread and retain their existing model.
    std::mutex workerLifecycleMutex_;
    std::shared_ptr<CallbackState> callbackState_;
    std::shared_ptr<miacode::audio::BassOutputCutoff> cutoff_;
    mutable std::mutex snapshotMutex_;
    miacode::audio::AudioSnapshot lastSnapshot_;
    mutable std::mutex audibleOffsetMutex_;
    mutable AudibleOffsetState audibleOffsetState_;
    std::atomic_bool acceptingCommands_{true};
    std::atomic<quint64> playbackGeneration_{1};
    std::atomic<quint64> assetGeneration_{1};
    std::atomic<quint64> transactionId_{0};
    std::atomic<quint64> deviceSequence_{0};
    std::atomic_bool deviceCutoffActive_{false};
    std::mutex deviceChangeCutoffClockMutex_;
    DeviceChangeCutoffClock deviceChangeCutoffClock_;
    std::mutex completedDeviceCutoffMutex_;
    std::optional<Completion> completedDeviceCutoff_;
};

Q_DECLARE_METATYPE(AudioService::Completion)
