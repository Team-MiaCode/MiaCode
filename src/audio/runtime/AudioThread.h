#pragma once

#include "audio/runtime/CommandQueue.h"
#include "audio/playback/PlaybackSession.h"
#include "audio/bass/BassOutputCutoff.h"
#include "audio/runtime/AudioCommand.h"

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

class PreviewAudioNonGuiBarrierSpecAccess;

class AudioHealthSampleSchedule
{
public:
    using Clock = std::chrono::steady_clock;

    explicit AudioHealthSampleSchedule(Clock::time_point startedAt)
        : deadline_(startedAt + kInterval)
    {
    }

    bool isDue(Clock::time_point now) const { return now >= deadline_; }
    Clock::time_point deadline() const { return deadline_; }
    void markSampled(Clock::time_point sampledAt) { deadline_ = sampledAt + kInterval; }

private:
    static constexpr auto kInterval = std::chrono::seconds(1);
    Clock::time_point deadline_;
};

class AudioThread
{
public:
    // Invoked synchronously on the worker thread. The callback must not call
    // shutdownAndJoin() or destroy its AudioThread.
    using CompletionCallback = std::function<void(const AudioCompletion&)>;
    // Invoked synchronously on the worker thread after a snapshot publication.
    // GUI facades must queue delivery to their QObject receiver.
    using SnapshotCallback = std::function<void(const AudioSnapshot&)>;

    explicit AudioThread(
        AudioOutputMode outputMode = AudioOutputMode::Realtime,
        std::shared_ptr<miacode::audio::BassOutputCutoff> cutoff = {},
        CompletionCallback completionCallback = {},
        std::thread::id facadeOwningThreadId = std::this_thread::get_id(),
        SnapshotCallback snapshotCallback = {});
    ~AudioThread();

    AudioThread(const AudioThread&) = delete;
    AudioThread& operator=(const AudioThread&) = delete;

    WorkerPostResult post(AudioCommand command);
    WorkerPostResult postDeviceChangePauseBarrier(AudioCommand command);
    AudioSnapshot snapshot() const;

    // These barriers are for non-GUI callers only. Calling them from the facade-owning
    // thread is a contract violation and returns FacadeOwningThread without waiting.
    // Completed and CompletionRetired are non-consuming: every caller observes the
    // same status while its bounded entry is retained (up to 128 completed and 128
    // retired sequences). Callers that need a result must wait before that window
    // is exhausted.
    NonGuiBarrierWaitStatus waitForReadyForNonGui(std::chrono::milliseconds timeout);
    NonGuiBarrierWaitStatus waitForCompletionForNonGui(
        quint64 sequence,
        std::chrono::milliseconds timeout);
    void shutdownAndJoin();

private:
    friend class PreviewAudioNonGuiBarrierSpecAccess;

    struct SessionSnapshot;
    struct RuntimeState;

    void run();
    void execute(
        AudioCommand command,
        std::unique_ptr<miacode::audio::PlaybackSession>& session,
        RuntimeState& state);
    void executeReload(
        const AudioCommand& command,
        std::unique_ptr<miacode::audio::PlaybackSession>& session,
        RuntimeState& state,
        AudioCompletion& completion);
    SessionSnapshot captureSessionSnapshot(miacode::audio::PlaybackSession& session) const;
    void publishLifecycle(
        WorkerLifecycle lifecycle,
        CommandError error = CommandError::None,
        const QString& detail = {},
        const CommandIdentity* identity = nullptr,
        int nativeErrorCode = 0);
    AudioSnapshot updateLifecycleSnapshot(
        WorkerLifecycle lifecycle,
        CommandError error,
        const QString& detail,
        const CommandIdentity* identity,
        int nativeErrorCode);
    bool publishAssetLifecycleIfCurrent(
        WorkerLifecycle lifecycle,
        const CommandIdentity& identity);
    void publishSessionLifecycle(
        WorkerLifecycle lifecycle,
        const SessionSnapshot& backendSnapshot,
        const CommandIdentity* identity = nullptr);
    bool publishCompletion(
        const AudioCompletion& completion,
        const SessionSnapshot* backendSnapshot = nullptr,
        std::optional<WorkerLifecycle> lifecycle = std::nullopt,
        bool requireCurrentAssetGeneration = false);
    void finishCompletion(
        AudioCompletion completion,
        const SessionSnapshot* backendSnapshot = nullptr,
        std::optional<WorkerLifecycle> lifecycle = std::nullopt,
        bool requireCurrentAssetGeneration = false);
    void publishNonGuiLifecycle(WorkerLifecycle lifecycle);
    void setNonGuiWaitEnrollmentObserverForTest(std::function<void()> observer);
    void markCompletionRetiredForNonGui(quint64 sequence);
    void rememberRetiredCompletionForNonGuiLocked(quint64 sequence);
    void retainCompletionForNonGui(const AudioCompletion& completion);
    void deliverCompletion(const AudioCompletion& completion);
    void deliverSnapshot(const AudioSnapshot& snapshot);
    void sampleHealth(
        miacode::audio::PlaybackSession& session,
        RuntimeState& state);
    bool hasDeferredDevicePauseInvalidations() const;
    std::optional<AudioCommand> takeDeferredDevicePauseInvalidation();
    void deliverDevicePauseBarrierStale(AudioCommand command);
    void rejectQueuedCommands(CommandError error);
    bool isCurrentAssetGeneration(quint64 generation) const;

    AudioOutputMode outputMode_;
    std::shared_ptr<miacode::audio::BassOutputCutoff> cutoff_;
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
    std::condition_variable stateCv_;

    std::mutex nonGuiBarrierMutex_;
    std::condition_variable nonGuiBarrierCv_;
    std::unordered_map<quint64, AudioCompletion> nonGuiCompletions_;
    std::deque<quint64> nonGuiCompletionOrder_;
    std::unordered_set<quint64> retiredNonGuiCompletions_;
    std::deque<quint64> retiredNonGuiCompletionOrder_;
    WorkerLifecycle nonGuiLifecycle_ = WorkerLifecycle::Constructing;
    bool nonGuiShuttingDown_ = false;
    std::function<void()> nonGuiWaitEnrollmentObserverForTest_;

    std::atomic_bool acceptingPosts_{true};
    std::atomic<quint64> nextCommandSequence_{1};
    std::atomic<quint64> latestPlaybackGeneration_{0};
    std::atomic<quint64> workerThreadId_{0};
    const std::thread::id facadeOwningThreadId_;
    // A QThread rather than std::thread: run() constructs the QObject session
    // here. Qt adopts a std::thread that does so, and with MinGW its adopted-
    // thread cleanup faults once winpthreads has torn down the thread's TLS
    // (see openAppendFile in common/DebugLog.cpp); a QThread is set up and torn
    // down by Qt itself.
    std::unique_ptr<QThread> thread_;
};

}  // namespace miacode::audio
