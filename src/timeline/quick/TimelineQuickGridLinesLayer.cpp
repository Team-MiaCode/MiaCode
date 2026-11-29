#include "timeline/quick/TimelineQuickGridLinesLayer.h"

#include <QMatrix4x4>
#include <QQuickWindow>

#include <QSGClipNode>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGMaterial>
#include <QSGNode>
#include <QSGTransformNode>
#include <QSGVertexColorMaterial>

namespace {

struct TimelineQuickGridLinesRootNode : public QSGNode {
    quint64 gridRevision = 0;
    quint64 layoutRevision = 0;
    quint64 appearanceRevision = 0;
    qreal devicePixelRatio = 0.0;
};

QSGGeometryNode* buildGridLinesNode(
    const QVector<miacode::timeline::TimelineSceneLine>& lines,
    qreal devicePixelRatio)
{
    if (lines.isEmpty()) {
        return nullptr;
    }

    constexpr int verticesPerLine = 8;
    constexpr int indicesPerLine = 18;
    auto* geometry = new QSGGeometry(
        QSGGeometry::defaultAttributes_ColoredPoint2D(),
        lines.size() * verticesPerLine,
        lines.size() * indicesPerLine,
        QSGGeometry::UnsignedIntType);
    geometry->setDrawingMode(QSGGeometry::DrawTriangles);
    auto* vertices = geometry->vertexDataAsColoredPoint2D();
    auto* indices = geometry->indexDataAsUInt();
    const qreal halfPixel = 0.5 / devicePixelRatio;

    for (qsizetype lineIndex = 0; lineIndex < lines.size(); ++lineIndex) {
        const auto& line = lines.at(lineIndex);
        const qreal center = line.start.x();
        const qreal halfWidth = qMax<qreal>(1.0, line.width) * 0.5;
        const qreal top = qMin(line.start.y(), line.end.y());
        const qreal bottom = qMax(line.start.y(), line.end.y());
        // The fringe integrates horizontal coverage over one device pixel.
        // Its width stays fixed while the entire stroke scrolls by a fraction.
        const qreal columns[]{
            center - halfWidth - halfPixel,
            qMin(center, center - halfWidth + halfPixel),
            qMax(center, center + halfWidth - halfPixel),
            center + halfWidth + halfPixel,
        };
        const int base = static_cast<int>(lineIndex) * verticesPerLine;
        for (int column = 0; column < 4; ++column) {
            const qreal alpha = column == 0 || column == 3 ? 0.0 : line.color.alphaF();
            const auto red = static_cast<uchar>(qRound(line.color.redF() * alpha * 255.0));
            const auto green = static_cast<uchar>(qRound(line.color.greenF() * alpha * 255.0));
            const auto blue = static_cast<uchar>(qRound(line.color.blueF() * alpha * 255.0));
            const auto opacity = static_cast<uchar>(qRound(alpha * 255.0));
            vertices[base + column * 2].set(
                static_cast<float>(columns[column]), static_cast<float>(top),
                red, green, blue, opacity);
            vertices[base + column * 2 + 1].set(
                static_cast<float>(columns[column]), static_cast<float>(bottom),
                red, green, blue, opacity);
        }
        int index = static_cast<int>(lineIndex) * indicesPerLine;
        for (quint32 band = 0; band < 3; ++band) {
            const quint32 left = static_cast<quint32>(base) + band * 2;
            indices[index++] = left;
            indices[index++] = left + 2;
            indices[index++] = left + 1;
            indices[index++] = left + 1;
            indices[index++] = left + 2;
            indices[index++] = left + 3;
        }
    }

    auto* material = new QSGVertexColorMaterial();
    material->setFlag(QSGMaterial::Blending, true);
    auto* node = new QSGGeometryNode();
    node->setGeometry(geometry);
    node->setMaterial(material);
    node->setFlag(QSGNode::OwnsGeometry);
    node->setFlag(QSGNode::OwnsMaterial);
    return node;
}

void clearChildren(QSGNode* node)
{
    if (node == nullptr) {
        return;
    }
    while (QSGNode* child = node->firstChild()) {
        node->removeChildNode(child);
        delete child;
    }
}

QSGClipNode* ensureClipRoot(TimelineQuickGridLinesRootNode* root)
{
    if (root == nullptr) {
        return nullptr;
    }
    auto* clipRoot = dynamic_cast<QSGClipNode*>(root->firstChild());
    if (clipRoot != nullptr) {
        return clipRoot;
    }
    if (QSGNode* child = root->firstChild(); child != nullptr) {
        root->removeChildNode(child);
        delete child;
    }
    clipRoot = new QSGClipNode();
    clipRoot->setIsRectangular(true);
    root->appendChildNode(clipRoot);
    return clipRoot;
}

QSGTransformNode* ensureTransformRoot(QSGClipNode* clipRoot)
{
    if (clipRoot == nullptr) {
        return nullptr;
    }
    auto* transformRoot = dynamic_cast<QSGTransformNode*>(clipRoot->firstChild());
    if (transformRoot != nullptr) {
        return transformRoot;
    }
    if (QSGNode* child = clipRoot->firstChild(); child != nullptr) {
        clipRoot->removeChildNode(child);
        delete child;
    }
    transformRoot = new QSGTransformNode();
    transformRoot->appendChildNode(new QSGNode());
    clipRoot->appendChildNode(transformRoot);
    return transformRoot;
}

QSGNode* ensureContentRoot(QSGTransformNode* transformRoot)
{
    if (transformRoot == nullptr) {
        return nullptr;
    }
    QSGNode* contentRoot = transformRoot->firstChild();
    if (contentRoot == nullptr) {
        contentRoot = new QSGNode();
        transformRoot->appendChildNode(contentRoot);
    }
    return contentRoot;
}

}  // namespace

QSGNode* TimelineQuickGridLinesLayer::updateNode(
    QSGNode* oldNode,
    const miacode::timeline::TimelineSceneState& state,
    QQuickWindow* window) const
{
    const qreal devicePixelRatio = window != nullptr
        ? qMax<qreal>(1.0, window->effectiveDevicePixelRatio()) : 1.0;
    auto* root = dynamic_cast<TimelineQuickGridLinesRootNode*>(oldNode);
    if (root == nullptr) {
        delete oldNode;
        root = new TimelineQuickGridLinesRootNode();
    }

    QSGClipNode* clipRoot = ensureClipRoot(root);
    QSGTransformNode* transformRoot = ensureTransformRoot(clipRoot);
    QSGNode* contentRoot = ensureContentRoot(transformRoot);

    // Clip to the timeline content rect (excludes the lane-number sidebar
    // and the header band). Mirrors what TimelineQuickHeaderLayer's
    // gridClipRoot used to do.
    const QRectF timelineClipRect(
        state.timelineLeft,
        state.timelineTop,
        qMax(0, state.viewportSize.width() - state.timelineLeft),
        state.timelineHeight);
    if (clipRoot != nullptr) {
        clipRoot->setClipRect(timelineClipRect);
    }

    // Playback follow produces a fractional scroll value every presented frame. Grid,
    // waveform and notes must consume that same value or their relative positions oscillate.
    QMatrix4x4 transform;
    transform.translate(-static_cast<float>(state.horizontalScrollValue), 0.0f);
    if (transformRoot != nullptr) {
        transformRoot->setMatrix(transform);
    }

    const bool appearanceChanged = root->appearanceRevision != state.appearanceRevision;
    if (appearanceChanged
        || root->layoutRevision != state.layoutRevision
        || root->gridRevision != state.gridRevision
        || !qFuzzyCompare(root->devicePixelRatio, devicePixelRatio)) {
        clearChildren(contentRoot);
        if (QSGGeometryNode* lines = buildGridLinesNode(state.gridLines, devicePixelRatio)) {
            contentRoot->appendChildNode(lines);
        }
        root->gridRevision = state.gridRevision;
        root->devicePixelRatio = devicePixelRatio;
    }
    root->layoutRevision = state.layoutRevision;
    root->appearanceRevision = state.appearanceRevision;
    return root;
}
