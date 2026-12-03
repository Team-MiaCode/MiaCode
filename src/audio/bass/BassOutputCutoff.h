#pragma once

#include "audio/AudioTypes.h"

#include <mutex>

namespace miacode::audio {

// Shared by one service and its session. Native route notifications never own streams.
class BassOutputCutoff final
{
public:
    void arm(quint32 mixer, int deviceIndex);
    void disarm();
    miacode::audio::OutputCutoffResult pause();

private:
    std::mutex mutex_;
    quint32 mixer_ = 0;
    int deviceIndex_ = -1;
};

}  // namespace miacode::audio
