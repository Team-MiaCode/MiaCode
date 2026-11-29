#pragma once

#include <QSGNode>

namespace miacode::timeline::render::nodes {

inline void clear(QSGNode* parent)
{
    if (parent == nullptr) return;
    while (QSGNode* child = parent->firstChild()) {
        parent->removeChildNode(child);
        delete child;
    }
}

inline QSGNode* child(QSGNode* parent, int index)
{
    if (parent == nullptr || index < 0) return nullptr;
    QSGNode* node = parent->firstChild();
    for (int current = 0; node != nullptr && current < index; ++current) {
        node = node->nextSibling();
    }
    return node;
}

}  // namespace miacode::timeline::render::nodes
