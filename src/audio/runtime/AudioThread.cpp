#include "audio/runtime/AudioThread.h"

#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/Mmcss.h"
#include "common/ThreadScheduling.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

namespace miacode::audio {

namespace {

using SteadyClock = std::chrono::steady_clock;
thread_local AudioThread* currentAudioThread = nullptr;
constexpr std::size_t kNonGuiCompletionRetentionCapacity = 128;

qint64 steadyNowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        SteadyClock::now().time_since_epoch()).count();
}

quint64 currentThreadId()
{
    quint64 value = static_cast<quint64>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    if (value == 0) {
        value = 1;
    }
    return value;
}

QString exceptionDetail(const std::exception& error)
{
    return QString::fromUtf8(error.what());
}

bool runtimeAudioDebugEnabled()
{
    return miacode::debug_options::audioDebugOutputEnabled();
}

void appendAudioDebugLog(const QString& message)
{
    if (!runtimeAudioDebugEnabled()) {
        return;
    }
    miacode::debug_log::appendLine(miacode::debug_log::Channel::Audio, QString(), message);
}

}  // namespace

struct AudioThread::SessionSnapshot {
    QString engineId;
    QString activeOutputDeviceId;
    bool ready = false;
    bool musicAvailable = false;
    bool musicRunning = false;
    double preparedSecond = 0.0;
    double authoritativeSecond = 0.0;
    double backgroundSecond = 0.0;
    qint64 backgroundSampledAtNs = 0;
    RetainedPlaybackMode retainedMode = RetainedPlaybackMode::None;
    RetainedBgmState retainedMusicState = RetainedBgmState::NoneLoaded;
};

struct AudioThread::RuntimeState {
    quint64 pauseBarrierGeneration = 0;
    health::StallTracker healthStallTracker;
    double lastHealthLogSecond = -1.0;
};

AudioThread::AudioThread(
    AudioOutputMode outputMode,
    std::shared_ptr<miacode::audio::BassOutputCutoff> cutoff,
    CompletionCallback completionCallback,
    std::thread::id facadeOwningThreadId,
    SnapshotCallback snapshotCallback)
    : outputMode_(outputMode)
    , cutoff_(std::move(cutoff))
    , completionCallback_(std::move(completionCallback))
    , snapshotCallback_(std::move(snapshotCallback))
    , facadeOwningThreadId_(facadeOwningThreadId)
{
    thread_.reset(QThread::create([this] { run(); }));
    thread_->start();
}

AudioThread::~AudioThread()
{
    shutdownAndJoin();
}

WorkerPostResult AudioThread::post(AudioCommand command)
{
    const quint64 sequence = nextCommandSequence_.fetch_add(1, std::memory_order_relaxed);
    command.identity.sequence = sequence;
    command.enqueuedAtNs = steadyNowNs();

    const CommandPolicy policy = commandPolicy(command.kind);
    if (policy.usesPlaybackGeneration) {
        quint64 observed = latestPlaybackGeneration_.load(std::memory_order_acquire);
        while (observed < command.identity.generation
            && !latestPlaybackGeneration_.compare_exchange_weak(observed, command.identity.generation,
                std::memory_order_acq_rel, std::memory_order_acquire)) {}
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

WorkerPostResult AudioThread::postDeviceChangePauseBarrier(AudioCommand command)
{
    const quint64 sequence = nextCommandSequence_.fetch_add(1, std::memory_order_relaxed);
    command.identity.sequence = sequence;
    command.enqueuedAtNs = steadyNowNs();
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

AudioSnapshot AudioThread::snapshot() const
{
    std::lock_guard lock(snapshotMutex_);
    return snapshot_;
}

NonGuiBarrierWaitStatus AudioThread::waitForReadyForNonGui(
    std::chrono::milliseconds timeout)
{
    if (std::this_thread::get_id() == facadeOwningThreadId_) {
        return NonGuiBarrierWaitStatus::FacadeOwningThread;
    }

    std::unique_lock lock(nonGuiBarrierMutex_);
    if (!nonGuiBarrierCv_.wait_for(lock, timeout, [this] {
            return nonGuiLifecycle_ == WorkerLifecycle::Ready || nonGuiShuttingDown_;
        })) {
        return NonGuiBarrierWaitStatus::Timeout;
    }
    return nonGuiShuttingDown_ ? NonGuiBarrierWaitStatus::ShuttingDown
                               : NonGuiBarrierWaitStatus::Ready;
}

NonGuiBarrierWaitStatus AudioThread::waitForCompletionForNonGui(
    quint64 sequence,
    std::chrono::milliseconds timeout)
{
    if (std::this_thread::get_id() == facadeOwningThreadId_) {
        return NonGuiBarrierWaitStatus::FacadeOwningThread;
    }

    std::unique_lock lock(nonGuiBarrierMutex_);
    if (!nonGuiBarrierCv_.wait_for(lock, timeout, [this, sequence] {
            return nonGuiCompletions_.contains(sequence)
                || retiredNonGuiCompletions_.contains(sequence)
                || nonGuiShuttingDown_;
        })) {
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

void AudioThread::shutdownAndJoin()
{
    if (currentAudioThread == this) {
        throw std::logic_error(
            "AudioThread::shutdownAndJoin must not be called from its worker thread");
    }

    std::unique_lock shutdownLock(shutdownMutex_);
    if (thread_ == nullptr) {
        return;
    }

    // Close producers before contending for wakeMutex_. A producer may post in a
    // tight loop while shutdown is trying to acquire that lock; waiting to close the
    // gate until after the lock lets it starve shutdown and accepts stale audio work.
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

void AudioThread::run()
{
    const miacode::InteractiveThreadSchedulingScope scheduling("preview_audio");
    currentAudioThread = this;
    workerThreadId_.store(currentThreadId(), std::memory_order_release);
    publishLifecycle(WorkerLifecycle::Constructing);

    RuntimeState state;
    std::unique_ptr<miacode::audio::PlaybackSession> session;
    try {
        session = std::make_unique<miacode::audio::PlaybackSession>(outputMode_, cutoff_);
        const SessionSnapshot sessionState = captureSessionSnapshot(*session);
        publishSessionLifecycle(WorkerLifecycle::Ready, sessionState);
    } catch (const std::exception& error) {
        session.reset();
        publishLifecycle(WorkerLifecycle::Degraded, CommandError::EngineUnavailable, exceptionDetail(error));
    } catch (...) {
        session.reset();
        publishLifecycle(
            WorkerLifecycle::Degraded,
            CommandError::EngineUnavailable,
            QStringLiteral("audio session construction failed"));
    }

    AudioHealthSampleSchedule healthSchedule(SteadyClock::now());
    for (;;) {
        std::optional<AudioCommand> command;
        std::optional<AudioCommand> invalidatedCommand;
        {
            std::unique_lock wakeLock(wakeMutex_);
            wakeCv_.wait_until(wakeLock, healthSchedule.deadline(), [this] {
                return !queue_.empty() || hasDeferredDevicePauseInvalidations();
            });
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
        const SteadyClock::time_point now = SteadyClock::now();
        if (!command) {
            if (session != nullptr && healthSchedule.isDue(now)) {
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
        const SteadyClock::time_point afterCommand = SteadyClock::now();
        if (session != nullptr && healthSchedule.isDue(afterCommand)) {
            sampleHealth(*session, state);
            healthSchedule.markSampled(SteadyClock::now());
        }
    }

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
            publishLifecycle(
                WorkerLifecycle::ShuttingDown,
                shutdownError,
                shutdownDetail,
                nullptr,
                shutdownNativeErrorCode);
        } catch (...) {
            shutdownError = CommandError::EngineFailure;
            shutdownDetail = QStringLiteral("unknown session shutdown failure");
            shutdownNativeErrorCode = session->nativeErrorCode();
            publishLifecycle(
                WorkerLifecycle::ShuttingDown,
                shutdownError,
                shutdownDetail,
                nullptr,
                shutdownNativeErrorCode);
        }
    }
    session.reset();
    rejectQueuedCommands(CommandError::ShuttingDown);
    publishLifecycle(
        WorkerLifecycle::Stopped,
        shutdownError,
        shutdownDetail,
        nullptr,
        shutdownNativeErrorCode);
    currentAudioThread = nullptr;
}

void AudioThread::execute(
    AudioCommand command,
    std::unique_ptr<miacode::audio::PlaybackSession>& session,
    RuntimeState& state)
{
    const qint64 startedAtNs = steadyNowNs();
    AudioCompletion completion;
    completion.kind = command.kind;
    completion.identity = command.identity;
    completion.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
    completion.queueDelayNs = std::max<qint64>(0, startedAtNs - command.enqueuedAtNs);

    const CommandPolicy policy = commandPolicy(command.kind);
    const auto isAssetStale = [&] {
        return policy.usesAssetGeneration
            && !isCurrentAssetGeneration(command.identity.assetGeneration);
    };
    if (policy.invalidatedByPlaybackBoundary
        && command.identity.generation < latestPlaybackGeneration_.load(std::memory_order_acquire)) {
        completion.error = CommandError::Stale;
        completion.success = false;
        completion.detail = QStringLiteral("playback request superseded before execution");
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        deliverCompletion(completion);
        return;
    }
    if (command.kind != CommandKind::ReloadAssets && isAssetStale()) {
        completion.error = CommandError::Stale;
        completion.success = false;
        completion.detail = QStringLiteral("asset generation was superseded before execution");
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        deliverCompletion(completion);
        return;
    }

    if (command.kind == CommandKind::DeviceChangePause) {
        state.pauseBarrierGeneration = std::max(
            state.pauseBarrierGeneration,
            command.identity.generation);
    } else if (policy.invalidatedByPlaybackBoundary
               && state.pauseBarrierGeneration != 0
               && command.identity.generation < state.pauseBarrierGeneration) {
        completion.error = CommandError::Stale;
        completion.success = false;
        completion.detail = QStringLiteral("device pause barrier superseded queued playback command");
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        deliverCompletion(completion);
        return;
    }

    if (command.kind == CommandKind::ReloadAssets) {
        executeReload(command, session, state, completion);
        if (completion.error == CommandError::Stale) {
            completion.executionDurationNs = steadyNowNs() - startedAtNs;
            deliverCompletion(completion);
        } else if (completion.success && session != nullptr) {
            try {
                const SessionSnapshot sessionState = captureSessionSnapshot(*session);
                completion.executionDurationNs = steadyNowNs() - startedAtNs;
                finishCompletion(completion, &sessionState, WorkerLifecycle::Ready, true);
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
        } else {
            completion.executionDurationNs = steadyNowNs() - startedAtNs;
            finishCompletion(completion, nullptr, WorkerLifecycle::Degraded, true);
        }
        return;
    }

    if (session == nullptr) {
        completion.error = CommandError::EngineUnavailable;
        completion.success = false;
        completion.detail = QStringLiteral("preview audio session is unavailable");
        completion.audioEngineUnavailable = true;
        completion.nativeErrorCode = session != nullptr ? session->nativeErrorCode() : 0;
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, nullptr, std::nullopt, policy.usesAssetGeneration);
        return;
    }

    session->clearNativeErrorCode();

    const auto recordFirstSessionFailure = [&](const QString& detail, int nativeErrorCode) {
        if (completion.error != CommandError::None) {
            return;
        }
        completion.error = CommandError::EngineFailure;
        completion.success = false;
        completion.detail = detail;
        completion.nativeErrorCode = nativeErrorCode;
    };
    const auto attemptDevicePauseStep = [&](auto&& operation) {
        try {
            operation();
        } catch (const std::exception& error) {
            const int nativeErrorCode = session->nativeErrorCode();
            recordFirstSessionFailure(exceptionDetail(error), nativeErrorCode);
        } catch (...) {
            const int nativeErrorCode = session->nativeErrorCode();
            recordFirstSessionFailure(
                QStringLiteral("unknown session command failure"),
                nativeErrorCode);
        }
    };

    try {
        if (policy.requiresTransaction && command.kind != CommandKind::DeviceChangePause) {
            session->setPlaybackTransactionId(command.identity.transactionId);
        }
        switch (command.kind) {
        case CommandKind::Shutdown:
            completion.error = CommandError::ShuttingDown;
            completion.success = false;
            break;
        case CommandKind::DeviceChangePause: {
            const auto& request = command.request<PauseRequest>();
            if (!request.invalidateOutputOnly) {
                attemptDevicePauseStep([&] {
                    session->setPlaybackTransactionId(command.identity.transactionId);
                    completion.pauseResult = session->pausePlayback(request.chartSeconds);
                    completion.pauseResult.pauseSecond = request.chartSeconds;
                    completion.value = request.chartSeconds;
                });
            }
            attemptDevicePauseStep([&] {
                session->invalidateOutputDevice(request.invalidateOutputOnly
                    ? std::nullopt : std::optional<double>(request.chartSeconds));
            });
            break;
        }
        case CommandKind::ManualPause: {
            const auto& request = command.request<PauseRequest>();
            if (!session->outputAvailable()) session->resetPlayback(request.chartSeconds);
            completion.pauseResult = session->pausePlayback(request.chartSeconds);
            completion.value = completion.pauseResult.pauseSecond;
            break;
        }
        case CommandKind::StopAll: session->stopAll(); break;
        case CommandKind::SetOutputDevice:
            session->setOutputDeviceId(command.request<OutputDeviceRequest>().deviceId);
            break;
        case CommandKind::ReloadAssets:
            throw std::logic_error("asset command entered transport dispatch");
        case CommandKind::SetBackgroundOffset:
            session->setBackgroundOffset(command.request<BackgroundOffsetRequest>().offsetSeconds);
            break;
        case CommandKind::SetBackgroundRate:
            session->setPlaybackRate(command.request<PlaybackRateRequest>().playbackRate);
            break;
        case CommandKind::ApplyRateAtSecond: {
            const auto& request = command.request<PlaybackRateRequest>();
            session->changePlaybackRate(request.playbackRate, request.chartSeconds);
            break;
        }
        case CommandKind::ApplyLevels:
            session->applyLevels(command.request<MixLevelsRequest>().settings);
            break;
        case CommandKind::ConfigureTimeline: {
            const auto& request = command.request<TimelineRequest>();
            session->configureTimeline(request.notes, request.playbackRate, request.timing);
            break;
        }
        case CommandKind::ClearTimeline: session->clearTimeline(); break;
        case CommandKind::Prepare: {
            const auto& request = command.request<PrepareRequest>();
            completion.value = session->preparePlayback(request.chartSeconds,
                request.resumeFromPause, request.playbackRate);
            break;
        }
        case CommandKind::Commit:
            session->commitPlayback();
            completion.commitMonotonicNs = session->lastCommitMonotonicNs();
            if (completion.commitMonotonicNs < startedAtNs) completion.commitMonotonicNs = 0;
            break;
        case CommandKind::Cancel: session->cancelPreparedPlayback(); break;
        case CommandKind::ResumeRetained:
            completion.value = session->resumePlayback(command.request<PositionRequest>().chartSeconds);
            break;
        case CommandKind::SeekRetained: {
            const auto& request = command.request<SeekRequest>();
            completion.value = session->seekPlayback(request.chartSeconds, request.continuePlaying);
            break;
        }
        case CommandKind::ResetRetained:
            session->resetPlayback(command.request<PositionRequest>().chartSeconds);
            break;
        case CommandKind::ClearRetained: session->clearPlayback(); break;
        case CommandKind::Audition: {
            const auto& request = command.request<AuditionRequest>();
            completion.value = session->audition(request.sound, request.gain) ? 1.0 : 0.0;
            if (completion.value == 0.0) {
                completion.success = false;
                completion.error = CommandError::EngineFailure;
                completion.detail = QStringLiteral("sound audition unavailable");
                completion.nativeErrorCode = session->nativeErrorCode();
            }
            break;
        }
        }

        if (policy.invalidatedByPlaybackBoundary
            && command.identity.generation < latestPlaybackGeneration_.load(std::memory_order_acquire)) {
            session->stopAll();
            completion.error = CommandError::Stale;
            completion.success = false;
            completion.detail = QStringLiteral("playback request superseded during execution");
            completion.executionDurationNs = steadyNowNs() - startedAtNs;
            deliverCompletion(completion);
            return;
        }
        if (isAssetStale()) {
            completion.error = CommandError::Stale;
            completion.success = false;
            completion.detail = QStringLiteral("asset generation was superseded during execution");
            completion.executionDurationNs = steadyNowNs() - startedAtNs;
            deliverCompletion(completion);
            return;
        }
        completion.audioEngineUnavailable = !session->outputAvailable();
        const SessionSnapshot sessionState = captureSessionSnapshot(*session);
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, &sessionState, std::nullopt, policy.usesAssetGeneration);
    } catch (const std::exception& error) {
        const int nativeErrorCode = session->nativeErrorCode();
        recordFirstSessionFailure(exceptionDetail(error), nativeErrorCode);
        session->invalidateOutputDevice();
        completion.audioEngineUnavailable = true;
        const SessionSnapshot failedState = captureSessionSnapshot(*session);
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, &failedState, WorkerLifecycle::Ready, policy.usesAssetGeneration);
    } catch (...) {
        const int nativeErrorCode = session->nativeErrorCode();
        recordFirstSessionFailure(
            QStringLiteral("unknown session command failure"),
            nativeErrorCode);
        session->invalidateOutputDevice();
        completion.audioEngineUnavailable = true;
        const SessionSnapshot failedState = captureSessionSnapshot(*session);
        completion.executionDurationNs = steadyNowNs() - startedAtNs;
        finishCompletion(completion, &failedState, WorkerLifecycle::Ready, policy.usesAssetGeneration);
    }
}

void AudioThread::executeReload(
    const AudioCommand& command,
    std::unique_ptr<miacode::audio::PlaybackSession>& session,
    RuntimeState& state,
    AudioCompletion& completion)
{
    const auto& request = command.request<ReloadAssetsRequest>();
    if (!publishAssetLifecycleIfCurrent(WorkerLifecycle::Loading, command.identity)) {
        completion.success = false;
        completion.error = CommandError::Stale;
        completion.detail = QStringLiteral("asset generation was superseded before loading publication");
        return;
    }
    try {
        if (!session) session = std::make_unique<miacode::audio::PlaybackSession>(outputMode_, cutoff_);
        session->clearNativeErrorCode();
        if (request.replaceChart) session->setChartPath(request.chartPath);
        session->reloadAssets(request.settings);
        if (!session->outputAvailable()) {
            completion.audioEngineUnavailable = true;
            completion.detail = QStringLiteral("audio output unavailable; silent playback remains ready");
            completion.nativeErrorCode = session->nativeErrorCode();
        }
        if (!isCurrentAssetGeneration(command.identity.assetGeneration)) {
            completion.success = false;
            completion.error = CommandError::Stale;
            completion.detail = QStringLiteral("asset generation was superseded during reload");
            return;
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

AudioThread::SessionSnapshot AudioThread::captureSessionSnapshot(
    miacode::audio::PlaybackSession& session) const
{
    SessionSnapshot state;
    state.engineId = session.engineId();
    state.activeOutputDeviceId = session.activeOutputDeviceId();
    state.ready = session.outputAvailable();
    state.musicAvailable = session.hasMusic();
    state.musicRunning = session.isMusicRunning();
    state.preparedSecond = session.preparedPosition();
    state.authoritativeSecond = session.chartPosition();
    state.backgroundSecond = session.musicChartPosition();
    state.backgroundSampledAtNs = steadyNowNs();
    state.retainedMode = session.retainedMode();
    state.retainedMusicState = session.retainedMusicState();
    return state;
}

void AudioThread::sampleHealth(miacode::audio::PlaybackSession& session, RuntimeState& state)
{
    AudioHealthSample sample;
    SessionSnapshot sessionState;
    try {
        sample = session.sampleHealth();
        sessionState = captureSessionSnapshot(session);
    } catch (...) {
        session.invalidateOutputDevice();
        sessionState = captureSessionSnapshot(session);
        sample.sampledAtMs = steadyNowNs() / 1000000;
    }

    AudioSnapshot publishedSnapshot;
    // A1: captured before this call's sample overwrites it, so the advance-rate probe
    // below compares against the immediately preceding sample rather than an arbitrary
    // earlier one.
    AudioHealthSample previousSample;
    {
        std::lock_guard lock(snapshotMutex_);
        previousSample = snapshot_.healthSample;
        sample.sequence = nextSnapshotSequence(snapshot_.healthSample.sequence);
        snapshot_.sequence = nextSnapshotSequence(snapshot_.sequence);
        snapshot_.healthSample = sample;
        if (snapshot_.outputAvailable && !sessionState.ready) {
            snapshot_.lastError = CommandError::EngineFailure;
            snapshot_.lastSuccess = false;
            snapshot_.nativeErrorCode = session.nativeErrorCode();
            snapshot_.detail = QStringLiteral("audio output invalidated during health recovery");
        }
        snapshot_.outputAvailable = sessionState.ready;
        snapshot_.activeOutputDeviceId = sessionState.activeOutputDeviceId;
        snapshot_.musicAvailable = sessionState.musicAvailable;
        snapshot_.preparedSecond = sessionState.preparedSecond;
        snapshot_.retainedMode = sessionState.retainedMode;
        snapshot_.retainedMusicState = sessionState.retainedMusicState;
        snapshot_.authoritativeSecond = sessionState.authoritativeSecond;
        snapshot_.musicChartPosition = sessionState.backgroundSecond;
        snapshot_.backgroundSampledAtNs = sessionState.backgroundSampledAtNs;
        snapshot_.musicRunning = sessionState.musicRunning;
        snapshot_.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
        publishedSnapshot = snapshot_;
    }
    deliverSnapshot(publishedSnapshot);

    if (!runtimeAudioDebugEnabled()) {
        return;
    }

    const bool underrun = health::isUnderrun(sample.mixerActivity)
        || health::isUnderrun(sample.backgroundActivity);
    // A1: substitute underrun signal for BASS_MIXER_NONSTOP, which makes `underrun` above
    // architecturally unable to trip (see AudioHealth.h). Not comparable across a
    // pause/seek/live-rate-change boundary -- computeAdvanceProbe reports valid=false then
    // and this only logs the raw ratio, without asserting underrunEstimate.
    const health::AdvanceProbe advanceProbe = health::computeAdvanceProbe(
        previousSample.backgroundActivity,
        previousSample.bgmRawSecond,
        previousSample.sampledAtMs,
        previousSample.continuityEpoch,
        sample.backgroundActivity,
        sample.bgmRawSecond,
        sample.sampledAtMs,
        sample.continuityEpoch,
        sample.bgmPlaybackRate);
    const double authoritativeSecond = publishedSnapshot.authoritativeSecond;
    const health::StallEdge edge = health::updateStall(
        &state.healthStallTracker,
        underrun,
        authoritativeSecond);
    if (edge != health::StallEdge::None) {
        appendAudioDebugLog(health::stallEdgePayload(
            edge,
            publishedSnapshot.identity.transactionId,
            authoritativeSecond,
            sample.mixerActivity,
            sample.backgroundActivity,
            state.healthStallTracker));
    }
    if (!health::shouldLogHealth(authoritativeSecond, state.lastHealthLogSecond)) {
        return;
    }
    state.lastHealthLogSecond = authoritativeSecond;
    const miacode::mmcss::LastRegistrationStatus mmcss =
        miacode::mmcss::lastRegistrationStatus();
    appendAudioDebugLog(health::healthPayload(
        publishedSnapshot.identity.transactionId,
        authoritativeSecond,
        sample.mixerActivity,
        sample.backgroundActivity,
        state.healthStallTracker,
        sample.buffer,
        /*mmcssRegisteredOnAudioThreads=*/false,
        mmcss.everRegistered ? mmcss.lastTaskClass : QString(),
        advanceProbe));
}

void AudioThread::publishLifecycle(
    WorkerLifecycle lifecycle,
    CommandError error,
    const QString& detail,
    const CommandIdentity* identity,
    int nativeErrorCode)
{
    const AudioSnapshot publishedSnapshot = updateLifecycleSnapshot(
        lifecycle,
        error,
        detail,
        identity,
        nativeErrorCode);
    publishNonGuiLifecycle(lifecycle);
    deliverSnapshot(publishedSnapshot);
}

AudioSnapshot AudioThread::updateLifecycleSnapshot(
    WorkerLifecycle lifecycle,
    CommandError error,
    const QString& detail,
    const CommandIdentity* identity,
    int nativeErrorCode)
{
    AudioSnapshot publishedSnapshot;
    {
        std::lock_guard lock(snapshotMutex_);
        snapshot_.sequence = nextSnapshotSequence(snapshot_.sequence);
        snapshot_.lifecycle = lifecycle;
        if (identity != nullptr) {
            snapshot_.identity = *identity;
        }
        snapshot_.lastError = error;
        snapshot_.lastSuccess = error == CommandError::None;
        snapshot_.outputAvailable = lifecycle == WorkerLifecycle::Ready;
        if (lifecycle == WorkerLifecycle::Degraded
            || lifecycle == WorkerLifecycle::ShuttingDown
            || lifecycle == WorkerLifecycle::Stopped) {
            snapshot_.musicAvailable = false;
            snapshot_.musicRunning = false;
        }
        snapshot_.detail = detail;
        snapshot_.nativeErrorCode = error == CommandError::None ? 0 : nativeErrorCode;
        snapshot_.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
        publishedSnapshot = snapshot_;
    }
    return publishedSnapshot;
}

bool AudioThread::publishAssetLifecycleIfCurrent(
    WorkerLifecycle lifecycle,
    const CommandIdentity& identity)
{
    AudioSnapshot publishedSnapshot;
    {
        std::lock_guard assetLock(assetGenerationMutex_);
        if (identity.assetGeneration != latestAssetGeneration_) {
            return false;
        }
        publishedSnapshot = updateLifecycleSnapshot(
            lifecycle,
            CommandError::None,
            {},
            &identity,
            0);
    }
    publishNonGuiLifecycle(lifecycle);
    deliverSnapshot(publishedSnapshot);
    return true;
}

void AudioThread::publishSessionLifecycle(
    WorkerLifecycle lifecycle,
    const SessionSnapshot& sessionState,
    const CommandIdentity* identity)
{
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
        snapshot_.outputAvailable = sessionState.ready;
        snapshot_.musicAvailable = sessionState.musicAvailable;
        snapshot_.musicRunning = sessionState.musicRunning;
        snapshot_.preparedSecond = sessionState.preparedSecond;
        snapshot_.authoritativeSecond = sessionState.authoritativeSecond;
        snapshot_.musicChartPosition = sessionState.backgroundSecond;
        snapshot_.backgroundSampledAtNs = sessionState.backgroundSampledAtNs;
        snapshot_.retainedMode = sessionState.retainedMode;
        snapshot_.retainedMusicState = sessionState.retainedMusicState;
        snapshot_.engineId = sessionState.engineId;
        snapshot_.activeOutputDeviceId = sessionState.activeOutputDeviceId;
        snapshot_.detail.clear();
        snapshot_.nativeErrorCode = 0;
        snapshot_.workerThreadId = workerThreadId_.load(std::memory_order_acquire);
        publishedSnapshot = snapshot_;
    }
    publishNonGuiLifecycle(lifecycle);
    deliverSnapshot(publishedSnapshot);
}

bool AudioThread::publishCompletion(
    const AudioCompletion& completion,
    const SessionSnapshot* sessionState,
    std::optional<WorkerLifecycle> lifecycle,
    bool requireCurrentAssetGeneration)
{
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
            && completion.success
            && !lifecycle.has_value()
            && sessionState == nullptr;
        const CommandIdentity previousIdentity = snapshot_.identity;
        snapshot_.sequence = nextSnapshotSequence(snapshot_.sequence);
        snapshot_.identity = completion.identity;
        if (lifecycle) {
            snapshot_.lifecycle = *lifecycle;
            if (*lifecycle == WorkerLifecycle::Degraded
                || *lifecycle == WorkerLifecycle::ShuttingDown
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
        if (sessionState != nullptr) {
            // Preserve the anchor timestamp while BASS reports the same mixer block
            // so high-frequency tick completions do not reset extrapolation back to zero.
            const bool keepBackgroundSampleTimestamp =
                snapshot_.musicRunning
                && sessionState->musicRunning
                && previousIdentity.generation == completion.identity.generation
                && previousIdentity.assetGeneration == completion.identity.assetGeneration
                && previousIdentity.transactionId == completion.identity.transactionId
                && snapshot_.backgroundSampledAtNs > 0
                && std::isfinite(snapshot_.musicChartPosition)
                && std::isfinite(sessionState->backgroundSecond)
                && std::abs(snapshot_.musicChartPosition - sessionState->backgroundSecond) <= 1e-6;
            snapshot_.engineId = sessionState->engineId;
            snapshot_.activeOutputDeviceId = sessionState->activeOutputDeviceId;
            snapshot_.outputAvailable = snapshot_.lifecycle == WorkerLifecycle::Ready
                && sessionState->ready;
            snapshot_.musicAvailable = sessionState->musicAvailable;
            snapshot_.musicRunning = sessionState->musicRunning;
            snapshot_.preparedSecond = sessionState->preparedSecond;
            snapshot_.authoritativeSecond = sessionState->authoritativeSecond;
            snapshot_.musicChartPosition = sessionState->backgroundSecond;
            if (!keepBackgroundSampleTimestamp) {
                snapshot_.backgroundSampledAtNs = sessionState->backgroundSampledAtNs;
            }
            snapshot_.retainedMode = sessionState->retainedMode;
            snapshot_.retainedMusicState = sessionState->retainedMusicState;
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

void AudioThread::finishCompletion(
    AudioCompletion completion,
    const SessionSnapshot* sessionState,
    std::optional<WorkerLifecycle> lifecycle,
    bool requireCurrentAssetGeneration)
{
    if (publishCompletion(
            completion,
            sessionState,
            lifecycle,
            requireCurrentAssetGeneration)) {
        return;
    }
    completion.error = CommandError::Stale;
    completion.success = false;
    completion.detail = QStringLiteral("asset generation was superseded before final publication");
    completion.nativeErrorCode = 0;
    completion.audioEngineUnavailable = false;
    deliverCompletion(completion);
}

void AudioThread::publishNonGuiLifecycle(WorkerLifecycle lifecycle)
{
    {
        std::lock_guard lock(nonGuiBarrierMutex_);
        nonGuiLifecycle_ = lifecycle;
        if (lifecycle == WorkerLifecycle::ShuttingDown || lifecycle == WorkerLifecycle::Stopped) {
            nonGuiShuttingDown_ = true;
        }
    }
    nonGuiBarrierCv_.notify_all();
}

void AudioThread::markCompletionRetiredForNonGui(quint64 sequence)
{
    {
        std::lock_guard lock(nonGuiBarrierMutex_);
        rememberRetiredCompletionForNonGuiLocked(sequence);
    }
    nonGuiBarrierCv_.notify_all();
}

void AudioThread::rememberRetiredCompletionForNonGuiLocked(quint64 sequence)
{
    if (sequence == 0 || !retiredNonGuiCompletions_.insert(sequence).second) {
        return;
    }
    retiredNonGuiCompletionOrder_.push_back(sequence);
    while (retiredNonGuiCompletionOrder_.size() > kNonGuiCompletionRetentionCapacity) {
        retiredNonGuiCompletions_.erase(retiredNonGuiCompletionOrder_.front());
        retiredNonGuiCompletionOrder_.pop_front();
    }
}

void AudioThread::retainCompletionForNonGui(const AudioCompletion& completion)
{
    std::lock_guard lock(nonGuiBarrierMutex_);
    const auto [_, inserted] = nonGuiCompletions_.insert_or_assign(
        completion.identity.sequence,
        completion);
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

void AudioThread::deliverCompletion(const AudioCompletion& completion)
{
    appendAudioDebugLog(QStringLiteral("audio_command kind=%1 sequence=%2 generation=%3 asset=%4 txn=%5 "
        "success=%6 error=%7 native_error=%8 output_unavailable=%9 queue_ms=%10 execution_ms=%11 value=%12 detail=%13")
        .arg(static_cast<int>(completion.kind)).arg(completion.identity.sequence)
        .arg(completion.identity.generation).arg(completion.identity.assetGeneration)
        .arg(completion.identity.transactionId).arg(completion.success ? 1 : 0)
        .arg(static_cast<int>(completion.error)).arg(completion.nativeErrorCode)
        .arg(completion.audioEngineUnavailable ? 1 : 0)
        .arg(completion.queueDelayNs / 1000000.0, 0, 'f', 3)
        .arg(completion.executionDurationNs / 1000000.0, 0, 'f', 3)
        .arg(completion.value, 0, 'f', 6).arg(completion.detail));
    retainCompletionForNonGui(completion);
    {
        std::lock_guard lock(callbackMutex_);
        if (!callbackDeliveryEnabled_ || !completionCallback_) {
            return;
        }
        ++callbacksInFlight_;
    }
    try {
        completionCallback_(completion);
    } catch (...) {
    }
    {
        std::lock_guard lock(callbackMutex_);
        --callbacksInFlight_;
    }
    callbackCv_.notify_all();
}

void AudioThread::deliverSnapshot(const AudioSnapshot& snapshot)
{
    {
        std::lock_guard lock(callbackMutex_);
        if (!callbackDeliveryEnabled_ || !snapshotCallback_) {
            return;
        }
        ++callbacksInFlight_;
    }
    try {
        snapshotCallback_(snapshot);
    } catch (...) {
    }
    {
        std::lock_guard lock(callbackMutex_);
        --callbacksInFlight_;
    }
    callbackCv_.notify_all();
}

void AudioThread::rejectQueuedCommands(CommandError error)
{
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

bool AudioThread::hasDeferredDevicePauseInvalidations() const
{
    std::lock_guard lock(deferredDevicePauseInvalidationsMutex_);
    return !deferredDevicePauseInvalidations_.empty();
}

std::optional<AudioCommand> AudioThread::takeDeferredDevicePauseInvalidation()
{
    std::lock_guard lock(deferredDevicePauseInvalidationsMutex_);
    if (deferredDevicePauseInvalidations_.empty()) {
        return std::nullopt;
    }
    AudioCommand command = std::move(deferredDevicePauseInvalidations_.front());
    deferredDevicePauseInvalidations_.pop_front();
    return command;
}

void AudioThread::deliverDevicePauseBarrierStale(AudioCommand command)
{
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

bool AudioThread::isCurrentAssetGeneration(quint64 generation) const
{
    std::lock_guard lock(assetGenerationMutex_);
    return generation == latestAssetGeneration_;
}

}  // namespace miacode::audio
