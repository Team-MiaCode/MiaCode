#pragma once

#include "timeline/scene/Scene.h"

class QSGNode;

namespace miacode::timeline::render {

class GridLayer
{
public:
    QSGNode* updateNode(
        QSGNode* oldNode,
        const miacode::timeline::Scene& state) const;
};

}  // namespace miacode::timeline::render
