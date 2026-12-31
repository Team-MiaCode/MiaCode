#include "timeline/render/OverlayLayer.h"

#include <QHash>
#include <QMatrix4x4>
#include <QQuickWindow>
#include <QSGClipNode>
#include <QSGNode>
#include <QSGSimpleRectNode>
#include <QSGTransformNode>

#include "timeline/render/Batches.h"
#include "timeline/render/TextureCache.h"

#include "timeline/render/Nodes.h"

namespace miacode::timeline::render {


namespace {

struct RootNode : public QSGNode {
    int page = -1;
    quint64 staticRevision = 0;
    quint64 transformedStaticNotesRevision = 0;
    quint64 transformedStaticRevision = 0;
    quint64 headerRevision = 0;
    quint64 headerDynamicRevision = 0;
    quint64 dynamicRevision = 0;
    quint64 layoutRevision = 0;
    quint64 appearanceRevision = 0;
    double horizontalScrollValue = 0.0;
};


void updateVerticalLineSlot(
    QSGSimpleRectNode* node,
    bool visible,
    const miacode::timeline::Line& line,
    qreal horizontalScrollValue)
{
    if (node == nullptr) {
        return;
    }
    if (!visible) {
        node->setRect(QRectF());
        return;
    }
    const qreal width = qMax<qreal>(1.0, line.width);
    const qreal top = qMin(line.start.y(), line.end.y());
    // Resolve the viewport position before QSG converts geometry to floats.
    // A centered playhead then keeps one position as its world coordinate grows.
    node->setRect(QRectF(
        line.start.x() - horizontalScrollValue - (width * 0.5),
        top,
        width,
        qAbs(line.end.y() - line.start.y())));
    node->setColor(line.color);
}

void rebuildOverlaySlots(RootNode* root)
{
    if (root == nullptr) {
        return;
    }
    nodes::clear(root);

    root->appendChildNode(new QSGNode());

    auto* transformedClipRoot = new QSGClipNode();
    transformedClipRoot->setIsRectangular(true);
    auto* transformRoot = new QSGTransformNode();
    transformRoot->appendChildNode(new QSGNode());
    transformedClipRoot->appendChildNode(transformRoot);
    root->appendChildNode(transformedClipRoot);

    auto* viewportClipRoot = new QSGClipNode();
    viewportClipRoot->setIsRectangular(true);
    auto* viewportRoot = new QSGNode();
    viewportRoot->appendChildNode(new QSGSimpleRectNode());
    viewportRoot->appendChildNode(new QSGSimpleRectNode());
    viewportRoot->appendChildNode(new QSGSimpleRectNode());
    viewportClipRoot->appendChildNode(viewportRoot);
    root->appendChildNode(viewportClipRoot);

    auto* headerClipRoot = new QSGClipNode();
    headerClipRoot->setIsRectangular(true);
    auto* headerTransformRoot = new QSGTransformNode();
    headerTransformRoot->appendChildNode(new QSGNode());
    headerClipRoot->appendChildNode(headerTransformRoot);
    root->appendChildNode(headerClipRoot);
}

bool overlaySlotsValid(RootNode* root)
{
    if (root == nullptr) {
        return false;
    }
    QSGNode* staticRoot = nodes::child(root, 0);
    auto* transformedClipRoot = dynamic_cast<QSGClipNode*>(nodes::child(root, 1));
    auto* viewportClipRoot = dynamic_cast<QSGClipNode*>(nodes::child(root, 2));
    auto* headerClipRoot = dynamic_cast<QSGClipNode*>(nodes::child(root, 3));
    if (staticRoot == nullptr || transformedClipRoot == nullptr || viewportClipRoot == nullptr
        || headerClipRoot == nullptr) {
        return false;
    }
    auto* transformRoot = dynamic_cast<QSGTransformNode*>(transformedClipRoot->firstChild());
    auto* headerTransformRoot = dynamic_cast<QSGTransformNode*>(headerClipRoot->firstChild());
    return transformRoot != nullptr
        && transformRoot->firstChild() != nullptr
        && viewportClipRoot->firstChild() != nullptr
        && dynamic_cast<QSGSimpleRectNode*>(nodes::child(viewportClipRoot->firstChild(), 0)) != nullptr
        && dynamic_cast<QSGSimpleRectNode*>(nodes::child(viewportClipRoot->firstChild(), 1)) != nullptr
        && dynamic_cast<QSGSimpleRectNode*>(nodes::child(viewportClipRoot->firstChild(), 2)) != nullptr
        && headerTransformRoot != nullptr
        && headerTransformRoot->firstChild() != nullptr;
}

}  // namespace

QSGNode* OverlayLayer::updateNode(
    QSGNode* oldNode,
    const miacode::timeline::Scene& state,
    QQuickWindow* window,
    TextureCache* textures) const
{
    auto* root = dynamic_cast<RootNode*>(oldNode);
    if (root == nullptr) {
        delete oldNode;
        root = new RootNode();
    }
    const bool slotsRebuilt = !overlaySlotsValid(root);
    if (slotsRebuilt) {
        rebuildOverlaySlots(root);
    }

    QSGNode* staticRoot = nodes::child(root, 0);
    auto* transformedClipRoot = dynamic_cast<QSGClipNode*>(nodes::child(root, 1));
    auto* transformRoot = transformedClipRoot != nullptr
        ? dynamic_cast<QSGTransformNode*>(transformedClipRoot->firstChild())
        : nullptr;
    QSGNode* transformedStaticRoot = transformRoot != nullptr ? nodes::child(transformRoot, 0) : nullptr;
    auto* viewportClipRoot = dynamic_cast<QSGClipNode*>(nodes::child(root, 2));
    QSGNode* viewportRoot = viewportClipRoot != nullptr ? viewportClipRoot->firstChild() : nullptr;
    auto* headerClipRoot = dynamic_cast<QSGClipNode*>(nodes::child(root, 3));
    auto* headerTransformRoot = headerClipRoot != nullptr
        ? dynamic_cast<QSGTransformNode*>(headerClipRoot->firstChild())
        : nullptr;
    QSGNode* headerTriangleRoot = headerTransformRoot != nullptr ? headerTransformRoot->firstChild() : nullptr;

    const QRectF timelineClipRect(
        state.timelineLeft,
        state.timelineTop,
        qMax(0, state.viewportSize.width() - state.timelineLeft),
        state.timelineHeight);
    const qreal headerLeft = qMax(state.timelineLeft, state.headerMarkerLeftLimit);
    const qreal headerRight = qBound<qreal>(headerLeft, state.headerMarkerRightLimit, state.viewportSize.width());
    const QRectF headerClipRect(headerLeft, 0.0, qMax<qreal>(0.0, headerRight - headerLeft), state.timelineTop);
    if (transformedClipRoot != nullptr) {
        transformedClipRoot->setClipRect(timelineClipRect);
    }
    if (viewportClipRoot != nullptr) {
        viewportClipRoot->setClipRect(timelineClipRect);
    }
    if (headerClipRoot != nullptr) {
        headerClipRoot->setClipRect(headerClipRect);
    }
    QMatrix4x4 scrollTransform;
    scrollTransform.translate(-static_cast<float>(state.horizontalScrollValue), 0.0f);
    if (transformRoot != nullptr) {
        transformRoot->setMatrix(scrollTransform);
    }
    if (headerTransformRoot != nullptr) {
        headerTransformRoot->setMatrix(scrollTransform);
    }

    const bool appearanceChanged = root->appearanceRevision != state.appearanceRevision;
    const bool layoutChanged = root->layoutRevision != state.layoutRevision;
    if (slotsRebuilt || appearanceChanged || layoutChanged || root->staticRevision != state.gridRevision) {
        nodes::clear(staticRoot);
        for (const auto& rect : state.frameRects) {
            staticRoot->appendChildNode(rectNode(rect));
        }
        for (const auto& line : state.frameLines) {
            staticRoot->appendChildNode(lineNode(line));
        }
        for (const auto& label : state.laneLabels) {
            if (label.text.isEmpty()) {
                continue;
            }
            staticRoot->appendChildNode(textNode(window, label));
        }
        root->staticRevision = state.gridRevision;
    }

    if (slotsRebuilt
        || appearanceChanged
        || layoutChanged
        || root->page != state.page
        || root->transformedStaticNotesRevision != state.notesRevision
        || root->transformedStaticRevision != state.overlayRevision) {
        nodes::clear(transformedStaticRoot);
        if (textures != nullptr) {
            SpriteBatch batch(transformedStaticRoot);
            QHash<QString, QSGTexture*> glyphTextures;
            for (const auto& glyph : state.muriDots) {
                const QString key = QStringLiteral("muri_dot|%1|%2|%3")
                                        .arg(qRound(glyph.rect.width()))
                                        .arg(qRound(glyph.rect.height()))
                                        .arg(glyph.fillColor.name(QColor::HexArgb));
                auto texture = glyphTextures.constFind(key);
                if (texture == glyphTextures.constEnd()) {
                    texture = glyphTextures.insert(key, textures->textureForKey(key, glyphImage(glyph)));
                }
                batch.appendQuad(texture.value(), glyph.rect);
            }
            batch.flush();
        }
        root->transformedStaticNotesRevision = state.notesRevision;
        root->transformedStaticRevision = state.overlayRevision;
    }

    if (slotsRebuilt
        || appearanceChanged
        || layoutChanged
        || root->horizontalScrollValue != state.horizontalScrollValue
        || root->dynamicRevision != state.overlayDynamicRevision) {
        updateVerticalLineSlot(
            dynamic_cast<QSGSimpleRectNode*>(nodes::child(viewportRoot, 0)),
            state.hasPlayheadLine,
            state.playheadLine,
            state.horizontalScrollValue);
        updateVerticalLineSlot(
            dynamic_cast<QSGSimpleRectNode*>(nodes::child(viewportRoot, 1)),
            state.hasCursorLine,
            state.cursorLine,
            state.horizontalScrollValue);
        updateVerticalLineSlot(
            dynamic_cast<QSGSimpleRectNode*>(nodes::child(viewportRoot, 2)),
            state.hasDragCenterLine,
            state.dragCenterLine,
            0.0);
        root->dynamicRevision = state.overlayDynamicRevision;
        root->horizontalScrollValue = state.horizontalScrollValue;
    }

    if (slotsRebuilt
        || appearanceChanged
        || layoutChanged
        || root->page != state.page
        || root->headerRevision != state.headerRevision
        || root->headerDynamicRevision != state.overlayDynamicRevision) {
        nodes::clear(headerTriangleRoot);
        for (const auto& triangle : state.headerMarkers) {
            headerTriangleRoot->appendChildNode(triangleNode(triangle));
        }
        if (state.hasEntryMarker) {
            headerTriangleRoot->appendChildNode(triangleNode(state.entryMarker));
        }
        if (state.hasCursorMarker) {
            headerTriangleRoot->appendChildNode(triangleNode(state.cursorMarker));
        }
        root->headerRevision = state.headerRevision;
        root->headerDynamicRevision = state.overlayDynamicRevision;
    }
    root->page = state.page;
    root->layoutRevision = state.layoutRevision;
    root->appearanceRevision = state.appearanceRevision;
    return root;
}

}  // namespace miacode::timeline::render
