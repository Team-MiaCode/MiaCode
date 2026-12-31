#pragma once

#include <QHash>
#include <QImage>
#include <QPixmap>
#include <QSize>
#include <QString>

namespace miacode::timeline {

struct NoteAssets {
    QHash<QString, QPixmap> noteIcons;
    QHash<QString, int> noteIconBasePixelSizes;
};

struct NoteMetrics {
    QSize sourceSize;
    int basePixelSize = 14;

    QSize targetSize(qreal scale) const;
};

QHash<QString, NoteMetrics> loadTimelineNoteMetrics(const QString& skinDirectory = QString());

struct HoldImages {
    QPixmap leftCap;
    QPixmap rightCap;
    QImage bodySlice;
};

NoteAssets loadTimelineNoteAssets(const QString& skinDirectory = QString());
int transformedPixmapScalePermille(qreal scale);
int transformedPixmapRotationTenths(qreal rotationDegrees);
QString transformedPixmapCacheKey(const QString& type, qreal scale, qreal rotationDegrees, bool mirrorX);
QString transformedPixmapCacheKey(const QString& type, const QSize& targetSize, qreal rotationDegrees, bool mirrorX);
QString holdPixmapCacheKey(const QString& type, qreal scale);
int noteIconBasePixelSizeForType(
    const NoteAssets& assets,
    const QString& type,
    int fallbackPixelSize = 14);
QSize targetSizeForNoteType(
    const NoteAssets& assets,
    const QString& type,
    qreal scale = 1.0,
    int fallbackPixelSize = 14);
QPixmap transformNotePixmapToTargetSize(
    const NoteAssets& assets,
    const QString& type,
    const QSize& targetSize,
    qreal rotationDegrees = 0.0,
    bool mirrorX = false);
QPixmap transformNotePixmap(
    const NoteAssets& assets,
    const QString& type,
    qreal scale = 1.0,
    qreal rotationDegrees = 0.0,
    bool mirrorX = false,
    int fallbackPixelSize = 14);
qreal holdScaleForBaseIconScale(
    const NoteAssets& assets,
    const QString& type,
    qreal baseIconScale,
    int fallbackPixelSize = 14);
HoldImages buildHoldPixmapParts(
    const NoteAssets& assets,
    const QString& type,
    qreal scale,
    int fallbackPixelSize = 14);
HoldImages buildHoldPixmapPartsForTargetSize(
    const NoteAssets& assets,
    const QString& type,
    const QSize& targetSize,
    int fallbackPixelSize = 14);

}  // namespace miacode::timeline
