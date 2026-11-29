#include "timeline/quick/TimelineQuickWaveformLayer.h"

#include <QHash>
#include <QImage>
#include <QMatrix4x4>
#include <QPainter>
#include <QPainterPath>
#include <QQuickWindow>
#include <QSGClipNode>
#include <QSGNode>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QSGTransformNode>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

struct WaveformEnvelopeSample {
    qreal x = 0.0;
    qreal top = 0.0;
    qreal bottom = 0.0;
    bool valid = false;
};

QVector<WaveformEnvelopeSample> waveformEnvelopeSamples(
    const miacode::timeline::TimelineSceneState& state)
{
    if (state.waveformBars.isEmpty()) {
        return {};
    }

    qreal firstX = state.waveformBars.constFirst().rect.left();
    qreal lastX = state.waveformBars.constFirst().rect.right();
    for (const auto& bar : state.waveformBars) {
        firstX = qMin(firstX, bar.rect.left());
        lastX = qMax(lastX, bar.rect.right());
    }

    const qint64 firstPixel = static_cast<qint64>(std::floor(firstX));
    const qint64 lastPixel = static_cast<qint64>(std::ceil(lastX)) - 1;
    const qint64 sampleCount = lastPixel - firstPixel + 1;
    if (sampleCount <= 0 || sampleCount > std::numeric_limits<int>::max()) {
        return {};
    }

    const qreal centerY = state.timelineTop + state.timelineHeight * 0.5;
    // Content-space columns keep the envelope stable across scroll-cache rebuilds.
    QVector<WaveformEnvelopeSample> samples(static_cast<int>(sampleCount));
    for (qsizetype index = 0; index < samples.size(); ++index) {
        samples[index].x = static_cast<qreal>(firstPixel + index) + 0.5;
        samples[index].top = centerY;
        samples[index].bottom = centerY;
    }

    for (const auto& bar : state.waveformBars) {
        const qint64 barFirstPixel = static_cast<qint64>(std::floor(bar.rect.left()));
        const qint64 barLastPixel = static_cast<qint64>(std::ceil(bar.rect.right())) - 1;
        const int begin = static_cast<int>(qMax<qint64>(0, barFirstPixel - firstPixel));
        const int end = static_cast<int>(qMin<qint64>(sampleCount - 1, barLastPixel - firstPixel));
        for (int index = begin; index <= end; ++index) {
            auto& sample = samples[index];
            if (sample.valid) {
                sample.top = qMin(sample.top, bar.rect.top());
                sample.bottom = qMax(sample.bottom, bar.rect.bottom());
            } else {
                sample.top = bar.rect.top();
                sample.bottom = bar.rect.bottom();
                sample.valid = true;
            }
        }
    }

    if (samples.size() == 1) {
        auto duplicate = samples.constFirst();
        samples[0].x -= 0.5;
        duplicate.x += 0.5;
        samples.append(duplicate);
    }
    return samples;
}

struct WaveformTileNode : QSGSimpleTextureNode {
    qint64 tileIndex = 0;
    qreal devicePixelRatio = 0.0;
    qreal topPixel = 0.0;
    QSize textureSize;
    QColor color;
    QVector<WaveformEnvelopeSample> samples;
};

void clearChildren(QSGNode* node);

void updateWaveformTiles(
    QSGNode* parent,
    const miacode::timeline::TimelineSceneState& state,
    QQuickWindow* window,
    qreal devicePixelRatio)
{
    if (window == nullptr || state.timelineHeight <= 0.0) {
        clearChildren(parent);
        return;
    }
    const auto samples = waveformEnvelopeSamples(state);
    if (samples.isEmpty()) {
        clearChildren(parent);
        return;
    }

    QHash<qint64, WaveformTileNode*> oldTiles;
    for (QSGNode* child = parent->firstChild(); child != nullptr; child = child->nextSibling()) {
        auto* tile = static_cast<WaveformTileNode*>(child);
        oldTiles.insert(tile->tileIndex, tile);
    }

    constexpr int tileWidth = 256;
    constexpr int guardPixels = 2;
    constexpr int supersampling = 4;
    const qint64 firstTile = static_cast<qint64>(
        std::floor(samples.constFirst().x * devicePixelRatio / tileWidth));
    const qint64 lastTile = static_cast<qint64>(
        std::floor(samples.constLast().x * devicePixelRatio / tileWidth));
    const qreal topPixel = std::floor(state.timelineTop * devicePixelRatio);
    const int heightPixels = static_cast<int>(
        std::ceil((state.timelineTop + state.timelineHeight) * devicePixelRatio) - topPixel);
    const QSize textureSize(tileWidth + guardPixels * 2, heightPixels + guardPixels * 2);
    const qreal imageTop = (topPixel - guardPixels) / devicePixelRatio;
    const QColor color = state.waveformBars.constFirst().color;

    for (qint64 tile = firstTile; tile <= lastTile; ++tile) {
        const qreal leftPixel = static_cast<qreal>(tile * tileWidth);
        const qreal imageLeft = (leftPixel - guardPixels) / devicePixelRatio;
        const qreal imageRight = (leftPixel + tileWidth + guardPixels) / devicePixelRatio;
        auto begin = std::lower_bound(samples.cbegin(), samples.cend(), imageLeft,
            [](const auto& sample, qreal x) { return sample.x < x; });
        auto end = std::upper_bound(samples.cbegin(), samples.cend(), imageRight,
            [](qreal x, const auto& sample) { return x < sample.x; });
        // Include crossing segments and the filter footprint on both tile edges.
        if (begin != samples.cbegin()) --begin;
        if (end != samples.cend()) ++end;
        if (begin == end || !std::any_of(begin, end, [](const auto& sample) { return sample.valid; })) {
            continue;
        }

        WaveformTileNode* oldTile = oldTiles.take(tile);
        const bool sameSamples = oldTile != nullptr
            && std::equal(begin, end, oldTile->samples.cbegin(), oldTile->samples.cend(),
                [](const auto& left, const auto& right) {
                    return left.x == right.x && left.top == right.top
                        && left.bottom == right.bottom && left.valid == right.valid;
                });
        if (sameSamples && oldTile->color == color && oldTile->textureSize == textureSize
            && oldTile->topPixel == topPixel
            && oldTile->devicePixelRatio == devicePixelRatio) {
            continue;
        }
        if (oldTile != nullptr) {
            parent->removeChildNode(oldTile);
            delete oldTile;
        }

        QPainterPath silhouette;
        silhouette.moveTo(begin->x - imageLeft, begin->top - imageTop);
        for (auto sample = begin + 1; sample != end; ++sample) {
            silhouette.lineTo(sample->x - imageLeft, sample->top - imageTop);
        }
        auto sample = end;
        do {
            --sample;
            silhouette.lineTo(sample->x - imageLeft, sample->bottom - imageTop);
        } while (sample != begin);
        silhouette.closeSubpath();

        // Area coverage in both axes handles steep spikes as well as shallow edges.
        // Rasterize only when the content cache changes; scrolling moves filtered textures.
        QImage coverage(textureSize * supersampling, QImage::Format_ARGB32_Premultiplied);
        coverage.fill(Qt::transparent);
        {
            QPainter painter(&coverage);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.scale(devicePixelRatio * supersampling, devicePixelRatio * supersampling);
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawPath(silhouette);
        }
        const QImage image = coverage.scaled(textureSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QSGTexture* texture = window->createTextureFromImage(image);
        if (texture == nullptr) {
            continue;
        }
        auto* node = new WaveformTileNode();
        node->tileIndex = tile;
        node->devicePixelRatio = devicePixelRatio;
        node->topPixel = topPixel;
        node->textureSize = textureSize;
        node->color = color;
        node->samples.reserve(end - begin);
        for (auto sample = begin; sample != end; ++sample) {
            node->samples.append(*sample);
        }
        node->setTexture(texture);
        node->setOwnsTexture(true);
        node->setFiltering(QSGTexture::Linear);
        node->setRect(QRectF(leftPixel / devicePixelRatio, topPixel / devicePixelRatio,
            tileWidth / devicePixelRatio, heightPixels / devicePixelRatio));
        // The gutter supplies identical neighboring texels across tile boundaries.
        node->setSourceRect(QRectF(guardPixels, guardPixels, tileWidth, heightPixels));
        parent->appendChildNode(node);
    }
    for (auto* tile : std::as_const(oldTiles)) {
        parent->removeChildNode(tile);
        delete tile;
    }
}

struct TimelineQuickWaveformRootNode : public QSGNode {
    quint64 revision = 0;
    quint64 layoutRevision = 0;
    quint64 appearanceRevision = 0;
    qreal devicePixelRatio = 0.0;
};

QSGClipNode* ensureClipRoot(TimelineQuickWaveformRootNode* root)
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

}  // namespace

QSGNode* TimelineQuickWaveformLayer::updateNode(
    QSGNode* oldNode,
    const miacode::timeline::TimelineSceneState& state,
    QQuickWindow* window) const
{
    auto* root = dynamic_cast<TimelineQuickWaveformRootNode*>(oldNode);
    if (root == nullptr) {
        delete oldNode;
        root = new TimelineQuickWaveformRootNode();
    }
    QSGClipNode* clipRoot = ensureClipRoot(root);
    QSGTransformNode* transformRoot = ensureTransformRoot(clipRoot);
    QSGNode* contentRoot = ensureContentRoot(transformRoot);
    const qreal devicePixelRatio = window != nullptr
        ? qMax<qreal>(1.0, window->effectiveDevicePixelRatio()) : 1.0;
    if (clipRoot != nullptr) {
        clipRoot->setClipRect(QRectF(
            state.timelineLeft,
            state.timelineTop,
            qMax(0, state.viewportSize.width() - state.timelineLeft),
            state.timelineHeight));
    }
    if (transformRoot != nullptr) {
        QMatrix4x4 matrix;
        // Keep the envelope on the same exact sub-pixel scroll as notes and grid lines.
        matrix.translate(-static_cast<float>(state.horizontalScrollValue), 0.0f);
        transformRoot->setMatrix(matrix);
    }
    if (root->revision == state.waveformRevision
        && root->layoutRevision == state.layoutRevision
        && root->appearanceRevision == state.appearanceRevision
        && qFuzzyCompare(root->devicePixelRatio, devicePixelRatio)) {
        return root;
    }
    updateWaveformTiles(contentRoot, state, window, devicePixelRatio);
    root->revision = state.waveformRevision;
    root->layoutRevision = state.layoutRevision;
    root->appearanceRevision = state.appearanceRevision;
    root->devicePixelRatio = devicePixelRatio;
    return root;
}
