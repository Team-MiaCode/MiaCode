#pragma once

#include "timeline/TimelineSceneState.h"

class QQuickWindow;
class QSGNode;

// Vertical measure and subdivision strokes use device-pixel coverage fringes.
// The layer shares the exact scroll transform with waveform and note layers.
class TimelineQuickGridLinesLayer
{
public:
    QSGNode* updateNode(
        QSGNode* oldNode,
        const miacode::timeline::TimelineSceneState& state,
        QQuickWindow* window) const;
};
