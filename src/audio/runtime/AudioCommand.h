#pragma once

#include "audio/AudioSettings.h"
#include "audio/AudioTypes.h"
#include "core/chart/model/TimelineData.h"
#include "core/video/PreviewTimingSettings.h"

#include <QString>
#include <QVector>
#include <QtGlobal>

#include <limits>
#include <variant>

namespace miacode::audio {

// --- Enums ---

enum class CommandKind {
    Shutdown,
    DeviceChangePause,
    ManualPause,
    StopAll,
    SetOutputDevice,
    ReloadAssets,
    SetBackgroundOffset,
    SetBackgroundRate,
    ApplyRateAtSecond,
    ApplyLevels,
    ConfigureTimeline,
    ClearTimeline,
    Start,
    Prepare,
    Commit,
    Cancel,
    ResumeRetained,
    SeekRetained,
    ResetRetained,
    ClearRetained,
    Audition,
};

enum class CommandError {
    None,
    QueueFull,
    ShuttingDown,
    EngineUnavailable,
    EngineFailure,
    Stale,
};

enum class WorkerLifecycle {
    Constructing,
    Ready,
    Loading,
    Degraded,
    ShuttingDown,
    Stopped,
};

enum class NonGuiBarrierWaitStatus {
    Ready,
    Completed,
    Timeout,
    ShuttingDown,
    CompletionRetired,
    FacadeOwningThread,
};

enum class CommandClass {
    High,
    Ordered,
    Audition,
};

// --- Identity & command payloads ---

struct CommandIdentity {
    quint64 sequence = 0;
    quint64 generation = 0;
    quint64 assetGeneration = 0;
    quint64 transactionId = 0;
    quint64 deviceSequence = 0;
    quint64 pauseToken = 0;
};

struct OutputDeviceRequest {
    QString deviceId;
};

struct ReloadAssetsRequest {
    QString chartPath;
    bool replaceChart = false;
    AudioSettings settings;
};

struct BackgroundOffsetRequest {
    double offsetSeconds = 0.0;
};

struct PlaybackRateRequest {
    double playbackRate = 1.0;
    double chartSeconds = 0.0;
};

struct MixLevelsRequest {
    AudioSettings settings;
};

struct TimelineRequest {
    QVector<TimelineNoteMarker> noteMarkers;
    double playbackRate = 1.0;
    PreviewTimingSettings timingSettings;
};

struct PrepareRequest {
    double chartSeconds = 0.0;
    bool resumeFromPause = false;
    double playbackRate = 1.0;
};

struct SeekRequest {
    double chartSeconds = 0.0;
    bool continuePlaying = false;
};

struct PauseRequest {
    double chartSeconds = 0.0;
    bool invalidateOutputOnly = false;
};

struct PositionRequest {
    double chartSeconds = 0.0;
};

struct AuditionRequest {
    QString sound;
    double gain = 1.0;
};

// --- Command, completion, and snapshot records ---

struct AudioCommand {
    using Payload = std::variant<std::monostate, OutputDeviceRequest, ReloadAssetsRequest,
                                 BackgroundOffsetRequest, PlaybackRateRequest, MixLevelsRequest,
                                 TimelineRequest, PrepareRequest, SeekRequest, PauseRequest, PositionRequest,
                                 AuditionRequest>;

    CommandKind kind = CommandKind::StopAll;
    CommandIdentity identity;
    Payload payload;
    qint64 enqueuedAtNs = 0;

    template <typename T>
    const T& request() const {
        return std::get<T>(payload);
    }
};

struct WorkerPostResult {
    bool accepted = false;
    bool replaced = false;
    bool coalesced = false;
    CommandError error = CommandError::None;
    quint64 sequence = 0;
};

struct AudioCompletion {
    CommandKind kind = CommandKind::StopAll;
    CommandIdentity identity;
    CommandError error = CommandError::None;
    bool success = true;
    double value = 0.0;
    PausePreviewResult pauseResult;
    QString detail;
    int nativeErrorCode = 0;

    // Session executed without physical output; GUI may proceed silently.
    bool audioEngineUnavailable = false;
    quint64 workerThreadId = 0;
    qint64 queueDelayNs = 0;
    qint64 executionDurationNs = 0;
    qint64 commitMonotonicNs = 0;
};

struct AudioSnapshot {
    quint64 sequence = 0;
    CommandIdentity identity;
    WorkerLifecycle lifecycle = WorkerLifecycle::Constructing;
    CommandError lastError = CommandError::None;

    bool outputAvailable = false;
    bool musicAvailable = false;
    bool musicRunning = false;
    double preparedSecond = 0.0;
    double authoritativeSecond = 0.0;
    double musicChartPosition = 0.0;
    PlaybackClockSample playbackClock;
    RetainedPlaybackMode retainedMode = RetainedPlaybackMode::None;
    RetainedBgmState retainedMusicState = RetainedBgmState::NoneLoaded;

    bool lastSuccess = true;
    double lastValue = 0.0;
    QString engineId;
    QString activeOutputDeviceId;
    QString detail;
    int nativeErrorCode = 0;
    quint64 workerThreadId = 0;
    AudioHealthSample healthSample;
};

// --- Policy table ---

struct CommandPolicy {
    bool usesPlaybackGeneration = false;
    bool playbackCompletionEligible = false;
    bool invalidatedByPlaybackBoundary = false;
    bool requiresTransaction = false;
    bool usesAssetGeneration = false;
    bool assetCompletionEligible = false;
    bool requiresDevicePauseToken = false;
};

constexpr CommandPolicy commandPolicy(CommandKind kind) noexcept {
    // Columns: playbackGen | playbackEligible | boundaryInvalidatable | requiresTxn
    //        | assetGen    | assetEligible    | requiresDevicePauseToken
    switch (kind) {
    case CommandKind::Shutdown:            return {false, false, false, false, false, false, false};
    case CommandKind::DeviceChangePause:   return {true,  false, false, true,  false, false, true};
    case CommandKind::ManualPause:         return {true,  true,  false, true,  false, false, false};
    case CommandKind::StopAll:             return {true,  true,  false, false, false, false, false};
    case CommandKind::SetOutputDevice:     return {false, false, false, false, false, false, false};
    case CommandKind::ReloadAssets:        return {false, false, false, false, true,  true,  false};
    case CommandKind::SetBackgroundOffset: return {true,  true,  false, false, true,  false, false};
    case CommandKind::SetBackgroundRate:   return {true,  true,  false, false, true,  false, false};
    case CommandKind::ApplyRateAtSecond:   return {true,  true,  true,  false, true,  false, false};
    case CommandKind::ApplyLevels:         return {true,  true,  false, false, true,  false, false};
    case CommandKind::ConfigureTimeline:   return {true,  true,  false, false, false, false, false};
    case CommandKind::ClearTimeline:       return {true,  true,  false, false, false, false, false};
    case CommandKind::Start:
    case CommandKind::Prepare:             return {true,  true,  true,  true,  true,  false, false};
    case CommandKind::Commit:              return {true,  true,  true,  true,  true,  false, false};
    case CommandKind::Cancel:              return {true,  true,  true,  true,  true,  false, false};
    case CommandKind::ResumeRetained:      return {true,  true,  true,  true,  true,  false, false};
    case CommandKind::SeekRetained:        return {true,  true,  true,  true,  true,  false, false};
    case CommandKind::ResetRetained:       return {true,  true,  true,  true,  true,  false, false};
    case CommandKind::ClearRetained:       return {true,  true,  true,  true,  true,  false, false};
    case CommandKind::Audition:            return {false, false, false, false, true,  true,  false};
    }
    return {};
}

constexpr CommandClass commandClass(CommandKind kind) noexcept {
    switch (kind) {
    case CommandKind::Shutdown:
    case CommandKind::DeviceChangePause:
    case CommandKind::ManualPause:
    case CommandKind::StopAll:
        return CommandClass::High;
    case CommandKind::Audition:
        return CommandClass::Audition;
    default:
        return CommandClass::Ordered;
    }
}

// --- Command factories & acceptance predicates ---

inline AudioCommand makeHigh(CommandKind kind, quint64 generation = 0, quint64 transactionId = 0) {
    AudioCommand command;
    command.kind = kind;
    command.identity.generation = generation;
    command.identity.transactionId = transactionId;
    return command;
}

inline AudioCommand makeOrdered(CommandKind kind, quint64 generation = 0, quint64 transactionId = 0) {
    AudioCommand command;
    command.kind = kind;
    command.identity.generation = generation;
    command.identity.transactionId = transactionId;
    return command;
}

inline AudioCommand makeAudition(quint64 assetGeneration, const QString& kind, double gain = 1.0) {
    AudioCommand command;
    command.kind = CommandKind::Audition;
    command.identity.assetGeneration = assetGeneration;
    command.payload = AuditionRequest{kind, gain};
    return command;
}

inline bool canCoalesce(const AudioCommand& existing, const AudioCommand& incoming) noexcept {
    if (existing.kind != incoming.kind || existing.kind != CommandKind::DeviceChangePause) {
        return false;
    }
    return existing.identity.generation == incoming.identity.generation
        && existing.identity.transactionId == incoming.identity.transactionId;
}

constexpr quint64 nextSnapshotSequence(quint64 current) noexcept {
    return current == std::numeric_limits<quint64>::max() ? current : current + 1;
}

constexpr bool isNewerSnapshotSequence(quint64 candidate, quint64 current) noexcept {
    return candidate > current;
}

inline bool acceptsPlaybackCompletion(quint64 currentGeneration, quint64 latestAssetGeneration,
                                      quint64 activeTransactionId,
                                      const AudioCompletion& completion) noexcept {
    const CommandPolicy policy = commandPolicy(completion.kind);
    if (!policy.playbackCompletionEligible || policy.requiresDevicePauseToken) {
        return false;
    }
    if (policy.usesPlaybackGeneration && completion.identity.generation != currentGeneration) {
        return false;
    }
    if (policy.usesAssetGeneration && completion.identity.assetGeneration != latestAssetGeneration) {
        return false;
    }
    if (policy.requiresTransaction) {
        return activeTransactionId != 0 && completion.identity.transactionId == activeTransactionId;
    }
    return completion.identity.transactionId == 0;
}

inline bool acceptsDevicePauseCompletion(quint64 currentGeneration, quint64 pendingTransactionId,
                                         quint64 pendingPauseToken,
                                         const AudioCompletion& completion) noexcept {
    return commandPolicy(completion.kind).requiresDevicePauseToken
        && completion.identity.generation == currentGeneration && pendingTransactionId != 0
        && completion.identity.transactionId == pendingTransactionId && pendingPauseToken != 0
        && completion.identity.pauseToken == pendingPauseToken;
}

inline bool acceptsAssetCompletion(quint64 latestAssetGeneration,
                                   const AudioCompletion& completion) noexcept {
    const CommandPolicy policy = commandPolicy(completion.kind);
    return policy.usesAssetGeneration && policy.assetCompletionEligible
        && completion.identity.assetGeneration == latestAssetGeneration;
}

} // namespace miacode::audio
