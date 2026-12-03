#pragma once

#include "audio/MixFormat.h"

#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace miacode::audio {

// Linear mapping between chart time (seconds) and the nonstop mixer's decode byte counter.
struct ClockMapping {
    double chartAnchor = 0.0;
    double playbackRate = 1.0;
    quint64 mixerAnchor = 0;
    double bytesPerSecond = 1.0;

    double chartSecondsAt(quint64 mixerBytePosition) const {
        const double deltaBytes =
            static_cast<double>(mixerBytePosition) - static_cast<double>(mixerAnchor);
        return chartAnchor + (deltaBytes / bytesPerSecond) * playbackRate;
    }

    quint64 mixerBytePositionAt(double chartSeconds) const {
        const double deltaSeconds = (chartSeconds - chartAnchor) / playbackRate;
        const double frameOffset = (deltaSeconds * bytesPerSecond) / kMixFrameBytes;
        const quint64 alignedBytes = static_cast<quint64>(std::max(0.0, std::round(frameOffset)))
            * static_cast<quint64>(kMixFrameBytes);
        return mixerAnchor + alignedBytes;
    }
};

} // namespace miacode::audio
