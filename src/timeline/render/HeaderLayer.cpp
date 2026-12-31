#include "timeline/render/HeaderLayer.h"

#include <QMatrix4x4>
#include <QSGClipNode>
#include <QSGTransformNode>

#include "timeline/render/Nodes.h"
#include "timeline/render/Batches.h"

namespace miacode::timeline::render {


namespace {

struct RootNode : QSGNode {
    RootNode()
    {
        appendChildNode(new QSGNode());
        auto* clip = new QSGClipNode();
        clip->setIsRectangular(true);
        auto* transform = new QSGTransformNode();
        transform->appendChildNode(new QSGNode());
        clip->appendChildNode(transform);
        appendChildNode(clip);
    }

    int page = -1;
    quint64 gridRevision = 0;
    quint64 headerRevision = 0;
    quint64 layoutRevision = 0;
    quint64 appearanceRevision = 0;
};

}  // namespace

QSGNode* HeaderLayer::updateNode(
    QSGNode* oldNode,
    const miacode::timeline::Scene& state,
    QQuickWindow* window) const
{
    auto* root = dynamic_cast<RootNode*>(oldNode);
    if (root == nullptr) {
        delete oldNode;
        root = new RootNode();
    }
    QSGNode* lanes = root->firstChild();
    auto* clip = static_cast<QSGClipNode*>(nodes::child(root, 1));
    auto* transform = static_cast<QSGTransformNode*>(clip->firstChild());
    QSGNode* labels = transform->firstChild();
    const qreal left = qMax(state.timelineLeft, state.headerLeftLimit);
    const qreal right = qBound<qreal>(left, state.headerRightLimit, state.viewportSize.width());
    clip->setClipRect(QRectF(left, 0.0, qMax<qreal>(0.0, right - left), state.timelineTop));
    QMatrix4x4 matrix;
    matrix.translate(-static_cast<float>(state.horizontalScrollValue), 0.0f);
    transform->setMatrix(matrix);

    const bool geometryChanged = root->page < 0 || root->appearanceRevision != state.appearanceRevision
        || root->layoutRevision != state.layoutRevision;
    if (geometryChanged || root->gridRevision != state.gridRevision) {
        nodes::clear(lanes);
        for (const auto& rect : state.laneOverlayRects) {
            lanes->appendChildNode(rectNode(rect));
        }
    }
    if (geometryChanged || root->page != state.page || root->headerRevision != state.headerRevision) {
        nodes::clear(labels);
        for (const auto& label : state.headerLabels) {
            labels->appendChildNode(textNode(window, label));
        }
    }
    root->page = state.page;
    root->gridRevision = state.gridRevision;
    root->headerRevision = state.headerRevision;
    root->layoutRevision = state.layoutRevision;
    root->appearanceRevision = state.appearanceRevision;
    return root;
}

}  // namespace miacode::timeline::render
