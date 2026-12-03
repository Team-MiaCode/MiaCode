#pragma once

#include <QtGlobal>
#include <cmath>
#include <algorithm>

namespace miacode::audio {

struct ClockMapping
{
    double chartAnchor = 0.0;
    double playbackRate = 1.0;
    quint64 mixerAnchor = 0;
    double bytesPerSecond = 1.0;

    double chartSecondsAt(quint64 position) const
    {
        const double delta = static_cast<double>(position) - static_cast<double>(mixerAnchor);
        return chartAnchor + delta / bytesPerSecond * playbackRate;
    }

    quint64 mixerBytePositionAt(double chartSeconds) const
    {
        constexpr quint64 kFrameBytes = 2 * sizeof(float);
        const double frames = (chartSeconds - chartAnchor) / playbackRate * bytesPerSecond / kFrameBytes;
        return mixerAnchor + static_cast<quint64>(std::max(0.0, std::round(frames))) * kFrameBytes;
    }
};

} // namespace miacode::audio
