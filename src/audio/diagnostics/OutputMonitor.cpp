#include "audio/diagnostics/OutputMonitor.h"

#include "audio/MixFormat.h"
#include "audio/diagnostics/OutputGlitchRing.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"

#include <array>
#include <chrono>

#include "bass.h"

namespace miacode::audio {

struct OutputMonitor::State
{
    std::array<output_glitch::StepDetectorState, kMixChannels> steps;
    std::array<output_glitch::ClipRunState, kMixChannels> clips;
    output_glitch::GlitchRing events;
    quint64 frame = 0;
    qint64 previousArrivalNs = -1;
    quint32 previousFrames = 0;

    static void CALLBACK process(HDSP, DWORD, void* buffer, DWORD length, void* user)
    {
        if (!buffer || !user || length == 0) {
            return;
        }
        auto& state = *static_cast<State*>(user);
        const auto* samples = static_cast<const float*>(buffer);
        const DWORD frames = length / (kMixChannels * sizeof(float));
        const qint64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
                               .count();
        const auto late = output_glitch::computeLateCallback(
            state.previousArrivalNs, state.previousFrames, kMixSampleRate, now);
        if (output_glitch::isLate(late, output_glitch::kDefaultLateCallbackThresholdMs)) {
            state.events.tryPush({output_glitch::GlitchKind::LateCallback, 0, state.frame,
                static_cast<double>(late.lateMs), frames});
        }
        state.previousArrivalNs = now;
        state.previousFrames = frames;
        for (DWORD frame = 0; frame < frames; ++frame) {
            for (int channel = 0; channel < kMixChannels; ++channel) {
                const float value = samples[frame * kMixChannels + channel];
                float magnitude = 0.0f;
                if (output_glitch::updateStepDetector(
                        &state.steps[channel], value, output_glitch::kDefaultStepThreshold, &magnitude)) {
                    state.events.tryPush({output_glitch::GlitchKind::Step, static_cast<quint8>(channel),
                        state.frame + frame, magnitude, 0});
                }
                const auto run = output_glitch::updateClipRun(
                    &state.clips[channel], value, output_glitch::kDefaultClipThreshold, state.frame + frame);
                if (run.runEnded) {
                    state.events.tryPush({output_glitch::GlitchKind::Clip, static_cast<quint8>(channel),
                        run.startFrame, 0.0, run.length});
                }
            }
        }
        state.frame += frames;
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
    state_ = std::make_unique<State>();
    mixer_ = mixer;
    dsp_ = BASS_ChannelSetDSPEx(mixer_, &State::process, state_.get(), 0, BASS_DSP_READONLY);
    if (!dsp_) {
        state_.reset();
        mixer_ = 0;
    }
}

void OutputMonitor::detach()
{
    if (dsp_) {
        BASS_ChannelLock(mixer_, TRUE);
        BASS_ChannelRemoveDSP(mixer_, dsp_);
        BASS_ChannelLock(mixer_, FALSE);
    }
    dsp_ = 0;
    mixer_ = 0;
    state_.reset();
}

void OutputMonitor::drain(quint64 transactionId)
{
    if (!state_) {
        return;
    }
    output_glitch::GlitchEvent event;
    while (state_->events.tryPop(&event)) {
        debug_log::appendLine(debug_log::Channel::Audio, {},
            output_glitch::glitchEventPayload(transactionId, kMixSampleRate, event));
    }
    const quint64 dropped = state_->events.takeDroppedCount();
    if (dropped) {
        debug_log::appendLine(debug_log::Channel::Audio, QStringLiteral("audio_monitor"),
            QStringLiteral("dropped_diagnostic_events=%1").arg(dropped));
    }
}

} // namespace miacode::audio
