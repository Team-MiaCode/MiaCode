#pragma once

#include "audio/AudioTypes.h"

#include <mutex>

namespace miacode::audio {

// Shared emergency-pause bridge between one AudioService and its PlaybackSession.
// Native route notifications can silence the mixer without owning stream handles.
class BassOutputCutoff final {
public:
    void arm(quint32 mixerHandle, int deviceIndex);
    void disarm();
    OutputCutoffResult pause();

private:
    std::mutex mutex_;
    quint32 mixerHandle_ = 0;
    int deviceIndex_ = -1;
};

} // namespace miacode::audio
