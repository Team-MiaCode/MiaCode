#pragma once

#include <QString>
#include <QtGlobal>

// Pure, allocation-free detectors for output discontinuities, clipping runs, and
// late DSP callbacks. Called inside the BASS DSP callback by OutputMonitor.
namespace miacode::audio::output_glitch {

inline constexpr float kDefaultStepThreshold = 0.25f;
inline constexpr float kDefaultClipThreshold = 0.999f;
inline constexpr qint64 kDefaultLateCallbackThresholdMs = 2;

enum class GlitchKind : quint8 {
    Step,
    Clip,
    LateCallback,
};

inline const char* glitchKindName(GlitchKind kind) {
    switch (kind) {
    case GlitchKind::Step:
        return "step";
    case GlitchKind::Clip:
        return "clip";
    case GlitchKind::LateCallback:
        return "late_callback";
    default:
        return "unknown";
    }
}

// --- Step discontinuity detector ---

struct StepDetectorState {
    float lastSample = 0.0f;
    bool hasLastSample = false;
};

inline bool updateStepDetector(StepDetectorState* state, float sample, float threshold, float* outMagnitude) {
    if (state == nullptr) {
        return false;
    }

    bool detected = false;
    if (state->hasLastSample) {
        const float delta = sample - state->lastSample;
        const float magnitude = delta < 0.0f ? -delta : delta;
        if (magnitude > threshold) {
            detected = true;
            if (outMagnitude != nullptr) {
                *outMagnitude = magnitude;
            }
        }
    }

    state->lastSample = sample;
    state->hasLastSample = true;
    return detected;
}

// --- Clipping run-length detector ---

struct ClipRunState {
    bool active = false;
    quint64 startFrame = 0;
    quint32 length = 0;
};

struct ClipRunUpdate {
    bool runEnded = false;
    quint64 startFrame = 0;
    quint32 length = 0;
};

inline ClipRunUpdate updateClipRun(ClipRunState* state, float sample, float threshold, quint64 currentFrame) {
    ClipRunUpdate update;
    if (state == nullptr) {
        return update;
    }

    const float magnitude = sample < 0.0f ? -sample : sample;
    if (magnitude >= threshold) {
        if (!state->active) {
            state->active = true;
            state->startFrame = currentFrame;
            state->length = 0;
        }
        ++state->length;
        return update;
    }

    if (state->active) {
        update.runEnded = true;
        update.startFrame = state->startFrame;
        update.length = state->length;
        state->active = false;
        state->length = 0;
    }
    return update;
}

inline ClipRunUpdate flushClipRun(ClipRunState* state) {
    ClipRunUpdate update;
    if (state == nullptr || !state->active) {
        return update;
    }

    update.runEnded = true;
    update.startFrame = state->startFrame;
    update.length = state->length;
    state->active = false;
    state->length = 0;
    return update;
}

// --- Late DSP callback detector ---

struct LateCallbackProbe {
    bool valid = false;
    qint64 lateMs = 0;
};

inline LateCallbackProbe computeLateCallback(qint64 previousArrivalNs, quint32 previousBlockFrames,
                                             quint32 sampleRateHz, qint64 currentArrivalNs) {
    LateCallbackProbe probe;
    if (previousArrivalNs < 0 || sampleRateHz == 0 || previousBlockFrames == 0) {
        return probe;
    }

    const qint64 expectedBlockNs =
        (static_cast<qint64>(previousBlockFrames) * 1'000'000'000LL) / static_cast<qint64>(sampleRateHz);
    const qint64 expectedArrivalNs = previousArrivalNs + expectedBlockNs;

    probe.valid = true;
    probe.lateMs = (currentArrivalNs - expectedArrivalNs) / 1'000'000LL;
    return probe;
}

inline bool isLate(const LateCallbackProbe& probe, qint64 thresholdMs) {
    return probe.valid && probe.lateMs > thresholdMs;
}

// --- Event record & log formatting ---

// Fixed-size event queued from DSP to AudioThread:
// - Step: channel, frame, magnitude
// - Clip: channel, start frame, length (samples)
// - LateCallback: frame, magnitude (late ms), length (block frames)
struct GlitchEvent {
    GlitchKind kind = GlitchKind::Step;
    quint8 channel = 0;
    quint64 frame = 0;
    double magnitude = 0.0;
    quint32 length = 0;
};

inline QString glitchEventPayload(quint64 transactionId, quint32 sampleRateHz, const GlitchEvent& event) {
    const double positionSeconds =
        sampleRateHz > 0 ? static_cast<double>(event.frame) / static_cast<double>(sampleRateHz) : -1.0;

    switch (event.kind) {
    case GlitchKind::Step:
        return QStringLiteral("bass_output_glitch kind=step txn=%1 mixer_pos=%2 channel=%3 magnitude=%4")
            .arg(transactionId)
            .arg(positionSeconds, 0, 'f', 4)
            .arg(event.channel)
            .arg(event.magnitude, 0, 'f', 4);
    case GlitchKind::Clip:
        return QStringLiteral("bass_output_glitch kind=clip txn=%1 mixer_pos=%2 channel=%3 samples=%4")
            .arg(transactionId)
            .arg(positionSeconds, 0, 'f', 4)
            .arg(event.channel)
            .arg(event.length);
    case GlitchKind::LateCallback:
    default:
        return QStringLiteral(
                   "bass_output_glitch kind=late_callback txn=%1 mixer_pos=%2 late_ms=%3 block_frames=%4")
            .arg(transactionId)
            .arg(positionSeconds, 0, 'f', 4)
            .arg(static_cast<qint64>(event.magnitude))
            .arg(event.length);
    }
}

inline QString glitchDroppedPayload(quint64 transactionId, quint64 droppedCount) {
    return QStringLiteral("bass_output_glitch_dropped txn=%1 count=%2").arg(transactionId).arg(droppedCount);
}

} // namespace miacode::audio::output_glitch
