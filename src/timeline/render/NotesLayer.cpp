#include "timeline/render/NotesLayer.h"

#include <QHash>
#include <QMatrix4x4>
#include <QQuickWindow>
#include <QSGClipNode>
#include <QSGNode>
#include <QSGOpacityNode>
#include <QSGTransformNode>

#include <utility>

#include "timeline/render/Batches.h"
#include "timeline/render/TextureCache.h"

#include "timeline/render/Nodes.h"

namespace miacode::timeline::render {


namespace {

struct RootNode : public QSGNode {
    int page = -1;
    quint64 revision = 0;
    quint64 layoutRevision = 0;
    quint64 appearanceRevision = 0;
};

void rebuildNoteSlots(RootNode* root)
{
    if (root == nullptr) {
        return;
    }
    nodes::clear(root);
    auto* clipRoot = new QSGClipNode();
    clipRoot->setIsRectangular(true);
    auto* transformRoot = new QSGTransformNode();
    transformRoot->appendChildNode(new QSGNode());
    clipRoot->appendChildNode(transformRoot);
    root->appendChildNode(clipRoot);
}

QSGClipNode* clipRootFor(RootNode* root)
{
    return root != nullptr ? dynamic_cast<QSGClipNode*>(root->firstChild()) : nullptr;
}

QSGTransformNode* transformRootFor(QSGClipNode* clipRoot)
{
    return clipRoot != nullptr ? dynamic_cast<QSGTransformNode*>(clipRoot->firstChild()) : nullptr;
}

QSGNode* contentRootFor(QSGTransformNode* transformRoot)
{
    return transformRoot != nullptr ? transformRoot->firstChild() : nullptr;
}

// Physical-pixel snap (Phase 4d-fix4). At fractional DPR (1.25 / 1.5 / 1.75)
// integer-logical centres still produce non-integer physical-pixel
// corners, which the GPU rasteriser bilinear-smears. Snapping the
// CENTRE to the physical-pixel grid keeps texel→pixel mapping 1:1.
inline qreal snapToPhysicalPixel(qreal v, qreal dpr)
{
    return qRound(v * dpr) / dpr;
}

QRectF centeredSpriteRect(const QPointF& center, const QSizeF& size, qreal dpr)
{
    if (!size.isValid()) {
        return QRectF();
    }
    const qreal cx = snapToPhysicalPixel(center.x(), dpr);
    const qreal cy = snapToPhysicalPixel(center.y(), dpr);
    return QRectF(
        cx - (size.width() / 2.0),
        cy - (size.height() / 2.0),
        size.width(),
        size.height());
}

// Hold span emit — feeds a sprite-batch builder so that all hold caps
// across all hold spans (sharing texture) coalesce into one draw call.
// In the legacy per-sprite path each hold produced 3 QSGSimpleTextureNode
// children; with batching, N adjacent same-(spriteType, holdScale) holds
// collapse to ~3 nodes total (one per cap/body texture).
void appendHoldSpanBatched(
    QSGNode* fallbackParent,
    SpriteBatch& batch,
    const miacode::timeline::HoldSpan& holdSpan,
    TextureCache* textures,
    qreal dpr)
{
    if (textures == nullptr) {
        return;
    }

    const qreal holdScale = textures->holdScaleForBaseIconScale(
        holdSpan.spriteType, holdSpan.baseIconScale);
    const HoldTextures parts =
        textures->holdTextureParts(holdSpan.spriteType, holdScale);
    if (parts.isValid()) {
        const qreal capY = holdSpan.rowTop
            + ((holdSpan.laneHeight - parts.leftCap.logicalSize.height()) / 2.0);
        const qreal leftCapX = holdSpan.startX - parts.leftCap.logicalSize.width();
        const qreal rightCapX = holdSpan.endX;
        const qreal bodyStartX = leftCapX + parts.leftCap.logicalSize.width();
        const qreal bodyWidth = qMax<qreal>(0.0, rightCapX - bodyStartX);

        // The shared atlas keeps body-before-cap order in one texture batch.
        if (bodyWidth > 0.0) {
            batch.appendQuad(
                parts.bodySlice.texture,
                QRectF(bodyStartX,
                       snapToPhysicalPixel(capY, dpr),
                       bodyWidth,
                       parts.bodySlice.logicalSize.height()), parts.bodySlice.uvRect);
        }
        batch.appendQuad(
            parts.leftCap.texture,
            QRectF(leftCapX,
                   snapToPhysicalPixel(capY, dpr),
                   parts.leftCap.logicalSize.width(),
                   parts.leftCap.logicalSize.height()), parts.leftCap.uvRect);
        batch.appendQuad(
            parts.rightCap.texture,
            QRectF(rightCapX,
                   snapToPhysicalPixel(capY, dpr),
                   parts.rightCap.logicalSize.width(),
                   parts.rightCap.logicalSize.height()), parts.rightCap.uvRect);
        return;
    }

    // Fallback path — assets missing. Flush any pending sprite batch
    // first so the line node retains correct z-order, then add a line
    // and the start/end markers via the (still single-node) line code
    // path. Volume here is rare enough that batching isn't worth the
    // extra code complexity.
    batch.flush();
    fallbackParent->appendChildNode(lineNode(miacode::timeline::Line{
        QPointF(holdSpan.startX, holdSpan.rowTop + (holdSpan.laneHeight / 2.0)),
        QPointF(holdSpan.endX, holdSpan.rowTop + (holdSpan.laneHeight / 2.0)),
        holdSpan.fallbackColor,
        holdSpan.fallbackWidth,
    }));
    const QSize targetSize = textures->noteTargetSize(holdSpan.spriteType, holdScale);
    if (!targetSize.isValid()) {
        return;
    }
    if (QSGTexture* texture = textures->noteTexture(holdSpan.spriteType, targetSize);
        texture != nullptr) {
        const qreal iconY = holdSpan.rowTop + ((holdSpan.laneHeight - targetSize.height()) / 2.0);
        batch.appendQuad(
            texture,
            QRectF(
                holdSpan.startX - (targetSize.width() / 2.0),
                snapToPhysicalPixel(iconY, dpr),
                targetSize.width(),
                targetSize.height()));
        batch.appendQuad(
            texture,
            QRectF(
                holdSpan.endX - (targetSize.width() / 2.0),
                snapToPhysicalPixel(iconY, dpr),
                targetSize.width(),
                targetSize.height()));
    }
}

}  // namespace

QSGNode* NotesLayer::updateNode(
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
    if (clipRootFor(root) == nullptr || transformRootFor(clipRootFor(root)) == nullptr
        || contentRootFor(transformRootFor(clipRootFor(root))) == nullptr) {
        rebuildNoteSlots(root);
    }
    QSGClipNode* clipRoot = clipRootFor(root);
    QSGTransformNode* transformRoot = transformRootFor(clipRoot);
    QSGNode* bodyRoot = contentRootFor(transformRoot);
    if (clipRoot != nullptr) {
        clipRoot->setClipRect(QRectF(
            state.timelineLeft,
            state.timelineTop,
            qMax(0, state.viewportSize.width() - state.timelineLeft),
            state.timelineHeight));
    }
    if (transformRoot != nullptr) {
        QMatrix4x4 matrix;
        matrix.translate(-static_cast<float>(state.horizontalScrollValue), 0.0f);
        transformRoot->setMatrix(matrix);
    }
    if (root->page == state.page
        && root->revision == state.notesRevision
        && root->layoutRevision == state.layoutRevision
        && root->appearanceRevision == state.appearanceRevision) {
        return root;
    }
    // Keep sprite batching, but do not recycle QSGGeometry objects.
    // The pool saved only a small object allocation while crossing an
    // unsafe Qt Scene Graph lifetime boundary during rapid timeline
    // scroll/seek rebuilds. Fresh geometry per batch keeps the large
    // performance win from batching without reusing renderer-tracked
    // geometry storage.
    nodes::clear(bodyRoot);

    // DPR for physical-pixel snap. QQuickWindow returns 0 before exposed,
    // in which case fall back to 1.0 (no snapping).
    const qreal dpr = (window != nullptr
                       && window->effectiveDevicePixelRatio() > 0.0)
        ? window->effectiveDevicePixelRatio()
        : 1.0;

    if (!state.fireworkBands.isEmpty()) {
        // Each palette color occupies its own horizontal stripe within a lane.
        // Grouping matching colors retains source-over for overlapping bands
        // while sharing one opacity root across the complete firework layer.
        QHash<QRgb, QVector<const miacode::timeline::Rect*>> groups;
        QVector<QRgb> order;
        for (const auto& rect : state.fireworkBands) {
            const QRgb color = rect.color.rgba();
            if (!groups.contains(color)) order.append(color);
            groups[color].append(&rect);
        }
        auto* opacity = new QSGOpacityNode();
        opacity->setOpacity(0.55f);
        bodyRoot->appendChildNode(opacity);
        ColorBatch batch(opacity);
        for (QRgb color : order) {
            for (const auto* rect : std::as_const(groups[color])) batch.appendRect(rect->color, rect->rect);
        }
        batch.flush();
    }

    // Preserve source-over order for overlapping tracks and dense note heads.
    // Consecutive sprites sharing a texture still form one geometry batch.
    if (textures != nullptr) {
        // Tracks retain their chart paint order.
        {
            SpriteBatch trackBatch(bodyRoot);
            for (const auto& sprite : state.trackSprites) {
                const QSize targetSize = textures->noteTargetSize(sprite.spriteType, sprite.scale);
                if (!targetSize.isValid()) continue;
                QSGTexture* tex = textures->noteTexture(
                    sprite.spriteType, targetSize, 0.0, sprite.mirrorX);
                if (tex == nullptr) continue;
                // Rotate the original quad around its exact path position.
                const QRectF rect(sprite.center.x() - targetSize.width() * 0.5,
                                  sprite.center.y() - targetSize.height() * 0.5,
                                  targetSize.width(), targetSize.height());
                trackBatch.appendQuad(tex, rect, QRectF(0, 0, 1, 1), sprite.rotationDegrees);
            }
            trackBatch.flush();
        }

        // Phase 2: hold spans retain body-before-cap order at the seams.
        {
            SpriteBatch holdBatch(bodyRoot);
            for (const auto& holdSpan : state.holdSpans) {
                appendHoldSpanBatched(bodyRoot, holdBatch, holdSpan, textures, dpr);
            }
            holdBatch.flush();
        }

        // Phase 3: touch-hold lines (between holds and notes z-wise).
        for (const auto& line : state.touchHoldLines) {
            bodyRoot->appendChildNode(lineNode(line));
        }

        // Note heads retain their chart paint order.
        {
            SpriteBatch noteBatch(bodyRoot);
            for (const auto& sprite : state.noteSprites) {
                const QSize targetSize = textures->noteTargetSize(sprite.spriteType, sprite.scale);
                if (!targetSize.isValid()) continue;
                QSGTexture* tex = textures->noteTexture(
                    sprite.spriteType, targetSize, 0.0, sprite.mirrorX);
                if (tex == nullptr) continue;
                noteBatch.appendQuad(tex, centeredSpriteRect(sprite.center, targetSize, dpr),
                                     QRectF(0, 0, 1, 1), sprite.rotationDegrees);
            }
            noteBatch.flush();
        }
    } else {
        // No texture cache — still need to emit lines so empty-but-
        // not-failing layouts look right.
        for (const auto& line : state.touchHoldLines) {
            bodyRoot->appendChildNode(lineNode(line));
        }
    }

    root->revision = state.notesRevision;
    root->page = state.page;
    root->layoutRevision = state.layoutRevision;
    root->appearanceRevision = state.appearanceRevision;
    return root;
}

}  // namespace miacode::timeline::render
