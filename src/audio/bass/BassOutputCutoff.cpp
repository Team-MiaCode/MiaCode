#include "audio/bass/BassOutputCutoff.h"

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

BassOutputCutoff::ResumeGuard::ResumeGuard(BassOutputCutoff& cutoff, quint64 generation)
    : lock_(cutoff.mutex_), allowed_(cutoff.allowsPlayback(generation)) {}

void BassOutputCutoff::setPlaybackBoundary(quint64 generation) {
    quint64 observed = playbackBoundary_.load(std::memory_order_acquire);
    while (observed < generation
           && !playbackBoundary_.compare_exchange_weak(observed, generation, std::memory_order_acq_rel,
                                                       std::memory_order_acquire)) {
    }
}

bool BassOutputCutoff::allowsPlayback(quint64 generation) const {
    const quint64 boundary = playbackBoundary_.load(std::memory_order_acquire);
    return boundary == 0 || generation > boundary;
}

bool BassOutputCutoff::arm(quint32 mixerHandle, int deviceIndex, quint64 generation) {
    const std::lock_guard lock(mutex_);
    if (!allowsPlayback(generation)) {
        return false;
    }
    mixerHandle_ = mixerHandle;
    deviceIndex_ = deviceIndex;
    return true;
}

void BassOutputCutoff::disarm() {
    const std::lock_guard lock(mutex_);
    mixerHandle_ = 0;
    deviceIndex_ = -1;
}

OutputCutoffResult BassOutputCutoff::pause() {
    OutputCutoffResult result;
    result.startedMonotonicNs = monotonicNowNs();

    {
        const std::lock_guard lock(mutex_);
        result.available = mixerHandle_ != 0;
        result.outputDeviceIndex = deviceIndex_;

        if (result.available) {
            result.attempted = true;
            // Pause only this service's mixer so auditions and other windows stay unaffected.
            result.paused = BASS_ChannelPause(mixerHandle_) != FALSE;
            if (!result.paused) {
                result.nativeErrorCode = static_cast<int>(BASS_ErrorGetCode());
            }
        }
    }

    result.finishedMonotonicNs = monotonicNowNs();
    return result;
}

} // namespace miacode::audio
