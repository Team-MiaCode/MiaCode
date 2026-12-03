#include "audio/bass/BassOutputCutoff.h"

#include <chrono>

#include "bass.h"

namespace miacode::audio {
namespace {
qint64 monotonicNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
}

void BassOutputCutoff::arm(quint32 mixerHandle, int deviceIndex)
{
    const std::lock_guard lock(mutex_);
    mixerHandle_ = mixerHandle;
    deviceIndex_ = deviceIndex;
}

void BassOutputCutoff::disarm()
{
    const std::lock_guard lock(mutex_);
    mixerHandle_ = 0;
    deviceIndex_ = -1;
}

miacode::audio::OutputCutoffResult BassOutputCutoff::pause()
{
    miacode::audio::OutputCutoffResult result;
    result.startedMonotonicNs = monotonicNs();
    {
        const std::lock_guard lock(mutex_);
        result.available = mixerHandle_ != 0;
        result.outputDeviceIndex = deviceIndex_;
        if (result.available) {
            result.attempted = true;
            // Pause only this service's mixer; auditions and other windows have independent outputs.
            result.paused = BASS_ChannelPause(mixerHandle_) != FALSE;
            if (!result.paused) {
                result.nativeErrorCode = static_cast<int>(BASS_ErrorGetCode());
            }
        }
    }
    result.finishedMonotonicNs = monotonicNs();
    return result;
}
} // namespace miacode::audio
