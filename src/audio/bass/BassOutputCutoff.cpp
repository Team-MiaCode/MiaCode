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

void BassOutputCutoff::arm(quint32 mixerHandle, int deviceIndex) {
    const std::lock_guard lock(mutex_);
    mixerHandle_ = mixerHandle;
    deviceIndex_ = deviceIndex;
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
