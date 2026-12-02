#include "timeline/render/GridLayer.h"

#include <QSGNode>

#include "timeline/render/Batches.h"

#include "timeline/render/Nodes.h"

namespace miacode::timeline::render {


namespace {

struct RootNode : public QSGNode {
    bool initialized = false;
    quint64 revision = 0;
    quint64 layoutRevision = 0;
    quint64 appearanceRevision = 0;
};

}  // namespace

QSGNode* GridLayer::updateNode(
    QSGNode* oldNode,
    const miacode::timeline::Scene& state) const
{
    auto* root = dynamic_cast<RootNode*>(oldNode);
    if (root == nullptr) {
        delete oldNode;
        root = new RootNode();
    }
    if (root->initialized && root->revision == state.gridRevision
        && root->layoutRevision == state.layoutRevision
        && root->appearanceRevision == state.appearanceRevision) {
        return root;
    }
    nodes::clear(root);
    for (const auto& rect : state.baseBackgroundRects) {
        root->appendChildNode(rectNode(rect));
    }
    root->initialized = true;
    root->revision = state.gridRevision;
    root->layoutRevision = state.layoutRevision;
    root->appearanceRevision = state.appearanceRevision;
    return root;
}

}  // namespace miacode::timeline::render
