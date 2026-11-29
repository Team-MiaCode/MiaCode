#pragma once

#include "timeline/scene/Scene.h"

class QQuickWindow;
class QSGNode;
namespace miacode::timeline::render { class TextureCache; }

namespace miacode::timeline::render {

class NotesLayer
{
public:
    QSGNode* updateNode(
        QSGNode* oldNode,
        const miacode::timeline::Scene& state,
        QQuickWindow* window,
        TextureCache* textures) const;
};

}  // namespace miacode::timeline::render
