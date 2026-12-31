#pragma once

#include <QtGlobal>

// Pure GUI-side acceptance policy for asynchronous audio pauses.
namespace miacode::audio::playback_flow {

// --- Pause handshake types ---

enum class PauseKind {
    Manual,
    DeviceChange,
};

struct PauseCompletion {
    PauseKind kind = PauseKind::Manual;
    quint64 generation = 0;
    quint64 transactionId = 0;
    quint64 sequence = 0;
    quint64 deviceSequence = 0;
    quint64 pauseToken = 0;
    double acceptedPauseSecond = 0.0;
    int retainedMode = 0;
    int retainedMusicState = 0;
    bool success = false;
    bool degraded = false;
};

struct PauseState {
    quint64 currentGeneration = 0;
    quint64 deviceSequence = 0;

    quint64 pendingManualPauseGeneration = 0;
    quint64 pendingManualPauseTransactionId = 0;
    quint64 pendingManualPauseSequence = 0;
    double manualPauseVisualSecond = 0.0;

    quint64 pendingDevicePauseGeneration = 0;
    quint64 pendingDevicePauseTransactionId = 0;
    quint64 pendingDevicePauseSequence = 0;
    quint64 pendingDevicePauseToken = 0;
    double devicePauseVisualSecond = 0.0;

    double visualSecond = 0.0;
    double authoritativeRetainedSecond = 0.0;
    int retainedMode = 0;
    int retainedMusicState = 0;
};

enum class PauseCompletionRejection {
    None,
    NoPendingRequest,
    GenerationMismatch,
    TransactionMismatch,
    SequenceMismatch,
    PauseTokenMismatch,
};

inline const char* pauseCompletionRejectionLabel(PauseCompletionRejection rejection) {
    switch (rejection) {
    case PauseCompletionRejection::None:
        return "none";
    case PauseCompletionRejection::NoPendingRequest:
        return "no_pending_request";
    case PauseCompletionRejection::GenerationMismatch:
        return "generation_mismatch";
    case PauseCompletionRejection::TransactionMismatch:
        return "transaction_mismatch";
    case PauseCompletionRejection::SequenceMismatch:
        return "sequence_mismatch";
    case PauseCompletionRejection::PauseTokenMismatch:
        return "pause_token_mismatch";
    }
    return "unknown";
}

struct PauseDecision {
    PauseState state;
    bool matchesPending = false;
    bool commitsRetainedState = false;
    PauseCompletionRejection rejectionReason = PauseCompletionRejection::None;
};

// --- Pause transitions ---

inline PauseDecision decidePauseCompletion(PauseState state, const PauseCompletion& completion) {
    PauseDecision decision;
    decision.state = state;

    if (completion.kind == PauseKind::Manual) {
        if (state.pendingManualPauseSequence == 0) {
            decision.rejectionReason = PauseCompletionRejection::NoPendingRequest;
            return decision;
        }
        if (completion.generation != state.currentGeneration
            || completion.generation != state.pendingManualPauseGeneration) {
            decision.rejectionReason = PauseCompletionRejection::GenerationMismatch;
            return decision;
        }
        if (completion.transactionId != state.pendingManualPauseTransactionId) {
            decision.rejectionReason = PauseCompletionRejection::TransactionMismatch;
            return decision;
        }
        if (completion.sequence != state.pendingManualPauseSequence) {
            decision.rejectionReason = PauseCompletionRejection::SequenceMismatch;
            return decision;
        }

        decision.matchesPending = true;
        decision.state.pendingManualPauseGeneration = 0;
        decision.state.pendingManualPauseTransactionId = 0;
        decision.state.pendingManualPauseSequence = 0;

        decision.commitsRetainedState = completion.success && !completion.degraded;
        if (decision.commitsRetainedState) {
            decision.state.authoritativeRetainedSecond = completion.acceptedPauseSecond;
            decision.state.retainedMode = completion.retainedMode;
            decision.state.retainedMusicState = completion.retainedMusicState;
        }
        return decision;
    }

    if (state.pendingDevicePauseToken == 0) {
        decision.rejectionReason = PauseCompletionRejection::NoPendingRequest;
        return decision;
    }
    if (completion.generation != state.pendingDevicePauseGeneration) {
        decision.rejectionReason = PauseCompletionRejection::GenerationMismatch;
        return decision;
    }
    if (completion.transactionId != state.pendingDevicePauseTransactionId) {
        decision.rejectionReason = PauseCompletionRejection::TransactionMismatch;
        return decision;
    }
    if (completion.sequence != state.pendingDevicePauseSequence) {
        decision.rejectionReason = PauseCompletionRejection::SequenceMismatch;
        return decision;
    }
    if (completion.pauseToken != state.pendingDevicePauseToken) {
        decision.rejectionReason = PauseCompletionRejection::PauseTokenMismatch;
        return decision;
    }

    decision.matchesPending = true;
    decision.state.pendingDevicePauseGeneration = 0;
    decision.state.pendingDevicePauseTransactionId = 0;
    decision.state.pendingDevicePauseSequence = 0;
    decision.state.pendingDevicePauseToken = 0;
    return decision;
}

} // namespace miacode::audio::playback_flow
