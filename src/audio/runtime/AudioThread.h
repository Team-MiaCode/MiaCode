#pragma once

#include "audio/bass/BassOutputCutoff.h"
#include "audio/playback/PlaybackSession.h"
#include "audio/runtime/AudioCommand.h"
#include "audio/runtime/CommandQueue.h"

#include <QThread>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace miacode::audio {

// Periodic 1 Hz deadline tracker for audio health sampling on AudioThread.
class AudioHealthSampleSchedule {
public:
    using Clock = std::chrono::steady_clock;

    explicit AudioHealthSampleSchedule(Clock::time_point startedAt) : deadline_(startedAt + kInterval) {}

    bool isDue(Clock::time_point now) const { return now >= deadline_; }
    Clock::time_point deadline() const { return deadline_; }
    void markSampled(Clock::time_point sampledAt) { deadline_ = sampledAt + kInterval; }

private:
    static constexpr auto kInterval = std::chrono::seconds(1);
    Clock::time_point deadline_;
};

// Dedicated worker thread that owns PlaybackSession and executes queued commands serially.
class AudioThread {
public:
    // Invoked synchronously on the worker thread; must not call shutdownAndJoin() or destroy AudioThread.
    using CompletionCallback = std::function<void(const AudioCompletion&)>;
    // Invoked synchronously on the worker thread after each snapshot publication.
    using SnapshotCallback = std::function<void(const AudioSnapshot&)>;

    explicit AudioThread(AudioOutputMode outputMode = AudioOutputMode::Realtime,
                         std::shared_ptr<BassOutputCutoff> cutoff = {},
                         CompletionCallback completionCallback = {},
                         std::thread::id facadeOwningThreadId = std::this_thread::get_id(),
                         SnapshotCallback snapshotCallback = {});
    ~AudioThread();

    AudioThread(const AudioThread&) = delete;
    AudioThread& operator=(const AudioThread&) = delete;

    WorkerPostResult post(AudioCommand command);
    WorkerPostResult postDeviceChangePauseBarrier(AudioCommand command);
    AudioSnapshot snapshot() const;

    // Non-GUI synchronous wait helpers (rejects calls from the facade-owning GUI thread).
    NonGuiBarrierWaitStatus waitForReadyForNonGui(std::chrono::milliseconds timeout);
    NonGuiBarrierWaitStatus waitForCompletionForNonGui(quint64 sequence, std::chrono::milliseconds timeout);
    void shutdownAndJoin();

private:
    struct SessionSnapshot;
    struct RuntimeState;

    // Thread lifecycle
    void run();
    std::unique_ptr<PlaybackSession> createInitialSession();
    void shutdownSession(std::unique_ptr<PlaybackSession>& session);

    // Command execution
    void execute(AudioCommand command, std::unique_ptr<PlaybackSession>& session, RuntimeState& state);
    void handleReloadCommand(const AudioCommand& command, std::unique_ptr<PlaybackSession>& session,
                             AudioCompletion& completion, qint64 startedAtNs);
    void executeReload(const AudioCommand& command, std::unique_ptr<PlaybackSession>& session,
                       AudioCompletion& completion);
    void dispatchSessionCommand(const AudioCommand& command, PlaybackSession& session,
                                AudioCompletion& completion, qint64 startedAtNs);
    void executeDeviceChangePause(const AudioCommand& command, PlaybackSession& session,
                                  AudioCompletion& completion);
    void handleSessionCommandFailure(PlaybackSession& session, AudioCompletion& completion,
                                     const QString& detail, bool requireCurrentAssetGeneration,
                                     qint64 startedAtNs);
    void deliverStaleCompletion(AudioCompletion& completion, const QString& detail, qint64 startedAtNs);

    // Snapshot & completion publication
    SessionSnapshot captureSessionSnapshot(PlaybackSession& session) const;
    void applySessionSnapshotLocked(const SessionSnapshot& sessionSnapshot, bool preserveSampleTimestamp,
                                    bool updateOutputFromReadyLifecycle);
    void publishLifecycle(WorkerLifecycle lifecycle, CommandError error = CommandError::None,
                          const QString& detail = {}, const CommandIdentity* identity = nullptr,
                          int nativeErrorCode = 0);
    AudioSnapshot updateLifecycleSnapshot(WorkerLifecycle lifecycle, CommandError error,
                                          const QString& detail, const CommandIdentity* identity,
                                          int nativeErrorCode);
    bool publishAssetLifecycleIfCurrent(WorkerLifecycle lifecycle, const CommandIdentity& identity);
    void publishSessionLifecycle(WorkerLifecycle lifecycle, const SessionSnapshot& sessionSnapshot,
                                 const CommandIdentity* identity = nullptr);
    bool publishCompletion(const AudioCompletion& completion, const SessionSnapshot* sessionSnapshot = nullptr,
                           std::optional<WorkerLifecycle> lifecycle = std::nullopt,
                           bool requireCurrentAssetGeneration = false);
    void finishCompletion(AudioCompletion completion, const SessionSnapshot* sessionSnapshot = nullptr,
                          std::optional<WorkerLifecycle> lifecycle = std::nullopt,
                          bool requireCurrentAssetGeneration = false);

    // Non-GUI barrier state
    void publishNonGuiLifecycle(WorkerLifecycle lifecycle);
    void markCompletionRetiredForNonGui(quint64 sequence);
    void rememberRetiredCompletionForNonGuiLocked(quint64 sequence);
    void retainCompletionForNonGui(const AudioCompletion& completion);

    // Callback delivery
    template <typename Callback, typename Arg>
    void invokeTrackedCallback(const Callback& callback, const Arg& arg);
    void deliverCompletion(const AudioCompletion& completion);
    void deliverSnapshot(const AudioSnapshot& snapshot);

    // Health & invalidation helpers
    void sampleHealth(PlaybackSession& session, RuntimeState& state);
    void logHealthDiagnostics(const AudioHealthSample& previousSample, const AudioHealthSample& currentSample,
                              const AudioSnapshot& publishedSnapshot, RuntimeState& state) const;
    bool hasDeferredDevicePauseInvalidations() const;
    std::optional<AudioCommand> takeDeferredDevicePauseInvalidation();
    void deliverDevicePauseBarrierStale(AudioCommand command);
    void rejectQueuedCommands(CommandError error);
    bool isCurrentAssetGeneration(quint64 generation) const;

    AudioOutputMode outputMode_;
    std::shared_ptr<BassOutputCutoff> cutoff_;
    CommandQueue queue_;

    mutable std::mutex snapshotMutex_;
    AudioSnapshot snapshot_;

    mutable std::mutex assetGenerationMutex_;
    quint64 latestAssetGeneration_ = 0;

    std::mutex wakeMutex_;
    std::condition_variable wakeCv_;

    mutable std::mutex deferredDevicePauseInvalidationsMutex_;
    std::deque<AudioCommand> deferredDevicePauseInvalidations_;

    std::mutex callbackMutex_;
    std::condition_variable callbackCv_;
    CompletionCallback completionCallback_;
    SnapshotCallback snapshotCallback_;
    bool callbackDeliveryEnabled_ = true;
    std::size_t callbacksInFlight_ = 0;

    std::mutex shutdownMutex_;

    std::mutex nonGuiBarrierMutex_;
    std::condition_variable nonGuiBarrierCv_;
    std::unordered_map<quint64, AudioCompletion> nonGuiCompletions_;
    std::deque<quint64> nonGuiCompletionOrder_;
    std::unordered_set<quint64> retiredNonGuiCompletions_;
    std::deque<quint64> retiredNonGuiCompletionOrder_;
    WorkerLifecycle nonGuiLifecycle_ = WorkerLifecycle::Constructing;
    bool nonGuiShuttingDown_ = false;

    std::atomic_bool acceptingPosts_{true};
    std::atomic<quint64> nextCommandSequence_{1};
    std::atomic<quint64> latestPlaybackGeneration_{0};
    std::atomic<quint64> workerThreadId_{0};
    const std::thread::id facadeOwningThreadId_;

    // QThread manages Qt TLS through the final log and queued completion teardown.
    std::unique_ptr<QThread> thread_;
};

} // namespace miacode::audio
