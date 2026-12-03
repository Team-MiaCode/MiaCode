#pragma once

#include "audio/devices/OutputDeviceCutoff.h"
#include "audio/runtime/AudioCommand.h"

#include <QObject>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>

namespace miacode::audio {
class AudioThread;
class BassOutputCutoff;
}

// Thread-safe GUI-facing facade over AudioThread. All playback operations are
// posted asynchronously and report authoritative results through Qt signals.
class AudioService : public QObject {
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

    // fallbackSecond is a snapshot estimate only; wait for the matching Completion
    // before treating the worker position as authoritative.
    struct PlaybackSubmission {
        miacode::audio::CommandIdentity identity;
        miacode::audio::WorkerPostResult post;
        double fallbackSecond = 0.0;
    };

    // --- Lifecycle ---

    explicit AudioService(QObject* parent = nullptr);
    explicit AudioService(miacode::audio::AudioOutputMode outputMode, QObject* parent = nullptr);
    ~AudioService() override;

    // The only GUI-facing wait; drains worker execution and disables callback delivery.
    void prepareForShutdown();

    // --- Assets & configuration ---

    AssetSubmission reloadAssets(const AudioSettings& settings);
    AssetSubmission loadChart(const QString& chartPath, const AudioSettings& settings);
    void setOutputDeviceId(const QString& deviceId);
    void setBackgroundOffset(double seconds);
    void setPlaybackRate(double rate);
    void changePlaybackRate(double rate, double chartSecond);
    void applyLevels(const AudioSettings& settings);
    miacode::audio::WorkerPostResult configureTimeline(const QVector<TimelineNoteMarker>& noteMarkers,
                                                       double playbackRate,
                                                       const PreviewTimingSettings& timingSettings);
    void clearTimeline();
    void setPlaybackTransactionId(quint64 transactionId);

    // --- Transport & audition ---

    PlaybackSubmission preparePlayback(double startSecond, bool resumeFromPause, double playbackRate);
    miacode::audio::WorkerPostResult commitPlayback();
    void cancelPreparedPlayback();
    PauseSubmission requestManualPause(quint64 transactionId, double wallSecond);
    DevicePauseRequest requestDeviceChangePause(quint64 transactionId, quint64 deviceSequence,
                                                quint64 pauseToken, double pauseSecond);
    PlaybackSubmission resumePlayback(double requestedSecond);
    PlaybackSubmission seekPlayback(double targetSecond, bool continuePlaying);
    void resetPlayback(double targetSecond);
    void clearPlayback();
    bool audition(const QString& kind, double gain = 1.0);
    void stopAll();

    // --- Device-change cutoff coordination ---

    void armDeviceChangeCutoffClock(double startSecond, double playbackRate, quint64 transactionId);
    void disarmDeviceChangeCutoffClock();

    // Safe to call from native OS audio notification threads without touching QObject state.
    miacode::audio::OutputDeviceCutoff requestDeviceChangeCutoff();

    // Clears the cutoff boundary on an explicit subsequent Play; returns true if the
    // caller must cold-prepare instead of resuming a retained stream.
    bool beginManualPlaybackAfterDeviceCutoff();
    bool isDeviceCutoffActive() const noexcept;
    std::optional<Completion> takeCompletedDeviceChangeCutoff(quint64 sequence);

    // --- State queries ---

    bool outputAvailable() const;
    QString activeOutputDeviceId() const;
    RetainedPlaybackMode retainedMode() const;
    RetainedBgmState retainedMusicState() const;
    quint64 playbackGeneration() const noexcept;
    quint64 assetGeneration() const noexcept;
    double chartPosition() const;
    bool hasMusic() const;
    bool isMusicRunning() const;
    double musicChartPosition() const;
    double audibleChartPosition(double fallbackSecond, double playbackRate) const;

    // --- Non-GUI barriers (CLI tools & specs only) ---

    miacode::audio::NonGuiBarrierWaitStatus waitForReadyForNonGui(std::chrono::milliseconds timeout);
    miacode::audio::NonGuiBarrierWaitStatus waitForCompletionForNonGui(quint64 sequence,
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

    struct AudibleOffsetState {
        bool initialized = false;
        quint64 generation = 0;
        quint64 assetGeneration = 0;
        quint64 transactionId = 0;
        double offsetSeconds = 0.0;
        qint64 updatedAtNs = 0;
    };

    AssetSubmission submitAssetReload(miacode::audio::ReloadAssetsRequest request);
    PlaybackSubmission submitPlaybackCommand(miacode::audio::CommandKind kind,
                                             miacode::audio::AudioCommand::Payload payload,
                                             double fallbackSecond);
    miacode::audio::WorkerPostResult post(miacode::audio::AudioCommand command);
    miacode::audio::WorkerPostResult postDeviceChangePauseBarrier(miacode::audio::AudioCommand command);
    void emitRejectedCompletion(miacode::audio::CommandKind kind,
                                const miacode::audio::CommandIdentity& identity,
                                const miacode::audio::WorkerPostResult& result, const QString& detail);
    miacode::audio::AudioCommand makeCommand(miacode::audio::CommandKind kind) const;
    quint64 advancePlaybackGeneration();

    void handleCompletion(const Completion& completion);
    void handleSnapshot(const miacode::audio::AudioSnapshot& snapshot);
    miacode::audio::AudioSnapshot lastSnapshot() const;
    void shutdownWorker();

    std::unique_ptr<miacode::audio::AudioThread> worker_;
    // Guards the native output notification thread against worker teardown.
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
