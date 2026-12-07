#include "audio/runtime/AudioThread.h"

#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/Mmcss.h"
#include "common/ThreadScheduling.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <stdexcept>
#include <utility>

namespace miacode::audio {
namespace {

using SteadyClock = std::chrono::steady_clock;

thread_local AudioThread* currentAudioThread = nullptr;

constexpr std::size_t kNonGuiCompletionRetentionCapacity = 128;
constexpr qint64 kNsPerMs = 1'000'000;
constexpr double kNsPerMsFloat = 1'000'000.0;
constexpr double kSameBlockPositionEpsilon = 1.0e-6;

qint64 steadyNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(SteadyClock::now().time_since_epoch()).count();
}

quint64 currentThreadId() {
    quint64 value = static_cast<quint64>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return value == 0 ? 1 : value;
}

QString exceptionDetail(const std::exception& error) {
    return QString::fromUtf8(error.what());
}

bool runtimeAudioDebugEnabled() {
    return debug_options::audioDebugOutputEnabled();
}

void appendAudioDebugLog(const QString& message) {
    if (!runtimeAudioDebugEnabled()) {
        return;
    }
    debug_log::appendLine(debug_log::Channel::Audio, QString(), message);
}

void recordFirstFailure(AudioCompletion& completion, const QString& detail, int nativeErrorCode) {
    if (completion.error != CommandError::None) {
        return;
    }
    completion.error = CommandError::EngineFailure;
    completion.success = false;
    completion.detail = detail;
    completion.nativeErrorCode = nativeErrorCode;
}

void recordOutputStatus(AudioCompletion& completion, const PlaybackSession& session, bool requiresOutput) {
    completion.audioEngineUnavailable = !session.outputAvailable()
        && (requiresOutput || completion.nativeErrorCode != 0 || session.nativeErrorCode() != 0);
    if (completion.nativeErrorCode == 0) {
        completion.nativeErrorCode = session.nativeErrorCode();
    }
    if (completion.detail.isEmpty()) {
        if (completion.audioEngineUnavailable) {
            completion.detail = QStringLiteral("audio output unavailable, silent playback remains ready");
        } else if (!session.hasMusic() && completion.nativeErrorCode != 0) {
            completion.detail = QStringLiteral("background track unavailable, sound effects remain ready");
        }
    }
}

void updateAtomicMax(std::atomic<quint64>& target, quint64 candidate) {
    quint64 observed = target.load(std::memory_order_acquire);
    while (observed < candidate
           && !target.compare_exchange_weak(observed, candidate, std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {}
}

} // namespace

struct AudioThread::SessionSnapshot {
    QString engineId;
    QString activeOutputDeviceId;
    bool outputAvailable = false;
    bool musicAvailable = false;
    bool musicRunning = false;
    double preparedSecond = 0.0;
    double authoritativeSecond = 0.0;
    double musicChartSeconds = 0.0;
    qint64 backgroundSampledAtNs = 0;
    RetainedPlaybackMode retainedMode = RetainedPlaybackMode::None;
    RetainedBgmState retainedMusicState = RetainedBgmState::NoneLoaded;
};

struct AudioThread::RuntimeState {
    quint64 pauseBarrierGeneration = 0;
    health::StallTracker healthStallTracker;
    double lastHealthLogSecond = -1.0;
};

// --- Lifecycle & public API ---

AudioThread::AudioThread(AudioOutputMode outputMode, std::shared_ptr<BassOutputCutoff> cutoff,
                         CompletionCallback completionCallback, std::thread::id facadeOwningThreadId,
                         SnapshotCallback snapshotCallback)
    : outputMode_(outputMode), cutoff_(cutoff ? std::move(cutoff) : std::make_shared<BassOutputCutoff>()),
      completionCallback_(std::move(completionCallback)), snapshotCallback_(std::move(snapshotCallback)),
      facadeOwningThreadId_(facadeOwningThreadId) {
    thread_.reset(QThread::create([this] { run(); }));
    thread_->start();
}

AudioThread::~AudioThread() {
    shutdownAndJoin();
}

WorkerPostResult AudioThread::post(AudioCommand command) {
    const quint64 sequence = nextCommandSequence_.fetch_add(1, std::memory_order_relaxed);
    command.identity.sequence = sequence;
    command.enqueuedAtNs = steadyNowNs();

    const CommandPolicy policy = commandPolicy(command.kind);
    if (policy.usesPlaybackGeneration) {
        updateAtomicMax(latestPlaybackGeneration_, command.identity.generation);
    }
    const quint64 assetGeneration = command.identity.assetGeneration;

    if (!acceptingPosts_.load(std::memory_order_acquire)) {
        return {false, false, false, CommandError::ShuttingDown, sequence};
    }

    EnqueueResult result;
    {
        std::lock_guard wakeLock(wakeMutex_);
        if (!acceptingPosts_.load(std::memory_order_acquire)) {
            return {false, false, false, CommandError::ShuttingDown, sequence};
        }

        if (policy.usesAssetGeneration) {
            std::lock_guard assetLock(assetGenerationMutex_);
            result = queue_.enqueue(std::move(command));
            if (result.accepted) {
                latestAssetGeneration_ = std::max(latestAssetGeneration_, assetGeneration);
            }
        } else {
            result = queue_.enqueue(std::move(command));
        }
    }

    if (result.retiredSequence != 0) {
        markCompletionRetiredForNonGui(result.retiredSequence);
    }
    if (result.accepted) {
        wakeCv_.notify_one();
    }
    return {result.accepted, result.replaced, result.coalesced, result.error, sequence};
}

WorkerPostResult AudioThread::postDeviceChangePauseBarrier(AudioCommand command) {
    const quint64 sequence = nextCommandSequence_.fetch_add(1, std::memory_order_relaxed);
    command.identity.sequence = sequence;
    command.enqueuedAtNs = steadyNowNs();
    const quint64 generation = command.identity.generation;

    if (command.kind != CommandKind::DeviceChangePause) {
        return {false, false, false, CommandError::EngineFailure, sequence};
    }
    if (!acceptingPosts_.load(std::memory_order_acquire)) {
        return {false, false, false, CommandError::ShuttingDown, sequence};
    }

    EnqueueResult result;
    {
        std::lock_guard wakeLock(wakeMutex_);
        if (!acceptingPosts_.load(std::memory_order_acquire)) {
            return {false, false, false, CommandError::ShuttingDown, sequence};
        }

        result = queue_.enqueueDeviceChangePauseBarrier(std::move(command));
        if (result.accepted) {
            updateAtomicMax(latestPlaybackGeneration_, generation);
            cutoff_->setPlaybackBoundary(generation);
        }
        if (!result.invalidatedCommands.empty()) {
            std::lock_guard invalidatedLock(deferredDevicePauseInvalidationsMutex_);
            for (AudioCommand& invalidated : result.invalidatedCommands) {
                deferredDevicePauseInvalidations_.push_back(std::move(invalidated));
            }
        }
    }

    if (result.retiredSequence != 0) {
        markCompletionRetiredForNonGui(result.retiredSequence);
    }
    if (result.accepted || !result.invalidatedCommands.empty()) {
        wakeCv_.notify_one();
    }
    return {result.accepted, result.replaced, result.coalesced, result.error, sequence};
}

AudioSnapshot AudioThread::snapshot() const {
    std::lock_guard lock(snapshotMutex_);
    return snapshot_;
}

NonGuiBarrierWaitStatus AudioThread::waitForReadyForNonGui(std::chrono::milliseconds timeout) {
    if (std::this_thread::get_id() == facadeOwningThreadId_) {
        return NonGuiBarrierWaitStatus::FacadeOwningThread;
    }

    std::unique_lock lock(nonGuiBarrierMutex_);
    const bool readyOrStopped = nonGuiBarrierCv_.wait_for(
        lock, timeout, [this] { return nonGuiLifecycle_ == WorkerLifecycle::Ready || nonGuiShuttingDown_; });
    if (!readyOrStopped) {
        return NonGuiBarrierWaitStatus::Timeout;
    }
    return nonGuiShuttingDown_ ? NonGuiBarrierWaitStatus::ShuttingDown : NonGuiBarrierWaitStatus::Ready;
}

NonGuiBarrierWaitStatus AudioThread::waitForCompletionForNonGui(quint64 sequence,
                                                                std::chrono::milliseconds timeout) {
    if (std::this_thread::get_id() == facadeOwningThreadId_) {
        return NonGuiBarrierWaitStatus::FacadeOwningThread;
    }

    std::unique_lock lock(nonGuiBarrierMutex_);
    const bool resolved = nonGuiBarrierCv_.wait_for(lock, timeout, [this, sequence] {
        return nonGuiCompletions_.contains(sequence) || retiredNonGuiCompletions_.contains(sequence)
            || nonGuiShuttingDown_;
    });
    if (!resolved) {
        return NonGuiBarrierWaitStatus::Timeout;
    }

    if (nonGuiShuttingDown_) {
        return NonGuiBarrierWaitStatus::ShuttingDown;
    }
    if (nonGuiCompletions_.contains(sequence)) {
        return NonGuiBarrierWaitStatus::Completed;
    }
    if (retiredNonGuiCompletions_.contains(sequence)) {
        return NonGuiBarrierWaitStatus::CompletionRetired;
    }
    return NonGuiBarrierWaitStatus::ShuttingDown;
}

void AudioThread::shutdownAndJoin() {
    if (currentAudioThread == this) {
        throw std::logic_error("AudioThread::shutdownAndJoin must not be called from its worker thread");
    }

    std::unique_lock shutdownLock(shutdownMutex_);
    if (thread_ == nullptr) {
        return;
    }

    // Close the producer gate before locking wakeMutex_ so busy posters cannot starve shutdown.
    acceptingPosts_.store(false, std::memory_order_release);

    {
        std::scoped_lock gateLock(callbackMutex_, wakeMutex_);
        callbackDeliveryEnabled_ = false;
        {
            std::lock_guard barrierLock(nonGuiBarrierMutex_);
            nonGuiShuttingDown_ = true;
        }

        AudioCommand shutdown = makeHigh(CommandKind::Shutdown);
        shutdown.identity.sequence = nextCommandSequence_.fetch_add(1, std::memory_order_relaxed);
        shutdown.enqueuedAtNs = steadyNowNs();
        queue_.beginShutdown(std::move(shutdown));
    }

    nonGuiBarrierCv_.notify_all();
    wakeCv_.notify_one();

    {
        std::unique_lock callbackLock(callbackMutex_);
        callbackCv_.wait(callbackLock, [this] { return callbacksInFlight_ == 0; });
    }

    thread_->wait();
    thread_.reset();
}

// --- Worker thread main loop ---

void AudioThread::run() {
    const InteractiveThreadSchedulingScope scheduling("preview_audio");
    currentAudioThread = this;
    workerThreadId_.store(currentThreadId(), std::memory_order_release);
    publishLifecycle(WorkerLifecycle::Constructing);

    RuntimeState state;
    std::unique_ptr<PlaybackSession> session = createInitialSession();
    AudioHealthSampleSchedule healthSchedule(SteadyClock::now());

    for (;;) {
        std::optional<AudioCommand> command;
        std::optional<AudioCommand> invalidatedCommand;
        {
            std::unique_lock wakeLock(wakeMutex_);
            wakeCv_.wait_until(wakeLock, healthSchedule.deadline(),
                               [this] { return !queue_.empty() || hasDeferredDevicePauseInvalidations(); });
            if (state.pauseBarrierGeneration != 0) {
                invalidatedCommand = takeDeferredDevicePauseInvalidation();
            }
            if (!invalidatedCommand) {
                command = queue_.takeNext();
            }
        }

        if (invalidatedCommand) {
            deliverDevicePauseBarrierStale(std::move(*invalidatedCommand));
            continue;
        }

        if (!command) {
            if (session != nullptr && healthSchedule.isDue(SteadyClock::now())) {
                sampleHealth(*session, state);
                healthSchedule.markSampled(SteadyClock::now());
            }
            continue;
        }

        if (command->kind == CommandKind::Shutdown) {
            rejectQueuedCommands(CommandError::ShuttingDown);
            break;
        }

        execute(std::move(*command), session, state);

        if (session != nullptr && healthSchedule.isDue(SteadyClock::now())) {
            sampleHealth(*session, state);
            healthSchedule.markSampled(SteadyClock::now());
        }
    }

    shutdownSession(session);
    currentAudioThread = nullptr;
}

std::unique_ptr<PlaybackSession> AudioThread::createInitialSession() {
    try {
        auto session = std::make_unique<PlaybackSession>(outputMode_, cutoff_);
        const SessionSnapshot sessionSnapshot = captureSessionSnapshot(*session);
        publishSessionLifecycle(WorkerLifecycle::Ready, sessionSnapshot);
        return session;
    } catch (const std::exception& error) {
        publishLifecycle(WorkerLifecycle::Degraded, CommandError::EngineUnavailable, exceptionDetail(error));
    } catch (...) {
        publishLifecycle(WorkerLifecycle::Degraded, CommandError::EngineUnavailable,
                         QStringLiteral("audio session construction failed"));
    }
    return nullptr;
}

void AudioThread::shutdownSession(std::unique_ptr<PlaybackSession>& session) {
    publishLifecycle(WorkerLifecycle::ShuttingDown, CommandError::ShuttingDown);

    CommandError shutdownError = CommandError::None;
    QString shutdownDetail;
    int shutdownNativeErrorCode = 0;

    if (session != nullptr) {
        session->clearNativeErrorCode();
        try {
            session->prepareForShutdown();
        } catch (const std::exception& error) {
            shutdownError = CommandError::EngineFailure;
            shutdownDetail = exceptionDetail(error);
            shutdownNativeErrorCode = session->nativeErrorCode();
            publishLifecycle(WorkerLifecycle::ShuttingDown, shutdownError, shutdownDetail, nullptr,
                             shutdownNativeErrorCode);
        } catch (...) {
            shutdownError = CommandError::EngineFailure;
            shutdownDetail = QStringLiteral("unknown session shutdown failure");
            shutdownNativeErrorCode = session->nativeErrorCode();
            publishLifecycle(WorkerLifecycle::ShuttingDown, shutdownError, shutdownDetail, nullptr,
                             shutdownNativeErrorCode);
        }
    }

    session.reset();
    rejectQueuedCommands(CommandError::ShuttingDown);
    publishLifecycle(WorkerLifecycle::Stopped, shutdownError, shutdownDetail, nullptr,
                     shutdownNativeErrorCode);
}

// --- Command execution ---

void AudioThread::execute(AudioCommand command, std::unique_ptr<PlaybackSession>& session,
                          RuntimeState& state) {
    const qint64 startedAtNs = steadyNowNs();

    AudioCompletion completion;
    completion.kind = command.kind;
    completion.identity = command.identity;
    completion.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
    completion.queueDelayNs = std::max<qint64>(0, startedAtNs - command.enqueuedAtNs);

    const CommandPolicy policy = commandPolicy(command.kind);
    const auto isAssetStale = [&] {
        return policy.usesAssetGeneration && !isCurrentAssetGeneration(command.identity.assetGeneration);
    };

    // Pre-execution staleness checks.
    if (policy.invalidatedByPlaybackBoundary
        && command.identity.generation < latestPlaybackGeneration_.load(std::memory_order_acquire)) {
        deliverStaleCompletion(completion, QStringLiteral("playback request superseded before execution"),
                               startedAtNs);
        return;
    }
    if (command.kind != CommandKind::ReloadAssets && isAssetStale()) {
        deliverStaleCompletion(completion, QStringLiteral("asset generation was superseded before execution"),
                               startedAtNs);
        return;
    }
    if (command.kind == CommandKind::DeviceChangePause) {
        state.pauseBarrierGeneration = std::max(state.pauseBarrierGeneration, command.identity.generation);
    } else if (policy.invalidatedByPlaybackBoundary && state.pauseBarrierGeneration != 0
               && command.identity.generation < state.pauseBarrierGeneration) {
        deliverStaleCompletion(completion,
                               QStringLiteral("device pause barrier superseded queued playback command"),
                               startedAtNs);
        return;
    }

    // Asset reload has its own lifecycle transition path (Loading -> Ready/Degraded).
    if (command.kind == CommandKind::ReloadAssets) {
        handleReloadCommand(command, session, completion, startedAtNs);
        return;
    }

    if (session == nullptr) {
        completion.error = CommandError::EngineUnavailable;
        completion.success = false;
        completion.detail = QStringLiteral("preview audio session is unavailable");
        completion.audioEngineUnavailable = true;
        completion.nativeErrorCode = 0;
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, nullptr, std::nullopt, policy.usesAssetGeneration);
        return;
    }

    session->clearNativeErrorCode();

    try {
        if (policy.requiresTransaction && command.kind != CommandKind::DeviceChangePause) {
            session->setPlaybackTransactionId(command.identity.transactionId);
        }

        dispatchSessionCommand(command, *session, completion, startedAtNs);

        // Post-execution staleness checks.
        if (policy.invalidatedByPlaybackBoundary
            && command.identity.generation < latestPlaybackGeneration_.load(std::memory_order_acquire)) {
            session->stopAll();
            deliverStaleCompletion(completion, QStringLiteral("playback request superseded during execution"),
                                   startedAtNs);
            return;
        }
        if (isAssetStale()) {
            deliverStaleCompletion(completion,
                                   QStringLiteral("asset generation was superseded during execution"),
                                   startedAtNs);
            return;
        }

        const bool requiresOutput = outputMode_ == AudioOutputMode::Silent
            || command.kind == CommandKind::Prepare || command.kind == CommandKind::Commit
            || command.kind == CommandKind::ResumeRetained || command.kind == CommandKind::Audition
            || (command.kind == CommandKind::SeekRetained && command.request<SeekRequest>().continuePlaying);
        recordOutputStatus(completion, *session, requiresOutput);
        const SessionSnapshot sessionSnapshot = captureSessionSnapshot(*session);
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, &sessionSnapshot, std::nullopt, policy.usesAssetGeneration);
    } catch (const std::exception& error) {
        handleSessionCommandFailure(*session, completion, exceptionDetail(error), policy.usesAssetGeneration,
                                    startedAtNs);
    } catch (...) {
        handleSessionCommandFailure(*session, completion, QStringLiteral("unknown session command failure"),
                                    policy.usesAssetGeneration, startedAtNs);
    }
}

void AudioThread::handleReloadCommand(const AudioCommand& command, std::unique_ptr<PlaybackSession>& session,
                                      AudioCompletion& completion, qint64 startedAtNs) {
    executeReload(command, session, completion);

    if (completion.error == CommandError::Stale) {
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        deliverCompletion(completion);
        return;
    }

    if (!completion.success || session == nullptr) {
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, nullptr, WorkerLifecycle::Degraded, true);
        return;
    }

    try {
        const SessionSnapshot sessionSnapshot = captureSessionSnapshot(*session);
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, &sessionSnapshot, WorkerLifecycle::Ready, true);
    } catch (const std::exception& error) {
        completion.success = false;
        completion.error = CommandError::EngineFailure;
        completion.detail = exceptionDetail(error);
        completion.nativeErrorCode = session->nativeErrorCode();
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, nullptr, WorkerLifecycle::Degraded, true);
    } catch (...) {
        completion.success = false;
        completion.error = CommandError::EngineFailure;
        completion.detail = QStringLiteral("unknown session failure during reload snapshot capture");
        completion.nativeErrorCode = session->nativeErrorCode();
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, nullptr, WorkerLifecycle::Degraded, true);
    }
}

void AudioThread::executeReload(const AudioCommand& command, std::unique_ptr<PlaybackSession>& session,
                                AudioCompletion& completion) {
    const auto& request = command.request<ReloadAssetsRequest>();
    if (!publishAssetLifecycleIfCurrent(WorkerLifecycle::Loading, command.identity)) {
        completion.success = false;
        completion.error = CommandError::Stale;
        completion.detail = QStringLiteral("asset generation was superseded before loading publication");
        return;
    }

    try {
        if (!session) {
            session = std::make_unique<PlaybackSession>(outputMode_, cutoff_);
        }
        session->clearNativeErrorCode();
        if (request.replaceChart) {
            session->setChartPath(request.chartPath);
        }
        session->reloadAssets(request.settings);

        recordOutputStatus(completion, *session, outputMode_ == AudioOutputMode::Silent);
        if (!isCurrentAssetGeneration(command.identity.assetGeneration)) {
            completion.success = false;
            completion.error = CommandError::Stale;
            completion.detail = QStringLiteral("asset generation was superseded during reload");
        }
    } catch (const std::exception& error) {
        if (!isCurrentAssetGeneration(command.identity.assetGeneration)) {
            completion.success = false;
            completion.error = CommandError::Stale;
            completion.detail = QStringLiteral("superseded reload failed after newer asset state was posted");
            return;
        }
        completion.success = false;
        completion.error = session != nullptr ? CommandError::EngineFailure : CommandError::EngineUnavailable;
        completion.detail = exceptionDetail(error);
        completion.nativeErrorCode = session != nullptr ? session->nativeErrorCode() : 0;
    } catch (...) {
        if (!isCurrentAssetGeneration(command.identity.assetGeneration)) {
            completion.success = false;
            completion.error = CommandError::Stale;
            completion.detail = QStringLiteral("superseded reload had an unknown failure");
            return;
        }
        completion.success = false;
        completion.error = session != nullptr ? CommandError::EngineFailure : CommandError::EngineUnavailable;
        completion.detail = QStringLiteral("unknown session reload failure");
        completion.nativeErrorCode = session != nullptr ? session->nativeErrorCode() : 0;
    }
}

void AudioThread::dispatchSessionCommand(const AudioCommand& command, PlaybackSession& session,
                                         AudioCompletion& completion, qint64 startedAtNs) {
    switch (command.kind) {
    case CommandKind::Shutdown:
        completion.error = CommandError::ShuttingDown;
        completion.success = false;
        break;

    case CommandKind::DeviceChangePause:
        executeDeviceChangePause(command, session, completion);
        break;

    case CommandKind::ManualPause: {
        const auto& request = command.request<PauseRequest>();
        if (!session.outputAvailable()) {
            session.resetPlayback(request.chartSeconds);
        }
        completion.pauseResult = session.pausePlayback(request.chartSeconds);
        completion.value = completion.pauseResult.pauseSecond;
        break;
    }

    case CommandKind::StopAll:
        session.stopAll();
        break;

    case CommandKind::SetOutputDevice:
        session.setOutputDeviceId(command.request<OutputDeviceRequest>().deviceId);
        break;

    case CommandKind::ReloadAssets:
        throw std::logic_error("asset command entered transport dispatch");

    case CommandKind::SetBackgroundOffset:
        session.setBackgroundOffset(command.request<BackgroundOffsetRequest>().offsetSeconds);
        break;

    case CommandKind::SetBackgroundRate:
        session.setPlaybackRate(command.request<PlaybackRateRequest>().playbackRate);
        break;

    case CommandKind::ApplyRateAtSecond: {
        const auto& request = command.request<PlaybackRateRequest>();
        session.changePlaybackRate(request.playbackRate, request.chartSeconds);
        break;
    }

    case CommandKind::ApplyLevels:
        session.applyLevels(command.request<MixLevelsRequest>().settings);
        break;

    case CommandKind::ConfigureTimeline: {
        const auto& request = command.request<TimelineRequest>();
        session.configureTimeline(request.noteMarkers, request.playbackRate, request.timingSettings);
        break;
    }

    case CommandKind::ClearTimeline:
        session.clearTimeline();
        break;

    case CommandKind::Prepare: {
        const auto& request = command.request<PrepareRequest>();
        session.setPlaybackGeneration(command.identity.generation);
        completion.value =
            session.preparePlayback(request.chartSeconds, request.resumeFromPause, request.playbackRate);
        break;
    }

    case CommandKind::Commit:
        session.commitPlayback();
        completion.commitMonotonicNs = session.lastCommitMonotonicNs();
        if (completion.commitMonotonicNs < startedAtNs) {
            completion.commitMonotonicNs = 0;
        }
        break;

    case CommandKind::Cancel:
        session.cancelPreparedPlayback();
        break;

    case CommandKind::ResumeRetained:
        session.setPlaybackGeneration(command.identity.generation);
        completion.value = session.resumePlayback(command.request<PositionRequest>().chartSeconds);
        break;

    case CommandKind::SeekRetained: {
        const auto& request = command.request<SeekRequest>();
        session.setPlaybackGeneration(command.identity.generation);
        completion.value = session.seekPlayback(request.chartSeconds, request.continuePlaying);
        break;
    }

    case CommandKind::ResetRetained:
        session.resetPlayback(command.request<PositionRequest>().chartSeconds);
        break;

    case CommandKind::ClearRetained:
        session.clearPlayback();
        break;

    case CommandKind::Audition: {
        const auto& request = command.request<AuditionRequest>();
        completion.value = session.audition(request.sound, request.gain) ? 1.0 : 0.0;
        if (completion.value == 0.0) {
            completion.success = false;
            completion.error = CommandError::EngineFailure;
            completion.detail = QStringLiteral("sound audition unavailable");
            completion.nativeErrorCode = session.nativeErrorCode();
        }
        break;
    }
    }
}

void AudioThread::executeDeviceChangePause(const AudioCommand& command, PlaybackSession& session,
                                           AudioCompletion& completion) {
    const auto attemptStep = [&](auto&& operation) {
        try {
            operation();
        } catch (const std::exception& error) {
            recordFirstFailure(completion, exceptionDetail(error), session.nativeErrorCode());
        } catch (...) {
            recordFirstFailure(completion, QStringLiteral("unknown session command failure"),
                               session.nativeErrorCode());
        }
    };

    const auto& request = command.request<PauseRequest>();
    if (!request.invalidateOutputOnly) {
        attemptStep([&] {
            session.setPlaybackTransactionId(command.identity.transactionId);
            completion.pauseResult = session.pausePlayback(request.chartSeconds);
            completion.pauseResult.pauseSecond = request.chartSeconds;
            completion.value = request.chartSeconds;
        });
    }

    // Always release the stale output route even if the pause step failed.
    attemptStep([&] {
        const std::optional<double> cutoffSecond =
            request.invalidateOutputOnly ? std::nullopt : std::optional<double>(request.chartSeconds);
        session.invalidateOutputDevice(cutoffSecond);
    });
}

void AudioThread::handleSessionCommandFailure(PlaybackSession& session, AudioCompletion& completion,
                                              const QString& detail, bool requireCurrentAssetGeneration,
                                              qint64 startedAtNs) {
    recordFirstFailure(completion, detail, session.nativeErrorCode());
    session.invalidateOutputDevice();
    completion.audioEngineUnavailable = true;

    const SessionSnapshot failedSnapshot = captureSessionSnapshot(session);
    completion.executionDurationNs = steadyNowNs() - startedAtNs;
    finishCompletion(completion, &failedSnapshot, WorkerLifecycle::Ready, requireCurrentAssetGeneration);
}

void AudioThread::deliverStaleCompletion(AudioCompletion& completion, const QString& detail,
                                         qint64 startedAtNs) {
    completion.error = CommandError::Stale;
    completion.success = false;
    completion.detail = detail;
    completion.executionDurationNs = steadyNowNs() - startedAtNs;
    deliverCompletion(completion);
}

// --- Snapshot & completion publication ---

AudioThread::SessionSnapshot AudioThread::captureSessionSnapshot(PlaybackSession& session) const {
    SessionSnapshot state;
    state.engineId = session.engineId();
    state.activeOutputDeviceId = session.activeOutputDeviceId();
    state.outputAvailable = session.outputAvailable();
    state.musicAvailable = session.hasMusic();
    state.musicRunning = session.isMusicRunning();
    state.preparedSecond = session.preparedPosition();
    state.authoritativeSecond = session.chartPosition();
    state.musicChartSeconds = session.musicChartPosition();
    state.backgroundSampledAtNs = steadyNowNs();
    state.retainedMode = session.retainedMode();
    state.retainedMusicState = session.retainedMusicState();
    return state;
}

void AudioThread::applySessionSnapshotLocked(const SessionSnapshot& sessionSnapshot,
                                             bool preserveSampleTimestamp,
                                             bool updateOutputFromReadyLifecycle) {
    snapshot_.engineId = sessionSnapshot.engineId;
    snapshot_.activeOutputDeviceId = sessionSnapshot.activeOutputDeviceId;
    snapshot_.outputAvailable = updateOutputFromReadyLifecycle
        ? (snapshot_.lifecycle == WorkerLifecycle::Ready && sessionSnapshot.outputAvailable)
        : sessionSnapshot.outputAvailable;
    snapshot_.musicAvailable = sessionSnapshot.musicAvailable;
    snapshot_.musicRunning = sessionSnapshot.musicRunning;
    snapshot_.preparedSecond = sessionSnapshot.preparedSecond;
    snapshot_.authoritativeSecond = sessionSnapshot.authoritativeSecond;
    snapshot_.musicChartPosition = sessionSnapshot.musicChartSeconds;
    if (!preserveSampleTimestamp) {
        snapshot_.backgroundSampledAtNs = sessionSnapshot.backgroundSampledAtNs;
    }
    snapshot_.retainedMode = sessionSnapshot.retainedMode;
    snapshot_.retainedMusicState = sessionSnapshot.retainedMusicState;
}

void AudioThread::publishLifecycle(WorkerLifecycle lifecycle, CommandError error, const QString& detail,
                                   const CommandIdentity* identity, int nativeErrorCode) {
    const AudioSnapshot publishedSnapshot =
        updateLifecycleSnapshot(lifecycle, error, detail, identity, nativeErrorCode);
    publishNonGuiLifecycle(lifecycle);
    deliverSnapshot(publishedSnapshot);
}

AudioSnapshot AudioThread::updateLifecycleSnapshot(WorkerLifecycle lifecycle, CommandError error,
                                                   const QString& detail, const CommandIdentity* identity,
                                                   int nativeErrorCode) {
    std::lock_guard lock(snapshotMutex_);
    snapshot_.sequence = nextSnapshotSequence(snapshot_.sequence);
    snapshot_.lifecycle = lifecycle;
    if (identity != nullptr) {
        snapshot_.identity = *identity;
    }
    snapshot_.lastError = error;
    snapshot_.lastSuccess = error == CommandError::None;
    snapshot_.outputAvailable = lifecycle == WorkerLifecycle::Ready;

    if (lifecycle == WorkerLifecycle::Degraded || lifecycle == WorkerLifecycle::ShuttingDown
        || lifecycle == WorkerLifecycle::Stopped) {
        snapshot_.musicAvailable = false;
        snapshot_.musicRunning = false;
    }

    snapshot_.detail = detail;
    snapshot_.nativeErrorCode = error == CommandError::None ? 0 : nativeErrorCode;
    snapshot_.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
    return snapshot_;
}

bool AudioThread::publishAssetLifecycleIfCurrent(WorkerLifecycle lifecycle, const CommandIdentity& identity) {
    AudioSnapshot publishedSnapshot;
    {
        std::lock_guard assetLock(assetGenerationMutex_);
        if (identity.assetGeneration != latestAssetGeneration_) {
            return false;
        }
        publishedSnapshot = updateLifecycleSnapshot(lifecycle, CommandError::None, {}, &identity, 0);
    }

    publishNonGuiLifecycle(lifecycle);
    deliverSnapshot(publishedSnapshot);
    return true;
}

void AudioThread::publishSessionLifecycle(WorkerLifecycle lifecycle, const SessionSnapshot& sessionSnapshot,
                                          const CommandIdentity* identity) {
    AudioSnapshot publishedSnapshot;
    {
        std::lock_guard lock(snapshotMutex_);
        snapshot_.sequence = nextSnapshotSequence(snapshot_.sequence);
        snapshot_.lifecycle = lifecycle;
        if (identity != nullptr) {
            snapshot_.identity = *identity;
        }
        snapshot_.lastError = CommandError::None;
        snapshot_.lastSuccess = true;
        applySessionSnapshotLocked(sessionSnapshot, false, false);
        snapshot_.detail.clear();
        snapshot_.nativeErrorCode = 0;
        snapshot_.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
        publishedSnapshot = snapshot_;
    }

    publishNonGuiLifecycle(lifecycle);
    deliverSnapshot(publishedSnapshot);
}

bool AudioThread::publishCompletion(const AudioCompletion& completion, const SessionSnapshot* sessionSnapshot,
                                    std::optional<WorkerLifecycle> lifecycle,
                                    bool requireCurrentAssetGeneration) {
    AudioSnapshot publishedSnapshot;
    {
        std::unique_lock assetLock(assetGenerationMutex_, std::defer_lock);
        if (requireCurrentAssetGeneration) {
            assetLock.lock();
            if (completion.identity.assetGeneration != latestAssetGeneration_) {
                return false;
            }
        }

        std::lock_guard lock(snapshotMutex_);
        const bool preserveDegradedCause = snapshot_.lifecycle == WorkerLifecycle::Degraded
            && completion.success && !lifecycle.has_value() && sessionSnapshot == nullptr;
        const CommandIdentity previousIdentity = snapshot_.identity;

        snapshot_.sequence = nextSnapshotSequence(snapshot_.sequence);
        snapshot_.identity = completion.identity;

        if (lifecycle) {
            snapshot_.lifecycle = *lifecycle;
            if (*lifecycle == WorkerLifecycle::Degraded || *lifecycle == WorkerLifecycle::ShuttingDown
                || *lifecycle == WorkerLifecycle::Stopped) {
                snapshot_.outputAvailable = false;
                snapshot_.musicAvailable = false;
                snapshot_.musicRunning = false;
            }
        }

        if (!preserveDegradedCause) {
            snapshot_.lastError = completion.error;
            snapshot_.lastSuccess = completion.success;
            snapshot_.detail = completion.detail;
            snapshot_.nativeErrorCode = completion.nativeErrorCode;
        }

        snapshot_.lastValue = completion.value;
        snapshot_.workerThreadId = completion.workerThreadId;

        if (sessionSnapshot != nullptr) {
            // Keep the anchor timestamp while BASS stays on the same mixer block so
            // high-frequency completions do not reset UI extrapolation to zero.
            const bool samePlaybackIdentity = previousIdentity.generation == completion.identity.generation
                && previousIdentity.assetGeneration == completion.identity.assetGeneration
                && previousIdentity.transactionId == completion.identity.transactionId;
            const bool sameMusicBlock = snapshot_.musicRunning && sessionSnapshot->musicRunning
                && samePlaybackIdentity && snapshot_.backgroundSampledAtNs > 0
                && std::isfinite(snapshot_.musicChartPosition)
                && std::isfinite(sessionSnapshot->musicChartSeconds)
                && std::abs(snapshot_.musicChartPosition - sessionSnapshot->musicChartSeconds)
                    <= kSameBlockPositionEpsilon;

            applySessionSnapshotLocked(*sessionSnapshot, sameMusicBlock, true);
        }

        publishedSnapshot = snapshot_;
    }

    if (lifecycle) {
        publishNonGuiLifecycle(*lifecycle);
    }
    deliverSnapshot(publishedSnapshot);
    deliverCompletion(completion);
    return true;
}

void AudioThread::finishCompletion(AudioCompletion completion, const SessionSnapshot* sessionSnapshot,
                                   std::optional<WorkerLifecycle> lifecycle,
                                   bool requireCurrentAssetGeneration) {
    if (publishCompletion(completion, sessionSnapshot, lifecycle, requireCurrentAssetGeneration)) {
        return;
    }

    completion.error = CommandError::Stale;
    completion.success = false;
    completion.detail = QStringLiteral("asset generation was superseded before final publication");
    completion.nativeErrorCode = 0;
    completion.audioEngineUnavailable = false;
    deliverCompletion(completion);
}

// --- Non-GUI barrier bookkeeping ---

void AudioThread::publishNonGuiLifecycle(WorkerLifecycle lifecycle) {
    {
        std::lock_guard lock(nonGuiBarrierMutex_);
        nonGuiLifecycle_ = lifecycle;
        if (lifecycle == WorkerLifecycle::ShuttingDown || lifecycle == WorkerLifecycle::Stopped) {
            nonGuiShuttingDown_ = true;
        }
    }
    nonGuiBarrierCv_.notify_all();
}

void AudioThread::markCompletionRetiredForNonGui(quint64 sequence) {
    {
        std::lock_guard lock(nonGuiBarrierMutex_);
        rememberRetiredCompletionForNonGuiLocked(sequence);
    }
    nonGuiBarrierCv_.notify_all();
}

void AudioThread::rememberRetiredCompletionForNonGuiLocked(quint64 sequence) {
    if (sequence == 0 || !retiredNonGuiCompletions_.insert(sequence).second) {
        return;
    }
    retiredNonGuiCompletionOrder_.push_back(sequence);
    while (retiredNonGuiCompletionOrder_.size() > kNonGuiCompletionRetentionCapacity) {
        retiredNonGuiCompletions_.erase(retiredNonGuiCompletionOrder_.front());
        retiredNonGuiCompletionOrder_.pop_front();
    }
}

void AudioThread::retainCompletionForNonGui(const AudioCompletion& completion) {
    std::lock_guard lock(nonGuiBarrierMutex_);
    const auto [_, inserted] = nonGuiCompletions_.insert_or_assign(completion.identity.sequence, completion);
    if (inserted) {
        nonGuiCompletionOrder_.push_back(completion.identity.sequence);
    }
    while (nonGuiCompletionOrder_.size() > kNonGuiCompletionRetentionCapacity) {
        const quint64 retiredSequence = nonGuiCompletionOrder_.front();
        nonGuiCompletionOrder_.pop_front();
        nonGuiCompletions_.erase(retiredSequence);
        rememberRetiredCompletionForNonGuiLocked(retiredSequence);
    }
    nonGuiBarrierCv_.notify_all();
}

// --- Callback delivery ---

template <typename Callback, typename Arg>
void AudioThread::invokeTrackedCallback(const Callback& callback, const Arg& arg) {
    {
        std::lock_guard lock(callbackMutex_);
        if (!callbackDeliveryEnabled_ || !callback) {
            return;
        }
        ++callbacksInFlight_;
    }

    try {
        callback(arg);
    } catch (...) {}

    {
        std::lock_guard lock(callbackMutex_);
        --callbacksInFlight_;
    }
    callbackCv_.notify_all();
}

void AudioThread::deliverCompletion(const AudioCompletion& completion) {
    appendAudioDebugLog(
        QStringLiteral("audio_command kind=%1 sequence=%2 generation=%3 asset=%4 txn=%5 "
                       "success=%6 error=%7 native_error=%8 output_unavailable=%9 queue_ms=%10 "
                       "execution_ms=%11 value=%12 detail=%13")
            .arg(static_cast<int>(completion.kind))
            .arg(completion.identity.sequence)
            .arg(completion.identity.generation)
            .arg(completion.identity.assetGeneration)
            .arg(completion.identity.transactionId)
            .arg(completion.success ? 1 : 0)
            .arg(static_cast<int>(completion.error))
            .arg(completion.nativeErrorCode)
            .arg(completion.audioEngineUnavailable ? 1 : 0)
            .arg(completion.queueDelayNs / kNsPerMsFloat, 0, 'f', 3)
            .arg(completion.executionDurationNs / kNsPerMsFloat, 0, 'f', 3)
            .arg(completion.value, 0, 'f', 6)
            .arg(completion.detail));

    retainCompletionForNonGui(completion);
    invokeTrackedCallback(completionCallback_, completion);
}

void AudioThread::deliverSnapshot(const AudioSnapshot& snapshot) {
    invokeTrackedCallback(snapshotCallback_, snapshot);
}

// --- Health & invalidation helpers ---

void AudioThread::sampleHealth(PlaybackSession& session, RuntimeState& state) {
    AudioHealthSample sample;
    SessionSnapshot sessionSnapshot;

    try {
        sample = session.sampleHealth();
        sessionSnapshot = captureSessionSnapshot(session);
    } catch (...) {
        session.invalidateOutputDevice();
        sessionSnapshot = captureSessionSnapshot(session);
        sample.sampledAtMs = steadyNowNs() / kNsPerMs;
    }

    AudioSnapshot publishedSnapshot;
    AudioHealthSample previousSample;
    {
        std::lock_guard lock(snapshotMutex_);
        previousSample = snapshot_.healthSample;
        sample.sequence = nextSnapshotSequence(snapshot_.healthSample.sequence);
        snapshot_.sequence = nextSnapshotSequence(snapshot_.sequence);
        snapshot_.healthSample = sample;

        if (snapshot_.outputAvailable && !sessionSnapshot.outputAvailable) {
            snapshot_.lastError = CommandError::EngineFailure;
            snapshot_.lastSuccess = false;
            snapshot_.nativeErrorCode = session.nativeErrorCode();
            snapshot_.detail = QStringLiteral("audio output invalidated during health recovery");
        }

        applySessionSnapshotLocked(sessionSnapshot, false, false);
        snapshot_.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
        publishedSnapshot = snapshot_;
    }

    deliverSnapshot(publishedSnapshot);
    logHealthDiagnostics(previousSample, sample, publishedSnapshot, state);
}

void AudioThread::logHealthDiagnostics(const AudioHealthSample& previousSample,
                                       const AudioHealthSample& currentSample,
                                       const AudioSnapshot& publishedSnapshot, RuntimeState& state) const {
    if (!runtimeAudioDebugEnabled()) {
        return;
    }

    const bool underrun = health::isUnderrun(currentSample.mixerActivity)
        || health::isUnderrun(currentSample.backgroundActivity);
    const health::AdvanceProbe advanceProbe = health::computeAdvanceProbe(
        previousSample.backgroundActivity, previousSample.bgmRawSecond, previousSample.sampledAtMs,
        previousSample.continuityEpoch, currentSample.backgroundActivity, currentSample.bgmRawSecond,
        currentSample.sampledAtMs, currentSample.continuityEpoch, currentSample.bgmPlaybackRate);

    const double authoritativeSecond = publishedSnapshot.authoritativeSecond;
    const health::StallEdge edge =
        health::updateStall(&state.healthStallTracker, underrun, authoritativeSecond);
    if (edge != health::StallEdge::None) {
        appendAudioDebugLog(health::stallEdgePayload(
            edge, publishedSnapshot.identity.transactionId, authoritativeSecond, currentSample.mixerActivity,
            currentSample.backgroundActivity, state.healthStallTracker));
    }

    if (!health::shouldLogHealth(authoritativeSecond, state.lastHealthLogSecond)) {
        return;
    }

    state.lastHealthLogSecond = authoritativeSecond;
    const mmcss::LastRegistrationStatus mmcss = mmcss::lastRegistrationStatus();
    appendAudioDebugLog(health::healthPayload(
        publishedSnapshot.identity.transactionId, authoritativeSecond, currentSample.mixerActivity,
        currentSample.backgroundActivity, state.healthStallTracker, currentSample.buffer,
        /*mmcssRegisteredOnAudioThreads=*/false, mmcss.everRegistered ? mmcss.lastTaskClass : QString(),
        advanceProbe));
}

bool AudioThread::hasDeferredDevicePauseInvalidations() const {
    std::lock_guard lock(deferredDevicePauseInvalidationsMutex_);
    return !deferredDevicePauseInvalidations_.empty();
}

std::optional<AudioCommand> AudioThread::takeDeferredDevicePauseInvalidation() {
    std::lock_guard lock(deferredDevicePauseInvalidationsMutex_);
    if (deferredDevicePauseInvalidations_.empty()) {
        return std::nullopt;
    }
    AudioCommand command = std::move(deferredDevicePauseInvalidations_.front());
    deferredDevicePauseInvalidations_.pop_front();
    return command;
}

void AudioThread::deliverDevicePauseBarrierStale(AudioCommand command) {
    const qint64 nowNs = steadyNowNs();

    AudioCompletion completion;
    completion.kind = command.kind;
    completion.identity = command.identity;
    completion.error = CommandError::Stale;
    completion.success = false;
    completion.detail = QStringLiteral("device pause barrier removed queued playback command");
    completion.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
    completion.queueDelayNs = std::max<qint64>(0, nowNs - command.enqueuedAtNs);
    completion.executionDurationNs = 0;
    deliverCompletion(completion);
}

void AudioThread::rejectQueuedCommands(CommandError error) {
    while (std::optional<AudioCommand> command = takeDeferredDevicePauseInvalidation()) {
        deliverDevicePauseBarrierStale(std::move(*command));
    }
    while (std::optional<AudioCommand> command = queue_.takeNext()) {
        AudioCompletion completion;
        completion.kind = command->kind;
        completion.identity = command->identity;
        completion.error = error;
        completion.success = false;
        completion.detail = QStringLiteral("preview audio worker is shutting down");
        completion.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
        completion.queueDelayNs = std::max<qint64>(0, steadyNowNs() - command->enqueuedAtNs);
        deliverCompletion(completion);
    }
    nonGuiBarrierCv_.notify_all();
}

bool AudioThread::isCurrentAssetGeneration(quint64 generation) const {
    std::lock_guard lock(assetGenerationMutex_);
    return generation == latestAssetGeneration_;
}

} // namespace miacode::audio
