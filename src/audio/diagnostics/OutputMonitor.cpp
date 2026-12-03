#include "audio/diagnostics/OutputMonitor.h"

#include "audio/MixFormat.h"
#include "audio/diagnostics/OutputGlitchRing.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"

#include <array>
#include <chrono>

#include "bass.h"

namespace miacode::audio {

struct OutputMonitor::DspState
{
    std::array<output_glitch::StepDetectorState, kMixChannels> stepDetectors;
    std::array<output_glitch::ClipRunState, kMixChannels> clipTrackers;
    output_glitch::GlitchRing events;
    quint64 frame = 0;
    qint64 previousArrivalNs = -1;
    quint32 previousFrames = 0;

    static void CALLBACK processBlock(HDSP, DWORD, void* sampleBuffer, DWORD length, void* user)
    {
        if (!sampleBuffer || !user || length == 0) {
            return;
        }
        auto& state = *static_cast<DspState*>(user);
        const auto* samples = static_cast<const float*>(sampleBuffer);
        const DWORD frameCount = length / (kMixChannels * sizeof(float));
        const qint64 arrivalMonotonicNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
                                              .count();
        const auto callbackTiming = output_glitch::computeLateCallback(
            state.previousArrivalNs, state.previousFrames, kMixSampleRate, arrivalMonotonicNs);
        if (output_glitch::isLate(callbackTiming, output_glitch::kDefaultLateCallbackThresholdMs)) {
            state.events.tryPush({output_glitch::GlitchKind::LateCallback, 0, state.frame,
                static_cast<double>(callbackTiming.lateMs), frameCount});
        }
        state.previousArrivalNs = arrivalMonotonicNs;
        state.previousFrames = frameCount;
        for (DWORD frame = 0; frame < frameCount; ++frame) {
            for (int channel = 0; channel < kMixChannels; ++channel) {
                const float sample = samples[frame * kMixChannels + channel];
                float magnitude = 0.0f;
                if (output_glitch::updateStepDetector(&state.stepDetectors[channel], sample,
                        output_glitch::kDefaultStepThreshold, &magnitude)) {
                    state.events.tryPush({output_glitch::GlitchKind::Step, static_cast<quint8>(channel),
                        state.frame + frame, magnitude, 0});
                }
                const auto clipUpdate = output_glitch::updateClipRun(&state.clipTrackers[channel], sample,
                    output_glitch::kDefaultClipThreshold, state.frame + frame);
                if (clipUpdate.runEnded) {
                    state.events.tryPush({output_glitch::GlitchKind::Clip, static_cast<quint8>(channel),
                        clipUpdate.startFrame, 0.0, clipUpdate.length});
                }
            }
        }
        state.frame += frameCount;
    }
};

OutputMonitor::OutputMonitor() = default;

OutputMonitor::~OutputMonitor()
{
    detach();
}

void OutputMonitor::attach(quint32 mixer)
{
    detach();
    if (!debug_options::audioDebugOutputEnabled() || !mixer) {
        return;
    }
    dspState_ = std::make_unique<DspState>();
    mixerHandle_ = mixer;
    dspHandle_ =
        BASS_ChannelSetDSPEx(mixerHandle_, &DspState::processBlock, dspState_.get(), 0, BASS_DSP_READONLY);
    if (!dspHandle_) {
        dspState_.reset();
        mixerHandle_ = 0;
    }
}

void OutputMonitor::detach()
{
    if (dspHandle_) {
        BASS_ChannelLock(mixerHandle_, TRUE);
        BASS_ChannelRemoveDSP(mixerHandle_, dspHandle_);
        BASS_ChannelLock(mixerHandle_, FALSE);
    }
    dspHandle_ = 0;
    mixerHandle_ = 0;
    dspState_.reset();
}

void OutputMonitor::drain(quint64 transactionId)
{
    if (!dspState_) {
        return;
    }
    output_glitch::GlitchEvent event;
    while (dspState_->events.tryPop(&event)) {
        debug_log::appendLine(debug_log::Channel::Audio, {},
            output_glitch::glitchEventPayload(transactionId, kMixSampleRate, event));
    }
    const quint64 droppedEventCount = dspState_->events.takeDroppedCount();
    if (droppedEventCount) {
        debug_log::appendLine(debug_log::Channel::Audio, QStringLiteral("audio_monitor"),
            QStringLiteral("dropped_diagnostic_events=%1").arg(droppedEventCount));
    }
}

} // namespace miacode::audio
