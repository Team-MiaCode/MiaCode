#pragma once

#include "timeline/scene/Scene.h"

class QQuickWindow;
class QSGNode;

// Vertical measure and subdivision strokes use device-pixel coverage fringes.
// The layer shares the exact scroll transform with waveform and note layers.
namespace miacode::timeline::render {

class GridLinesLayer
{
public:
    QSGNode* updateNode(
        QSGNode* oldNode,
        const miacode::timeline::Scene& state,
        QQuickWindow* window) const;
};

}  // namespace miacode::timeline::render
