#pragma once

#include "timeline/scene/Scene.h"

class QQuickWindow;
class QSGNode;

namespace miacode::timeline::render {

class HeaderLayer
{
public:
    QSGNode* updateNode(
        QSGNode* oldNode,
        const miacode::timeline::Scene& state,
        QQuickWindow* window) const;
};

}  // namespace miacode::timeline::render
