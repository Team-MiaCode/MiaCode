#pragma once

#include "core/chart/document/SimaiTimingMetadata.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace miacode::simai {

inline bool usableBpm(double bpm)
{
    // Subdivision math multiplies BPM by a positive int and may divide by BPM.
    return std::isfinite(bpm) && bpm > 0.0 && std::isfinite(240.0 / bpm)
        && bpm <= std::numeric_limits<double>::max() / std::numeric_limits<int>::max();
}

// A normal comma produces at most one line. Bound additional work across the
// chart, including incremental quick parses that restart from an earlier row.
template<typename Append>
bool advanceMeasureGrid(double& start, double target, double duration,
                        double epsilon, int& extraLines, Append append)
{
    if (!(duration > 0.0) || !std::isfinite(duration) || !std::isfinite(target)) return false;
    // A fixed epsilon can span billions of measures at an extreme tempo.
    const double limit = target + std::min(epsilon, duration * 0.25);
    int count = 0;
    for (;;) {
        const double next = start + duration;
        if (next > limit) return true;
        if (!(next > start)) return false;
        if (++count > kMaxMeasureLinesPerStep
            || (count > 1 && extraLines >= kMaxMeasureLinesPerStep)) {
            // Leave a bounded phase for subsequent rows without materializing the gap.
            start = target - std::fmod(target - start, duration);
            return false;
        }
        if (count > 1) ++extraLines;
        start = next;
        append(start);
    }
}

}  // namespace miacode::simai
