#pragma once

#include <QColor>
#include <QFont>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QVector>

namespace miacode::timeline {

struct Layout {
    QSize viewportSize;
    int timelineLeft = 0;
    int timelineTop = 0;
    qreal timelineHeight = 0.0;
    qreal laneHeight = 0.0;
    int laneCount = 0;
    int leadingCenteringPadding = 0;
    int trailingCenteringPadding = 0;
    int contentWidth = 0;
    double displayStartSeconds = 0.0;
    double displayEndSeconds = 0.0;
    double pixelsPerSecond = 0.0;
    double contentScale = 1.0;
    double maxNavigableSecond = 0.0;
};

enum class GlyphShape {
    Circle,
    Diamond,
    RoundedRect,
};

struct Rect {
    QRectF rect;
    QColor color;
};

struct Line {
    QPointF start;
    QPointF end;
    QColor color;
    qreal width = 1.0;
};

struct Triangle {
    QPointF a;
    QPointF b;
    QPointF c;
    QColor color;
};

struct TextLabel {
    QString text;
    QPointF topLeft;
    QFont font;
    QColor color;
    QSizeF logicalSize;
};

struct Glyph {
    QRectF rect;
    GlyphShape shape = GlyphShape::Circle;
    QColor fillColor;
    QColor strokeColor;
    qreal strokeWidth = 0.0;
    qreal radius = 0.0;
    quint64 locationId = 0;
    QString tooltipText;
};

struct MarkerPlacement {
    double second = 0.0;
    bool useTriggerSecond = false;
    QString tooltipText;
};

inline bool operator==(
    const MarkerPlacement& left,
    const MarkerPlacement& right)
{
    return qFuzzyCompare(left.second + 1.0, right.second + 1.0)
        && left.useTriggerSecond == right.useTriggerSecond
        && left.tooltipText == right.tooltipText;
}

struct Sprite {
    QPointF center;
    QString spriteType;
    qreal scale = 1.0;
    qreal rotationDegrees = 0.0;
    bool mirrorX = false;
};

struct HoldSpan {
    int startX = 0;
    int endX = 0;
    qreal rowTop = 0.0;
    qreal laneHeight = 0.0;
    QString spriteType;
    qreal baseIconScale = 1.0;
    QColor fallbackColor;
    qreal fallbackWidth = 1.0;
};

struct Scene {
    QSize viewportSize;
    int timelineLeft = 0;
    int timelineTop = 0;
    qreal timelineHeight = 0.0;
    qreal laneHeight = 0.0;
    int laneCount = 0;
    // Sub-pixel — see BuildRequest::horizontalScrollValue.
    double horizontalScrollValue = 0.0;
    int headerLeftLimit = 0;
    int headerRightLimit = 0;
    int headerMarkerLeftLimit = 0;
    int headerMarkerRightLimit = 0;
    int leadingCenteringPadding = 0;
    int trailingCenteringPadding = 0;
    int contentWidth = 0;
    double displayStartSeconds = 0.0;
    double displayEndSeconds = 0.0;
    double visibleStartSecond = 0.0;
    double visibleEndSecond = 0.0;
    double pixelsPerSecond = 0.0;
    double contentScale = 1.0;
    double maxNavigableSecond = 0.0;
    int page = 0;
    quint64 appearanceRevision = 0;
    quint64 layoutRevision = 0;
    quint64 gridRevision = 0;
    quint64 waveformRevision = 0;
    quint64 headerRevision = 0;
    quint64 notesRevision = 0;
    quint64 overlayRevision = 0;
    quint64 overlayDynamicRevision = 0;
    QString skinDirectory;
    QVector<Rect> baseBackgroundRects;
    QVector<Rect> laneOverlayRects;
    QVector<Rect> waveformBars;
    QVector<Line> gridLines;
    QVector<Rect> frameRects;
    QVector<Line> frameLines;
    QVector<TextLabel> laneLabels;
    QVector<TextLabel> headerLabels;
    QVector<Triangle> headerMarkers;
    QVector<Rect> fireworkBands;
    QVector<Sprite> trackSprites;
    QVector<HoldSpan> holdSpans;
    QVector<Line> touchHoldLines;
    QVector<Sprite> noteSprites;
    QVector<Glyph> muriDots;
    bool hasEntryMarker = false;
    Triangle entryMarker;
    bool hasCursorMarker = false;
    Triangle cursorMarker;
    bool hasCursorLine = false;
    Line cursorLine;
    bool hasPlayheadLine = false;
    Line playheadLine;
    bool hasDragCenterLine = false;
    Line dragCenterLine;

};

}  // namespace miacode::timeline
