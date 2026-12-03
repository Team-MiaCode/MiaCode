#pragma once

#include <QtGlobal>
#include <cmath>
#include <algorithm>

namespace miacode::audio {

struct ClockMapping
{
    double anchorChartSeconds = 0.0;
    double playbackRate = 1.0;
    quint64 anchorMixerBytes = 0;
    double mixerBytesPerSecond = 1.0;

    double chartSecondsAt(quint64 mixerBytePosition) const
    {
        const double elapsedMixerBytes =
            static_cast<double>(mixerBytePosition) - static_cast<double>(anchorMixerBytes);
        return anchorChartSeconds + elapsedMixerBytes / mixerBytesPerSecond * playbackRate;
    }

    quint64 mixerBytePositionAt(double chartSeconds) const
    {
        constexpr quint64 kFrameBytes = 2 * sizeof(float);
        const double elapsedFrames =
            (chartSeconds - anchorChartSeconds) / playbackRate * mixerBytesPerSecond / kFrameBytes;
        return anchorMixerBytes
            + static_cast<quint64>(std::max(0.0, std::round(elapsedFrames))) * kFrameBytes;
    }
};

} // namespace miacode::audio
