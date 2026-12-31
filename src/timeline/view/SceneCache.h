#pragma once

#include <cmath>
#include <optional>

#include "timeline/scene/Scene.h"

namespace miacode::timeline::view {

inline int scrollPage(double scroll, int width)
{
    return width > 0 ? static_cast<int>(std::floor(scroll / width)) : 0;
}

struct HeaderBounds {
    int left = 0;
    int right = 0;
    int markerLeft = 0;
    int markerRight = 0;
    bool operator==(const HeaderBounds&) const = default;
};

struct Revisions {
    quint64 appearance = 0;
    quint64 layout = 0;
    quint64 grid = 0;
    quint64 waveform = 0;
    quint64 header = 0;
    quint64 notes = 0;
    quint64 overlay = 0;
    bool operator==(const Revisions&) const = default;
};

struct SceneKey {
    QSize viewport;
    int page = 0;
    HeaderBounds headerBounds;
    Revisions revisions;
    double zoom = 0.0;
    double scale = 0.0;

    bool operator==(const SceneKey&) const = default;
};

// Data revisions and the culled page are independent parts of the cache identity.
struct SceneCache {
    std::optional<SceneKey> key;
    Scene state;

    void invalidate() { key.reset(); }
    bool contains(const SceneKey& candidate) const { return key && *key == candidate; }
};

}  // namespace miacode::timeline::view
