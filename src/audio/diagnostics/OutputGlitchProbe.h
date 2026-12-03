#pragma once

#include <QString>
#include <QtGlobal>

// Pure detectors for sample discontinuities, clipping and late DSP callbacks.
// OutputMonitor records their results without logging, locking or allocating in DSP.
namespace miacode::audio::output_glitch {

// A sample-to-sample delta this large is not ordinary program content at any
// reasonable mix level; it is either a hard splice or full-scale noise. Roughly
// a quarter of full scale in a single sample period (1/48000 s at the mix rate).
inline constexpr float kDefaultStepThreshold = 0.25f;

// "At or above the format ceiling", with a hair of margin for float rounding.
inline constexpr float kDefaultClipThreshold = 0.999f;

// A DSP callback firing more than this late relative to the block duration it
// just delivered is treated as a buffer-granularity underrun candidate.
inline constexpr qint64 kDefaultLateCallbackThresholdMs = 2;

enum class GlitchKind : quint8 {
    Step,
    Clip,
    LateCallback,
};

inline const char* glitchKindName(GlitchKind kind)
{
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

// Per-channel state carried across DSP callback invocations. A step can
// straddle a block boundary, so the previous block's last sample must be kept.
struct StepDetectorState
{
    float lastSample = 0.0f;
    bool hasLastSample = false;
};

// Detects |x[n] - x[n-1]| > threshold. Pure state transition: reads/writes only
// the state and the sample given -- no globals, no I/O, no allocation.
inline bool updateStepDetector(StepDetectorState* state, float sample, float threshold, float* outMagnitude)
{
    if (state == nullptr) {
        return false;
    }
    bool hit = false;
    if (state->hasLastSample) {
        const float delta = sample - state->lastSample;
        const float magnitude = delta < 0.0f ? -delta : delta;
        if (magnitude > threshold) {
            hit = true;
            if (outMagnitude != nullptr) {
                *outMagnitude = magnitude;
            }
        }
    }
    state->lastSample = sample;
    state->hasLastSample = true;
    return hit;
}

// Per-channel run-length state for the clipping probe. `startFrame` is the
// mixer-relative frame index (a cumulative counter the DSP glue owns) where the
// current run began, so a run that straddles a block boundary is still reported
// with its true start once it closes.
struct ClipRunState
{
    bool active = false;
    quint64 startFrame = 0;
    quint32 length = 0;
};

// Result of feeding one sample into the clip-run tracker: `runEnded` is true
// exactly on the sample after a run drops back under threshold (the falling
// edge), at which point startFrame/length describe the run that just closed.
struct ClipRunUpdate
{
    bool runEnded = false;
    quint64 startFrame = 0;
    quint32 length = 0;
};

inline ClipRunUpdate updateClipRun(ClipRunState* state, float sample, float threshold, quint64 currentFrame)
{
    ClipRunUpdate update;
    if (state == nullptr) {
        return update;
    }
    const float magnitude = sample < 0.0f ? -sample : sample;
    const bool clipping = magnitude >= threshold;
    if (clipping) {
        if (!state->active) {
            state->active = true;
            state->startFrame = currentFrame;
            state->length = 0;
        }
        ++state->length;
    } else if (state->active) {
        update.runEnded = true;
        update.startFrame = state->startFrame;
        update.length = state->length;
        state->active = false;
        state->length = 0;
    }
    return update;
}

// Forces a still-open run closed, e.g. at DSP teardown, so a clip run that is
// still ringing when playback stops is not silently lost. Same result shape as
// updateClipRun's runEnded case.
inline ClipRunUpdate flushClipRun(ClipRunState* state)
{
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

// Compare callback arrival with the duration of the preceding block.
// A negative previous timestamp marks an unavailable comparison.
struct LateCallbackProbe
{
    bool valid = false;
    qint64 lateMs = 0; // wall-clock arrival minus expected arrival, in ms.
};

inline LateCallbackProbe computeLateCallback(
    qint64 previousArrivalNs, quint32 previousBlockFrames, quint32 sampleRateHz, qint64 currentArrivalNs)
{
    LateCallbackProbe probe;
    if (previousArrivalNs < 0 || sampleRateHz == 0 || previousBlockFrames == 0) {
        return probe;
    }
    const qint64 expectedBlockNs =
        (static_cast<qint64>(previousBlockFrames) * 1000000000LL) / static_cast<qint64>(sampleRateHz);
    const qint64 expectedArrivalNs = previousArrivalNs + expectedBlockNs;
    probe.valid = true;
    probe.lateMs = (currentArrivalNs - expectedArrivalNs) / 1000000LL;
    return probe;
}

inline bool isLate(const LateCallbackProbe& probe, qint64 thresholdMs)
{
    return probe.valid && probe.lateMs > thresholdMs;
}

// Fixed-size DSP event. Step uses magnitude; Clip uses its sample run length.
// LateCallback uses magnitude for lateness in ms and length for delivered frames;
// its channel field is unused.
struct GlitchEvent
{
    GlitchKind kind = GlitchKind::Step;
    quint8 channel = 0;
    quint64 frame = 0;
    double magnitude = 0.0;
    quint32 length = 0;
};

// Formats one drained event for the audio debug log. Field naming mirrors
// bass_audio_health's key=value style. `sampleRateHz == 0` renders
// mixer_pos as -1.0000 (unreadable, matches AudioHealth.h's -1 sentinel
// convention) rather than dividing by zero.
inline QString glitchEventPayload(quint64 transactionId, quint32 sampleRateHz, const GlitchEvent& event)
{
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

inline QString glitchDroppedPayload(quint64 transactionId, quint64 droppedCount)
{
    return QStringLiteral("bass_output_glitch_dropped txn=%1 count=%2").arg(transactionId).arg(droppedCount);
}

} // namespace miacode::audio::output_glitch
