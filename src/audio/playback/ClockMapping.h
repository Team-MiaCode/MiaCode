#pragma once

#include <QtGlobal>
#include <cmath>
#include <algorithm>

namespace miacode::audio {

struct ClockMapping
{
    double chartSeconds = 0.0;
    double playbackRate = 1.0;
    quint64 mixerBytes = 0;
    double bytesPerSecond = 1.0;

    double chartAt(quint64 position) const
    {
        const double delta = static_cast<double>(position) - static_cast<double>(mixerBytes);
        return chartSeconds + delta / bytesPerSecond * playbackRate;
    }

    quint64 positionAt(double second) const
    {
        constexpr quint64 kFrameBytes = 2 * sizeof(float);
        const double frames = (second - chartSeconds) / playbackRate * bytesPerSecond / kFrameBytes;
        return mixerBytes + static_cast<quint64>(std::max(0.0, std::round(frames))) * kFrameBytes;
    }
};

} // namespace miacode::audio
