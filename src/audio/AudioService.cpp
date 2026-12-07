#include "audio/AudioService.h"

#include "audio/bass/BassOutputCutoff.h"
#include "audio/runtime/AudioThread.h"

#include <QMetaObject>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace miacode::audio;

namespace {

constexpr double kNsPerSecond = 1'000'000'000.0;
constexpr double kMaxAudibleSmoothingStepSeconds = 0.1;
constexpr double kAudibleOffsetConvergenceRate = 3.0;
constexpr double kMaxAudibleCorrectionRate = 0.015;

qint64 monotonicNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

// --- Lifecycle ---

AudioService::AudioService(QObject* parent) : AudioService(AudioOutputMode::Realtime, parent) {}

AudioService::AudioService(AudioOutputMode outputMode, QObject* parent)
    : QObject(parent),
      callbackState_(std::make_shared<CallbackState>()),
      cutoff_(std::make_shared<BassOutputCutoff>()) {
    const std::shared_ptr<CallbackState> callbackState = callbackState_;

    auto onCompletion = [this, callbackState](const AudioCompletion& completion) {
        if (!callbackState->deliveryEnabled.load(std::memory_order_acquire)) {
            return;
        }
        if (completion.kind == CommandKind::DeviceChangePause) {
            std::lock_guard lock(completedDeviceCutoffMutex_);
            completedDeviceCutoff_ = completion;
        }
        QMetaObject::invokeMethod(
            this,
            [this, callbackState, completion] {
                if (callbackState->deliveryEnabled.load(std::memory_order_acquire)) {
                    handleCompletion(completion);
                }
            },
            Qt::QueuedConnection);
    };

    auto onSnapshot = [this, callbackState](const AudioSnapshot& snapshot) {
        if (!callbackState->deliveryEnabled.load(std::memory_order_acquire)) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this, callbackState, snapshot] {
                if (callbackState->deliveryEnabled.load(std::memory_order_acquire)) {
                    handleSnapshot(snapshot);
                }
            },
            Qt::QueuedConnection);
    };

    worker_ = std::make_unique<AudioThread>(
        outputMode, cutoff_, std::move(onCompletion), std::this_thread::get_id(), std::move(onSnapshot));
}

AudioService::~AudioService() {
    shutdownWorker();
}

void AudioService::prepareForShutdown() {
    shutdownWorker();
}

// --- Assets & configuration ---

AudioService::AssetSubmission AudioService::reloadAssets(const AudioSettings& settings) {
    return submitAssetReload(ReloadAssetsRequest{{}, false, settings});
}

AudioService::AssetSubmission AudioService::loadChart(const QString& chartPath,
                                                      const AudioSettings& settings) {
    return submitAssetReload(ReloadAssetsRequest{chartPath, true, settings});
}

void AudioService::setOutputDeviceId(const QString& deviceId) {
    AudioCommand command = makeCommand(CommandKind::SetOutputDevice);
    command.payload = OutputDeviceRequest{deviceId};
    post(std::move(command));
}

void AudioService::setBackgroundOffset(double seconds) {
    AudioCommand command = makeCommand(CommandKind::SetBackgroundOffset);
    command.payload = BackgroundOffsetRequest{seconds};
    post(std::move(command));
}

void AudioService::setPlaybackRate(double rate) {
    AudioCommand command = makeCommand(CommandKind::SetBackgroundRate);
    command.payload = PlaybackRateRequest{rate, 0.0};
    post(std::move(command));
}

void AudioService::changePlaybackRate(double rate, double chartSecond) {
    AudioCommand command = makeCommand(CommandKind::ApplyRateAtSecond);
    command.payload = PlaybackRateRequest{rate, chartSecond};
    post(std::move(command));
}

void AudioService::applyLevels(const AudioSettings& settings) {
    AudioCommand command = makeCommand(CommandKind::ApplyLevels);
    command.payload = MixLevelsRequest{settings};
    post(std::move(command));
}

WorkerPostResult AudioService::configureTimeline(const QVector<TimelineNoteMarker>& noteMarkers,
                                                 double playbackRate,
                                                 const PreviewTimingSettings& timingSettings) {
    AudioCommand command = makeCommand(CommandKind::ConfigureTimeline);
    command.payload = TimelineRequest{noteMarkers, playbackRate, timingSettings};
    return post(std::move(command));
}

void AudioService::clearTimeline() {
    post(makeCommand(CommandKind::ClearTimeline));
}

void AudioService::setPlaybackTransactionId(quint64 transactionId) {
    transactionId_.store(transactionId, std::memory_order_release);
}

// --- Transport & audition ---

AudioService::PlaybackSubmission AudioService::preparePlayback(double startSecond, bool resumeFromPause,
                                                               double playbackRate) {
    const AudioSnapshot snapshot = lastSnapshot();
    const double fallbackSecond = snapshot.preparedSecond != 0.0 ? snapshot.preparedSecond : startSecond;
    return submitPlaybackCommand(
        CommandKind::Prepare, PrepareRequest{startSecond, resumeFromPause, playbackRate}, fallbackSecond);
}

WorkerPostResult AudioService::commitPlayback() {
    return post(makeCommand(CommandKind::Commit));
}

void AudioService::cancelPreparedPlayback() {
    post(makeCommand(CommandKind::Cancel));
}

AudioService::PauseSubmission AudioService::requestManualPause(quint64 transactionId, double wallSecond) {
    AudioCommand command = makeCommand(CommandKind::ManualPause);
    command.payload = PauseRequest{wallSecond, false};
    command.identity.generation = advancePlaybackGeneration();
    command.identity.transactionId = transactionId;

    PauseSubmission submission;
    submission.identity = command.identity;
    submission.visualFallbackSecond = wallSecond;
    submission.post = post(std::move(command));
    submission.identity.sequence = submission.post.sequence;
    return submission;
}

AudioService::DevicePauseRequest AudioService::requestDeviceChangePause(quint64 transactionId,
                                                                        quint64 deviceSequence,
                                                                        quint64 pauseToken,
                                                                        double pauseSecond) {
    quint64 observed = deviceSequence_.load(std::memory_order_acquire);
    while (observed < deviceSequence
           && !deviceSequence_.compare_exchange_weak(observed, deviceSequence, std::memory_order_acq_rel,
                                                     std::memory_order_acquire)) {}

    AudioCommand command = makeCommand(CommandKind::DeviceChangePause);
    command.payload = PauseRequest{pauseSecond, false};
    command.identity.generation = advancePlaybackGeneration();
    command.identity.transactionId = transactionId;
    command.identity.deviceSequence = deviceSequence_.load(std::memory_order_acquire);
    command.identity.pauseToken = pauseToken;

    DevicePauseRequest request;
    request.identity = command.identity;
    request.post = postDeviceChangePauseBarrier(std::move(command));
    request.identity.sequence = request.post.sequence;
    return request;
}

AudioService::PlaybackSubmission AudioService::resumePlayback(double requestedSecond) {
    return submitPlaybackCommand(CommandKind::ResumeRetained, PositionRequest{requestedSecond},
                                 requestedSecond);
}

AudioService::PlaybackSubmission AudioService::seekPlayback(double targetSecond, bool continuePlaying) {
    return submitPlaybackCommand(CommandKind::SeekRetained, SeekRequest{targetSecond, continuePlaying},
                                 targetSecond);
}

void AudioService::resetPlayback(double targetSecond) {
    AudioCommand command = makeCommand(CommandKind::ResetRetained);
    command.payload = PositionRequest{targetSecond};
    command.identity.generation = advancePlaybackGeneration();
    post(std::move(command));
}

void AudioService::clearPlayback() {
    post(makeCommand(CommandKind::ClearRetained));
}

bool AudioService::audition(const QString& kind, double gain) {
    const AudioSnapshot snapshot = lastSnapshot();
    if (snapshot.lifecycle != WorkerLifecycle::Ready
        || snapshot.identity.assetGeneration != assetGeneration_.load(std::memory_order_acquire)) {
        return false;
    }

    AudioCommand command = makeCommand(CommandKind::Audition);
    command.payload = AuditionRequest{kind, gain};
    return post(std::move(command)).accepted;
}

void AudioService::stopAll() {
    AudioCommand command = makeCommand(CommandKind::StopAll);
    command.identity.generation = advancePlaybackGeneration();
    post(std::move(command));
}

// --- Device-change cutoff coordination ---

void AudioService::armDeviceChangeCutoffClock(double startSecond, double playbackRate,
                                              quint64 transactionId) {
    std::lock_guard lock(deviceChangeCutoffClockMutex_);
    deviceChangeCutoffClock_.armed = true;
    deviceChangeCutoffClock_.anchoredAt = std::chrono::steady_clock::now();
    deviceChangeCutoffClock_.startSecond = startSecond;
    deviceChangeCutoffClock_.playbackRate = playbackRate;
    deviceChangeCutoffClock_.transactionId = transactionId;
}

void AudioService::disarmDeviceChangeCutoffClock() {
    std::lock_guard lock(deviceChangeCutoffClockMutex_);
    deviceChangeCutoffClock_.armed = false;
}

OutputDeviceCutoff AudioService::requestDeviceChangeCutoff() {
    OutputDeviceCutoff cutoff;
    const auto now = std::chrono::steady_clock::now();
    quint64 transactionId = 0;
    bool playbackWasArmed = false;

    {
        std::lock_guard lock(deviceChangeCutoffClockMutex_);
        playbackWasArmed = deviceChangeCutoffClock_.armed;
        if (playbackWasArmed) {
            deviceChangeCutoffClock_.armed = false;
            const double elapsedSeconds =
                std::chrono::duration<double>(now - deviceChangeCutoffClock_.anchoredAt).count();
            cutoff.cutoffSecond =
                deviceChangeCutoffClock_.startSecond + elapsedSeconds * deviceChangeCutoffClock_.playbackRate;
            transactionId = deviceChangeCutoffClock_.transactionId;
        }
    }

    cutoff.armedPlaybackWasCut = playbackWasArmed;
    cutoff.outputRouteInvalidationOnly = !playbackWasArmed;
    cutoff.eventMonotonicNs = static_cast<qint64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());

    // Gate normal playback submissions before queuing the barrier so the next Play
    // always cold-prepares on the rebuilt output route (even if cut while paused).
    deviceCutoffActive_.store(true, std::memory_order_release);
    const quint64 generation = advancePlaybackGeneration();
    cutoff_->setPlaybackBoundary(generation);

    if (playbackWasArmed) {
        const OutputCutoffResult emergencyPause = cutoff_->pause();
        cutoff.emergencyPauseStartedNs = emergencyPause.startedMonotonicNs;
        cutoff.emergencyPauseFinishedNs = emergencyPause.finishedMonotonicNs;
        cutoff.emergencyPauseDeviceIndex = emergencyPause.outputDeviceIndex;
        cutoff.emergencyPauseError = emergencyPause.nativeErrorCode;
        cutoff.emergencyPauseAttempted = emergencyPause.attempted;
        cutoff.emergencyPauseSucceeded = emergencyPause.paused;
    }

    AudioCommand command;
    command.kind = CommandKind::DeviceChangePause;
    command.identity.generation = generation;
    command.identity.assetGeneration = assetGeneration_.load(std::memory_order_acquire);
    command.identity.transactionId = transactionId;
    command.identity.deviceSequence = deviceSequence_.fetch_add(1, std::memory_order_acq_rel) + 1;
    command.identity.pauseToken = command.identity.deviceSequence;
    command.payload = PauseRequest{cutoff.cutoffSecond, cutoff.outputRouteInvalidationOnly};
    cutoff.identity = command.identity;

    if (!acceptingCommands_.load(std::memory_order_acquire)) {
        cutoff.post = {false, false, false, CommandError::ShuttingDown, 0};
        return cutoff;
    }

    std::lock_guard workerLock(workerLifecycleMutex_);
    if (!acceptingCommands_.load(std::memory_order_acquire) || worker_ == nullptr) {
        cutoff.post = {false, false, false, CommandError::ShuttingDown, 0};
        return cutoff;
    }

    cutoff.post = worker_->postDeviceChangePauseBarrier(std::move(command));
    cutoff.identity.sequence = cutoff.post.sequence;
    return cutoff;
}

bool AudioService::beginManualPlaybackAfterDeviceCutoff() {
    return deviceCutoffActive_.exchange(false, std::memory_order_acq_rel);
}

bool AudioService::isDeviceCutoffActive() const noexcept {
    return deviceCutoffActive_.load(std::memory_order_acquire);
}

std::optional<AudioService::Completion> AudioService::takeCompletedDeviceChangeCutoff(quint64 sequence) {
    std::lock_guard lock(completedDeviceCutoffMutex_);
    if (!completedDeviceCutoff_ || completedDeviceCutoff_->identity.sequence != sequence) {
        return std::nullopt;
    }
    return std::exchange(completedDeviceCutoff_, std::nullopt);
}

// --- State queries ---

bool AudioService::outputAvailable() const {
    const AudioSnapshot snapshot = lastSnapshot();
    return snapshot.outputAvailable
        && snapshot.identity.assetGeneration == assetGeneration_.load(std::memory_order_acquire);
}

QString AudioService::activeOutputDeviceId() const { return lastSnapshot().activeOutputDeviceId; }
AudioService::RetainedPlaybackMode AudioService::retainedMode() const { return lastSnapshot().retainedMode; }
AudioService::RetainedBgmState AudioService::retainedMusicState() const {
    return lastSnapshot().retainedMusicState;
}
quint64 AudioService::playbackGeneration() const noexcept {
    return playbackGeneration_.load(std::memory_order_acquire);
}
quint64 AudioService::assetGeneration() const noexcept {
    return assetGeneration_.load(std::memory_order_acquire);
}
double AudioService::chartPosition() const { return lastSnapshot().authoritativeSecond; }
bool AudioService::hasMusic() const { return lastSnapshot().musicAvailable; }
bool AudioService::isMusicRunning() const { return lastSnapshot().musicRunning; }
double AudioService::musicChartPosition() const { return lastSnapshot().musicChartPosition; }

double AudioService::audibleChartPosition(double fallbackSecond, double playbackRate) const {
    const AudioSnapshot snapshot = lastSnapshot();
    const quint64 expectedGeneration = playbackGeneration_.load(std::memory_order_acquire);
    const quint64 expectedAssetGeneration = assetGeneration_.load(std::memory_order_acquire);
    const quint64 expectedTransactionId = transactionId_.load(std::memory_order_acquire);

    const bool hasAudibleSample = snapshot.musicRunning && std::isfinite(snapshot.musicChartPosition)
        && snapshot.backgroundSampledAtNs > 0 && snapshot.identity.generation == expectedGeneration
        && snapshot.identity.assetGeneration == expectedAssetGeneration
        && snapshot.identity.transactionId == expectedTransactionId;

    const qint64 nowNs = monotonicNowNs();
    const double clampedRate = qMax(0.0, playbackRate);
    const double elapsedSeconds =
        static_cast<double>(qMax<qint64>(0, nowNs - snapshot.backgroundSampledAtNs)) / kNsPerSecond;
    const double rawAudibleSecond = snapshot.musicChartPosition + elapsedSeconds * clampedRate;

    if (!std::isfinite(fallbackSecond)) {
        return hasAudibleSample ? rawAudibleSecond : fallbackSecond;
    }

    const double rawOffsetSeconds = hasAudibleSample ? (rawAudibleSecond - fallbackSecond) : 0.0;

    std::lock_guard guard(audibleOffsetMutex_);
    const bool identityChanged = !audibleOffsetState_.initialized
        || audibleOffsetState_.generation != expectedGeneration
        || audibleOffsetState_.assetGeneration != expectedAssetGeneration
        || audibleOffsetState_.transactionId != expectedTransactionId;

    if (identityChanged) {
        audibleOffsetState_.initialized = true;
        audibleOffsetState_.generation = expectedGeneration;
        audibleOffsetState_.assetGeneration = expectedAssetGeneration;
        audibleOffsetState_.transactionId = expectedTransactionId;
        // Start each playback identity at the requested coordinate, then converge smoothly.
        audibleOffsetState_.offsetSeconds = 0.0;
    } else {
        // Rate-limit offset convergence by elapsed time so every display refresh rate tracks the same curve.
        const double stepSeconds = qBound(
            0.0, static_cast<double>(nowNs - audibleOffsetState_.updatedAtNs) / kNsPerSecond,
            kMaxAudibleSmoothingStepSeconds);
        const double response = -std::expm1(-kAudibleOffsetConvergenceRate * stepSeconds);
        const double maxCorrection = kMaxAudibleCorrectionRate * clampedRate * stepSeconds;
        const double offsetError = rawOffsetSeconds - audibleOffsetState_.offsetSeconds;

        audibleOffsetState_.offsetSeconds += std::clamp(offsetError * response, -maxCorrection, maxCorrection);
    }

    audibleOffsetState_.updatedAtNs = nowNs;
    return qMax(0.0, fallbackSecond + audibleOffsetState_.offsetSeconds);
}

// --- Non-GUI barriers ---

NonGuiBarrierWaitStatus AudioService::waitForReadyForNonGui(std::chrono::milliseconds timeout) {
    return worker_ != nullptr ? worker_->waitForReadyForNonGui(timeout)
                              : NonGuiBarrierWaitStatus::ShuttingDown;
}

NonGuiBarrierWaitStatus AudioService::waitForCompletionForNonGui(quint64 sequence,
                                                                 std::chrono::milliseconds timeout) {
    return worker_ != nullptr ? worker_->waitForCompletionForNonGui(sequence, timeout)
                              : NonGuiBarrierWaitStatus::ShuttingDown;
}

// --- Private submission & delivery helpers ---

AudioService::AssetSubmission AudioService::submitAssetReload(ReloadAssetsRequest request) {
    AudioCommand command = makeCommand(CommandKind::ReloadAssets);
    command.payload = std::move(request);
    command.identity.assetGeneration = assetGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;

    AssetSubmission submission;
    submission.identity = command.identity;
    submission.post = post(std::move(command));
    submission.identity.sequence = submission.post.sequence;
    return submission;
}

AudioService::PlaybackSubmission AudioService::submitPlaybackCommand(CommandKind kind,
                                                                     AudioCommand::Payload payload,
                                                                     double fallbackSecond) {
    AudioCommand command = makeCommand(kind);
    command.payload = std::move(payload);
    command.identity.generation = advancePlaybackGeneration();

    PlaybackSubmission submission;
    submission.identity = command.identity;
    submission.fallbackSecond = fallbackSecond;
    submission.post = post(std::move(command));
    submission.identity.sequence = submission.post.sequence;
    return submission;
}

WorkerPostResult AudioService::post(AudioCommand command) {
    const CommandKind kind = command.kind;
    const CommandIdentity identity = command.identity;

    if (deviceCutoffActive_.load(std::memory_order_acquire)
        && commandPolicy(kind).invalidatedByPlaybackBoundary) {
        return {false, false, false, CommandError::Stale, 0};
    }
    if (!acceptingCommands_.load(std::memory_order_acquire) || worker_ == nullptr) {
        return {false, false, false, CommandError::ShuttingDown, 0};
    }

    const WorkerPostResult result = worker_->post(std::move(command));
    if (!result.accepted) {
        emitRejectedCompletion(
            kind, identity, result,
            QStringLiteral("preview audio facade rejected command before worker execution"));
    }
    return result;
}

WorkerPostResult AudioService::postDeviceChangePauseBarrier(AudioCommand command) {
    const CommandKind kind = command.kind;
    const CommandIdentity identity = command.identity;

    if (!acceptingCommands_.load(std::memory_order_acquire) || worker_ == nullptr) {
        return {false, false, false, CommandError::ShuttingDown, 0};
    }

    const WorkerPostResult result = worker_->postDeviceChangePauseBarrier(std::move(command));
    if (!result.accepted) {
        emitRejectedCompletion(
            kind, identity, result,
            QStringLiteral("preview audio facade rejected device pause before worker execution"));
    }
    return result;
}

void AudioService::emitRejectedCompletion(CommandKind kind, const CommandIdentity& identity,
                                          const WorkerPostResult& result, const QString& detail) {
    AudioCompletion completion;
    completion.kind = kind;
    completion.identity = identity;
    completion.identity.sequence = result.sequence;
    completion.error = result.error;
    completion.success = false;
    completion.detail = detail;
    handleCompletion(completion);
}

AudioCommand AudioService::makeCommand(CommandKind kind) const {
    AudioCommand command;
    command.kind = kind;
    command.identity.generation = playbackGeneration_.load(std::memory_order_acquire);
    command.identity.assetGeneration = assetGeneration_.load(std::memory_order_acquire);
    command.identity.transactionId = transactionId_.load(std::memory_order_acquire);
    command.identity.deviceSequence = deviceSequence_.load(std::memory_order_acquire);
    return command;
}

quint64 AudioService::advancePlaybackGeneration() {
    return playbackGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void AudioService::handleCompletion(const Completion& completion) {
    if (worker_ != nullptr) {
        handleSnapshot(worker_->snapshot());
    }

    emit commandCompleted(completion);

    switch (completion.kind) {
    case CommandKind::Prepare:
        emit previewPrepared(completion);
        break;
    case CommandKind::Commit:
        emit previewPlaybackStarted(completion);
        break;
    case CommandKind::ManualPause:
    case CommandKind::DeviceChangePause:
        emit previewPlaybackPaused(completion);
        break;
    case CommandKind::ResumeRetained:
    case CommandKind::SeekRetained:
    case CommandKind::ResetRetained:
    case CommandKind::ClearRetained:
        emit retainedPlaybackCompleted(completion);
        break;
    case CommandKind::Audition:
        emit auditionCompleted(completion);
        break;
    default:
        break;
    }
}

void AudioService::handleSnapshot(const AudioSnapshot& snapshot) {
    bool availabilityChanged = false;
    {
        std::lock_guard lock(snapshotMutex_);
        if (!isNewerSnapshotSequence(snapshot.sequence, lastSnapshot_.sequence)) {
            return;
        }
        availabilityChanged = lastSnapshot_.outputAvailable != snapshot.outputAvailable;
        lastSnapshot_ = snapshot;
    }

    if (availabilityChanged) {
        emit outputAvailableChanged(snapshot.outputAvailable);
    }
}

AudioSnapshot AudioService::lastSnapshot() const {
    std::lock_guard lock(snapshotMutex_);
    return lastSnapshot_;
}

void AudioService::shutdownWorker() {
    acceptingCommands_.store(false, std::memory_order_release);
    if (callbackState_ != nullptr) {
        callbackState_->deliveryEnabled.store(false, std::memory_order_release);
    }

    std::lock_guard workerLock(workerLifecycleMutex_);
    if (worker_ != nullptr) {
        worker_->shutdownAndJoin();
        worker_.reset();
    }
}
