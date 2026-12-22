#pragma once

namespace miacode::preview::scene {

struct PreviewObjectStatsSnapshot {
    int tapTotal = 0;
    int tapPlayed = 0;
    int holdTotal = 0;
    int holdPlayed = 0;
    int slideTotal = 0;
    int slidePlayed = 0;
    int touchTotal = 0;
    int touchPlayed = 0;
    int breakTotal = 0;
    int breakPlayed = 0;
    int totalCount = 0;
    int totalPlayed = 0;

    bool operator==(const PreviewObjectStatsSnapshot&) const = default;
};

} // namespace miacode::preview::scene
