#include "audio/diagnostics/OutputMonitor.h"

#include "audio/MixFormat.h"
#include "audio/diagnostics/OutputGlitchRing.h"
#include "common/DebugLog.h"
#include "common/DebugOptions.h"

#include <array>
#include <chrono>

#include "bass.h"

namespace miacode::audio {
namespace {

qint64 monotonicNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

struct OutputMonitor::DspState {
    std::array<output_glitch::StepDetectorState, kMixChannels> stepDetectors;
    std::array<output_glitch::ClipRunState, kMixChannels> clipRuns;
    output_glitch::GlitchRing events;
    quint64 frameCounter = 0;
    qint64 previousArrivalNs = -1;
    quint32 previousBlockFrames = 0;
    quint32 sampleRateHz = kMixSampleRate;

    void checkCallbackTiming(DWORD frameCount) {
        const qint64 nowNs = monotonicNowNs();
        const auto timing = output_glitch::computeLateCallback(
            previousArrivalNs, previousBlockFrames, sampleRateHz, nowNs);

        if (output_glitch::isLate(timing, output_glitch::kDefaultLateCallbackThresholdMs)) {
            events.tryPush({
                output_glitch::GlitchKind::LateCallback,
                0,
                frameCounter,
                static_cast<double>(timing.lateMs),
                frameCount,
            });
        }

        previousArrivalNs = nowNs;
        previousBlockFrames = frameCount;
    }

    void scanBlockSamples(const float* samples, DWORD frameCount) {
        for (DWORD frame = 0; frame < frameCount; ++frame) {
            const quint64 absoluteFrame = frameCounter + frame;

            for (int channel = 0; channel < kMixChannels; ++channel) {
                const float sample = samples[frame * kMixChannels + channel];

                float stepMagnitude = 0.0f;
                if (output_glitch::updateStepDetector(
                        &stepDetectors[channel], sample, output_glitch::kDefaultStepThreshold,
                        &stepMagnitude)) {
                    events.tryPush({
                        output_glitch::GlitchKind::Step,
                        static_cast<quint8>(channel),
                        absoluteFrame,
                        stepMagnitude,
                        0,
                    });
                }

                const auto clip = output_glitch::updateClipRun(
                    &clipRuns[channel], sample, output_glitch::kDefaultClipThreshold, absoluteFrame);
                if (clip.runEnded) {
                    events.tryPush({
                        output_glitch::GlitchKind::Clip,
                        static_cast<quint8>(channel),
                        clip.startFrame,
                        0.0,
                        clip.length,
                    });
                }
            }
        }
    }

    static void CALLBACK processBlock(HDSP, DWORD, void* buffer, DWORD lengthBytes, void* user) {
        if (buffer == nullptr || user == nullptr || lengthBytes == 0) {
            return;
        }

        auto& state = *static_cast<DspState*>(user);
        const auto* samples = static_cast<const float*>(buffer);
        const DWORD frameCount = lengthBytes / kMixFrameBytes;

        state.checkCallbackTiming(frameCount);
        state.scanBlockSamples(samples, frameCount);
        state.frameCounter += frameCount;
    }
};

OutputMonitor::OutputMonitor() = default;

OutputMonitor::~OutputMonitor() {
    detach();
}

void OutputMonitor::attach(quint32 mixerHandle) {
    detach();
    if (!debug_options::audioDebugOutputEnabled() || mixerHandle == 0) {
        return;
    }

    state_ = std::make_unique<DspState>();
    BASS_CHANNELINFO info{};
    state_->sampleRateHz = BASS_ChannelGetInfo(mixerHandle, &info) && info.freq ? info.freq : kMixSampleRate;
    mixerHandle_ = mixerHandle;
    dspHandle_ = BASS_ChannelSetDSPEx(mixerHandle_, &DspState::processBlock, state_.get(), 0, BASS_DSP_READONLY);
    if (dspHandle_ == 0) {
        state_.reset();
        mixerHandle_ = 0;
    }
}

void OutputMonitor::detach() {
    if (dspHandle_ != 0) {
        BASS_ChannelLock(mixerHandle_, TRUE);
        BASS_ChannelRemoveDSP(mixerHandle_, dspHandle_);
        BASS_ChannelLock(mixerHandle_, FALSE);
    }

    dspHandle_ = 0;
    mixerHandle_ = 0;
    state_.reset();
}

void OutputMonitor::drain(quint64 transactionId) {
    if (!state_) {
        return;
    }

    output_glitch::GlitchEvent event;
    while (state_->events.tryPop(&event)) {
        debug_log::appendLine(debug_log::Channel::Audio, {},
                              output_glitch::glitchEventPayload(transactionId, state_->sampleRateHz, event));
    }

    const quint64 dropped = state_->events.takeDroppedCount();
    if (dropped > 0) {
        debug_log::appendLine(debug_log::Channel::Audio, QStringLiteral("audio_monitor"),
                              QStringLiteral("dropped_diagnostic_events=%1").arg(dropped));
    }
}

} // namespace miacode::audio
