#pragma once

#include "timeline/scene/Scene.h"

class QSGNode;
class QQuickWindow;

namespace miacode::timeline::render {

class WaveformLayer
{
public:
    QSGNode* updateNode(
        QSGNode* oldNode,
        const miacode::timeline::Scene& state,
        QQuickWindow* window) const;
};

}  // namespace miacode::timeline::render
