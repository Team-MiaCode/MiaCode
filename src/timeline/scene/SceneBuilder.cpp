#include "timeline/scene/SceneBuilder.h"

#include <QFontMetrics>
#include <QDir>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

#include "core/chart/document/SimaiTimingMetadata.h"
#include "core/video/PreviewSkinConfig.h"
#include "timeline/scene/Theme.h"
#include "timeline/scene/NoteAssets.h"

namespace {

using miacode::timeline::BuildRequest;
using miacode::timeline::Glyph;
using miacode::timeline::GlyphShape;
using miacode::timeline::Layout;
using miacode::timeline::Line;
using miacode::timeline::Rect;
using miacode::timeline::Scene;
using miacode::timeline::Sprite;
using miacode::timeline::TextLabel;
using miacode::timeline::Triangle;
using miacode::timeline::ThemeColors;

constexpr int kPlayableLaneCount = 8;
constexpr int kLaneCount = kPlayableLaneCount + 1;
constexpr int kHeaderHeight = 24;
constexpr int kLaneHeight = 20;
constexpr double kMinimumContentScale = 0.25;
constexpr double kMinimumTextScale = 0.5;
constexpr int kTimelineLeftMargin = 32;
constexpr int kTimelineRightPadding = 24;
constexpr int kTimelineHeaderLineLabelMinSpacingPx = 22;
constexpr int kTimelineHeaderMultiDigitLabelSideGapPx = 2;
constexpr qreal kTimelineTopMarkerTipOffsetPx = 1.0;
constexpr qreal kTimelinePlaybackEntryMarkerHalfWidthPx = 6.0;
constexpr qreal kTimelinePlaybackEntryMarkerHeightPx = 8.0;
constexpr qreal kTimelineTopMarkerHalfWidthPerHeight =
    kTimelinePlaybackEntryMarkerHalfWidthPx / kTimelinePlaybackEntryMarkerHeightPx;
constexpr qreal kTimelineHeaderAnchorMarkerLegacyWidthFactor = 0.85;
constexpr qreal kTimelineHeaderAnchorMarkerLegacyHeightFactor = 0.7;
constexpr int kTimelineHeaderAnchorMarkerTextGapPx = 0;
constexpr int kNoteSize = 14;
constexpr int kTimelineMaxRenderedSubdivisionBeats = 32;
constexpr int kMaxTrackStepsPerPage = 65536;
constexpr double kTimelineDisplayLeadInSeconds = 0.5;
constexpr double kTimelineHeaderLineAnchorToleranceSeconds = 1e-6;
constexpr double kTimelineGridLineMergeToleranceSeconds = 1e-6;
// Bar lines + secondary-strong subdivision lines share this thickness so
// they read as the same hierarchy tier (color sets them apart).
constexpr qreal kTimelineBeatLineWidth = 1.5;
// Regular within-measure timeline lines (quarter notes for x/4, eighth
// notes for x/8) — thinner than bar lines, thicker is reserved.
constexpr qreal kTimelineSubdivisionLineWidth = 1.0;
constexpr qreal kTimelineHoldThicknessRelativeToTap =
    static_cast<qreal>(miacode::preview_skin::kHoldWidthRelativeToTap);
constexpr qreal kTimelineTextHorizontalPadding = 2.0;
constexpr qreal kTimelineTextVerticalPadding = 1.0;

struct HeaderLineLabel {
    int lineNumber = 1;
    double second = 0.0;
    int screenX = 0;
};

QString laneLabelForIndex(int laneIndex)
{
    if (laneIndex >= 0 && laneIndex < kPlayableLaneCount) {
        return QString::number(laneIndex + 1);
    }
    return QString();
}

const QHash<QString, miacode::timeline::NoteMetrics>& fallbackSceneNoteMetrics()
{
    static const auto metrics = miacode::timeline::loadTimelineNoteMetrics();
    return metrics;
}

const QHash<QString, miacode::timeline::NoteMetrics>& sceneNoteMetrics(const QString& normalized)
{
    if (normalized.isEmpty()) {
        return fallbackSceneNoteMetrics();
    }

    thread_local QString cachedSkinDirectory;
    thread_local QHash<QString, miacode::timeline::NoteMetrics> cachedMetrics;
    if (cachedSkinDirectory != normalized) {
        cachedSkinDirectory = normalized;
        cachedMetrics = miacode::timeline::loadTimelineNoteMetrics(normalized);
    }
    return cachedMetrics.isEmpty() ? fallbackSceneNoteMetrics() : cachedMetrics;
}

QFont timelineHeaderLabelFont(const QFont& sourceFont)
{
    QFont font(sourceFont);
    font.setPixelSize(11);
    return font;
}

// Note assets and markers scale with the grid, up to their native size.
double normalizedContentScale(double scale)
{
    return qBound(kMinimumContentScale, scale, 1.0);
}

QFont timelineLaneLabelFont(const QFont& sourceFont, double contentScale)
{
    QFont font(sourceFont);
    font.setPointSizeF(11.0 * qMax(kMinimumTextScale, normalizedContentScale(contentScale)));
    return font;
}

// Raw, uncapped scale used ONLY for the note grid (lane height / timeline height), so the
// grid keeps growing past 100% while everything above stays capped. kMaxContentScale is a
// safety bound mirroring kBottomTabsContentScaleMax (MainWindow.WindowShell.cpp).
constexpr double kMaxContentScale = 4.0;

double gridContentScale(double scale)
{
    return qBound(kMinimumContentScale, scale, kMaxContentScale);
}

double headerContentScale(double scale)
{
    const double contentScale = qMax(kMinimumTextScale, normalizedContentScale(scale));
    return 0.5 + (contentScale * 0.5);
}

int scaledMetric(int value, double contentScale)
{
    return qMax(1, qRound(static_cast<qreal>(value) * normalizedContentScale(contentScale)));
}

qreal scaledMetric(qreal value, double contentScale)
{
    return value * static_cast<qreal>(normalizedContentScale(contentScale));
}

QSizeF timelineTextLogicalSize(const QFont& font, const QString& text)
{
    const QFontMetricsF metrics(font);
    return QSizeF(
        qMax<qreal>(1.0, qCeil(metrics.horizontalAdvance(text) + (kTimelineTextHorizontalPadding * 2.0))),
        qMax<qreal>(1.0, qCeil(metrics.height() + (kTimelineTextVerticalPadding * 2.0))));
}

double maxNavigableSecond(const BuildRequest& request)
{
    // Geometry follows the source extent; transient cursor positions belong to overlays.
    double maxSecond = qMax(0.0, qMax(request.snapshot.maximumSecond, request.snapshot.durationSeconds));
    if (request.playheadUpperLimitSeconds > 0.0) {
        maxSecond = qMax(maxSecond, request.playheadUpperLimitSeconds);
    }
    if (request.waveformData && request.waveformData->durationSeconds > 0.0) {
        maxSecond = qMax(maxSecond, request.waveformData->durationSeconds);
    }
    return maxSecond;
}

double pixelsPerSecondForZoom(double zoomScale)
{
    return 120.0 * qMax(0.25, zoomScale);
}

int rawSecondToX(double second, double displayStartSeconds, double pixelsPerSecond, int timelineLeft)
{
    const double x = (second - displayStartSeconds) * pixelsPerSecond;
    return timelineLeft + qRound(qBound<double>(
        std::numeric_limits<int>::min(), x, std::numeric_limits<int>::max() - timelineLeft));
}

qreal rawSecondToXExact(double second, double displayStartSeconds, double pixelsPerSecond, int timelineLeft)
{
    return static_cast<qreal>(timelineLeft) + static_cast<qreal>((second - displayStartSeconds) * pixelsPerSecond);
}

int rawContentWidth(double displayStartSeconds, double displayEndSeconds, double pixelsPerSecond, int timelineLeft)
{
    const double timelineSeconds = qMax(0.0, displayEndSeconds - displayStartSeconds);
    const int padding = timelineLeft + kTimelineRightPadding;
    return padding + static_cast<int>(qMin<double>(
        timelineSeconds * pixelsPerSecond, std::numeric_limits<int>::max() - padding));
}

int secondToX(const Layout& metrics, double second)
{
    return rawSecondToX(second, metrics.displayStartSeconds, metrics.pixelsPerSecond,
        metrics.timelineLeft + metrics.leadingCenteringPadding);
}

qreal secondToXExact(const Layout& metrics, double second)
{
    return rawSecondToXExact(second, metrics.displayStartSeconds, metrics.pixelsPerSecond, metrics.timelineLeft)
        + static_cast<qreal>(metrics.leadingCenteringPadding);
}

int secondToX(const Scene& state, double second)
{
    return rawSecondToX(second, state.displayStartSeconds, state.pixelsPerSecond,
        state.timelineLeft + state.leadingCenteringPadding);
}

qreal secondToXExact(const Scene& state, double second)
{
    return rawSecondToXExact(second, state.displayStartSeconds, state.pixelsPerSecond, state.timelineLeft)
        + static_cast<qreal>(state.leadingCenteringPadding);
}

qreal muriMarkerAnchorY(
    const Scene& state,
    const miacode::timeline::model::Line& line,
    const miacode::timeline::model::Note& note,
    double triggerSecond)
{
    const int startLane = qBound(1, note.lane, kPlayableLaneCount);
    const qreal startY = static_cast<qreal>(
        state.timelineTop + (startLane - 1) * state.laneHeight + state.laneHeight / 2);
    if (note.kind != miacode::timeline::model::NoteKind::Slide && note.kind != miacode::timeline::model::NoteKind::Wifi) {
        return startY;
    }

    const double startSecond = miacode::timeline::model::absoluteSecond(line, note.secondOffset);
    const double traceSecond = note.slideTraceSecondOffset >= 0.0
        ? miacode::timeline::model::absoluteSecond(line, note.slideTraceSecondOffset)
        : startSecond;
    const double endSecond = note.endSecondOffset >= 0.0
        ? miacode::timeline::model::absoluteSecond(line, note.endSecondOffset)
        : traceSecond;
    if (!(traceSecond > startSecond && endSecond > traceSecond)) {
        return startY;
    }

    const int endLane = qBound(1, note.endLane, kPlayableLaneCount);
    const qreal endY = static_cast<qreal>(
        state.timelineTop + (endLane - 1) * state.laneHeight + state.laneHeight / 2);
    if (triggerSecond <= traceSecond) {
        return startY;
    }
    if (triggerSecond >= endSecond) {
        return endY;
    }

    const qreal proportion = qBound<qreal>(
        0.0,
        static_cast<qreal>((triggerSecond - traceSecond) / (endSecond - traceSecond)),
        1.0
    );
    return startY + (endY - startY) * proportion;
}

double xToSecond(const Layout& metrics, double horizontalScrollValue, qreal x)
{
    return qMax(
        0.0,
        metrics.displayStartSeconds
            + ((x + horizontalScrollValue - metrics.leadingCenteringPadding - metrics.timelineLeft)
               / metrics.pixelsPerSecond));
}

double xToSecond(const Scene& state, qreal x)
{
    return qMax(
        0.0,
        state.displayStartSeconds
            + ((x + state.horizontalScrollValue - state.leadingCenteringPadding - state.timelineLeft)
               / state.pixelsPerSecond));
}

int preferredRenderedSubdivisionBeats(int sourceSubdivisionBeats)
{
    const int normalizedSource = qMax(1, sourceSubdivisionBeats);
    if (normalizedSource <= kTimelineMaxRenderedSubdivisionBeats) {
        return normalizedSource;
    }
    for (int candidate = kTimelineMaxRenderedSubdivisionBeats; candidate >= 1; --candidate) {
        if ((normalizedSource % candidate) == 0) {
            return candidate;
        }
    }
    return 1;
}

bool shouldPaintTimelineBeatMarker(const miacode::timeline::model::Beat& beat)
{
    const int sourceSubdivisionBeats = qMax(1, beat.subdivisionBeats);
    const int renderedSubdivisionBeats = preferredRenderedSubdivisionBeats(sourceSubdivisionBeats);
    if (renderedSubdivisionBeats >= sourceSubdivisionBeats) {
        return true;
    }
    const int stride = qMax(1, sourceSubdivisionBeats / renderedSubdivisionBeats);
    return (beat.subdivisionIndex % stride) == 0;
}

void appendTrackLine(
    QVector<Line>* lines,
    const QPointF& start,
    const QPointF& end,
    const QColor& color,
    qreal width)
{
    if (lines == nullptr) {
        return;
    }
    lines->append(Line{start, end, color, width});
}

void appendGlyph(
    QVector<Glyph>* glyphs,
    const QRectF& rect,
    GlyphShape shape,
    const QColor& fillColor,
    const QColor& strokeColor = QColor(),
    qreal strokeWidth = 0.0,
    qreal radius = 0.0)
{
    if (glyphs == nullptr) {
        return;
    }
    Glyph glyph;
    glyph.rect = rect;
    glyph.shape = shape;
    glyph.fillColor = fillColor;
    glyph.strokeColor = strokeColor;
    glyph.strokeWidth = strokeWidth;
    glyph.radius = radius;
    glyphs->append(glyph);
}

void appendSprite(
    QVector<Sprite>* sprites,
    const QPointF& center,
    const QString& spriteType,
    qreal scale = 1.0,
    qreal rotationDegrees = 0.0,
    bool mirrorX = false)
{
    if (sprites == nullptr || spriteType.isEmpty()) {
        return;
    }
    Sprite sprite;
    sprite.center = center;
    sprite.spriteType = spriteType;
    sprite.scale = scale;
    sprite.rotationDegrees = rotationDegrees;
    sprite.mirrorX = mirrorX;
    sprites->append(std::move(sprite));
}

Layout buildLayoutMetrics(const BuildRequest& request)
{
    double contentScale = normalizedContentScale(request.contentScale);
    if (request.fitViewportHeight) {
        const double viewportScale =
            static_cast<double>(request.viewportSize.height() - kHeaderHeight)
                / (kLaneCount * kLaneHeight);
        contentScale = qBound(kMinimumContentScale, viewportScale, 1.0);
    }
    Layout metrics;
    metrics.viewportSize = request.viewportSize;
    metrics.timelineLeft = kTimelineLeftMargin;
    metrics.timelineTop = kHeaderHeight;
    if (request.fitViewportHeight) {
        metrics.timelineHeight = qMax<qreal>(
            0.0,
            static_cast<qreal>(request.viewportSize.height() - metrics.timelineTop));
        metrics.laneHeight = metrics.timelineHeight / static_cast<qreal>(kLaneCount);
    } else {
        const double gridScale = gridContentScale(request.contentScale);
        metrics.laneHeight = qMax<qreal>(1.0, static_cast<qreal>(kLaneHeight) * gridScale);
        metrics.timelineHeight = kLaneCount * metrics.laneHeight;
    }
    metrics.laneCount = kLaneCount;
    metrics.pixelsPerSecond = pixelsPerSecondForZoom(request.zoomScale);
    metrics.contentScale = contentScale;
    metrics.maxNavigableSecond = maxNavigableSecond(request);
    metrics.displayStartSeconds =
        qMin(-kTimelineDisplayLeadInSeconds, request.snapshot.minimumSecond - kTimelineDisplayLeadInSeconds);
    metrics.displayEndSeconds = qMax(metrics.displayStartSeconds + 1.0, metrics.maxNavigableSecond + 1.0);
    metrics.leadingCenteringPadding = qMax(
        0,
        (request.viewportSize.width() / 2)
            - rawSecondToX(0.0, metrics.displayStartSeconds, metrics.pixelsPerSecond, metrics.timelineLeft));
    // A very slow tempo and a large time signature can put the trailing
    // measure outside the int scroll range, even for a one-note chart.
    const int width = rawContentWidth(metrics.displayStartSeconds, metrics.displayEndSeconds,
        metrics.pixelsPerSecond, metrics.timelineLeft);
    metrics.trailingCenteringPadding = qMax(
        0,
        rawSecondToX(
            metrics.maxNavigableSecond,
            metrics.displayStartSeconds,
            metrics.pixelsPerSecond,
            metrics.timelineLeft)
            - width + (request.viewportSize.width() / 2));
    metrics.contentWidth = width + qMin(std::numeric_limits<int>::max() - width,
        metrics.leadingCenteringPadding + metrics.trailingCenteringPadding);
    return metrics;
}

void applyLayoutMetrics(Scene* state, const Layout& metrics)
{
    if (state == nullptr) {
        return;
    }
    state->viewportSize = metrics.viewportSize;
    state->timelineLeft = metrics.timelineLeft;
    state->timelineTop = metrics.timelineTop;
    state->timelineHeight = metrics.timelineHeight;
    state->laneHeight = metrics.laneHeight;
    state->laneCount = metrics.laneCount;
    state->leadingCenteringPadding = metrics.leadingCenteringPadding;
    state->trailingCenteringPadding = metrics.trailingCenteringPadding;
    state->contentWidth = metrics.contentWidth;
    state->displayStartSeconds = metrics.displayStartSeconds;
    state->displayEndSeconds = metrics.displayEndSeconds;
    state->pixelsPerSecond = metrics.pixelsPerSecond;
    state->contentScale = metrics.contentScale;
    state->maxNavigableSecond = metrics.maxNavigableSecond;
}

}  // namespace

namespace miacode::timeline {

int SceneBuilder::minimumViewportHeight()
{
    // 轨道支持紧凑高度，轨道编号按文字所需空间决定显示状态。
    return kHeaderHeight + qCeil(kLaneCount * kLaneHeight * kMinimumContentScale);
}

Layout SceneBuilder::layoutMetrics(const BuildRequest& request)
{
    return buildLayoutMetrics(request);
}

int SceneBuilder::maxHorizontalScrollValue(const Layout& metrics)
{
    return qMax(0, metrics.contentWidth - qMax(0, metrics.viewportSize.width()));
}

int SceneBuilder::secondToSceneX(const Layout& metrics, double second)
{
    return ::secondToX(metrics, second);
}

qreal SceneBuilder::secondToSceneXExact(
    const Layout& metrics, double second)
{
    return ::secondToXExact(metrics, second);
}

Scene SceneBuilder::build(const BuildRequest& request)
{
    Scene state;
    const Layout metrics = buildLayoutMetrics(request);
    applyLayoutMetrics(&state, metrics);
    state.horizontalScrollValue = qMax(0.0, request.horizontalScrollValue);
    state.headerLeftLimit = qMax(0, request.headerLeftLimit);
    state.headerRightLimit = request.headerRightLimit > 0 ? request.headerRightLimit : request.viewportSize.width();
    state.headerMarkerLeftLimit = qMax(0, request.headerMarkerLeftLimit);
    state.headerMarkerRightLimit =
        request.headerMarkerRightLimit > 0 ? request.headerMarkerRightLimit : request.viewportSize.width();
    state.visibleStartSecond = xToSecond(state, state.timelineLeft);
    state.visibleEndSecond = xToSecond(state, request.viewportSize.width());
    state.appearanceRevision = request.appearanceRevision;
    state.layoutRevision = request.layoutRevision;
    state.gridRevision = request.gridRevision;
    state.waveformRevision = request.waveformRevision;
    state.headerRevision = request.headerRevision;
    state.notesRevision = request.notesRevision;
    state.overlayRevision = request.overlayRevision;
    state.overlayDynamicRevision = request.overlayDynamicRevision;
    const QString trimmedSkinDirectory = request.skinDirectory.trimmed();
    state.skinDirectory = trimmedSkinDirectory.isEmpty() ? QString() : QDir::cleanPath(trimmedSkinDirectory);

    const qreal headerScrollX = state.horizontalScrollValue;
    const qreal headerSafeLeft = qMax<qreal>(state.timelineLeft, state.headerLeftLimit);
    const qreal headerSafeRight =
        qMin<qreal>(state.viewportSize.width(), qMax<qreal>(headerSafeLeft, state.headerRightLimit));
    const qreal headerMarkerSafeLeft = qMax<qreal>(state.timelineLeft, state.headerMarkerLeftLimit);
    const qreal headerMarkerSafeRight =
        qMin<qreal>(state.viewportSize.width(), qMax<qreal>(headerMarkerSafeLeft, state.headerMarkerRightLimit));
    const qreal headerEmitPadding = qMax<qreal>(0.0, static_cast<qreal>(request.horizontalCullPaddingPx));
    const auto headerSpanFits = [&](qreal sceneCenterX, qreal halfWidth, qreal safeLeft, qreal safeRight) {
        if (safeRight < safeLeft) {
            return false;
        }
        const qreal screenCenterX = sceneCenterX - headerScrollX;
        return screenCenterX - halfWidth >= safeLeft
            && screenCenterX + halfWidth <= safeRight;
    };
    const auto headerMarkerSpanFits = [&](qreal sceneCenterX, qreal halfWidth) {
        return headerSpanFits(sceneCenterX, halfWidth, headerMarkerSafeLeft, headerMarkerSafeRight);
    };
    const auto headerLabelEmitSpanFits = [&](qreal sceneCenterX, qreal halfWidth) {
        return headerSpanFits(
            sceneCenterX,
            halfWidth,
            headerSafeLeft - headerEmitPadding,
            headerSafeRight + headerEmitPadding);
    };
    const auto headerMarkerEmitSpanFits = [&](qreal sceneCenterX, qreal halfWidth) {
        return headerSpanFits(
            sceneCenterX,
            halfWidth,
            headerMarkerSafeLeft - headerEmitPadding,
            headerMarkerSafeRight + headerEmitPadding);
    };

    const ThemeColors theme = timelineThemeColors();
    const QFont laneLabelFont = timelineLaneLabelFont(request.headerLineNumberFont, state.contentScale);
    const QFontMetricsF laneLabelMetrics(laneLabelFont);
    // Shared digit ink keeps every lane label on one baseline grid.
    const QRectF laneLabelInkRect = laneLabelMetrics.tightBoundingRect(QStringLiteral("12345678"));
    const bool showLaneLabels = state.laneHeight >=
        laneLabelInkRect.height() + 2.0 * kTimelineTextVerticalPadding;
    // Surface fills cover the full viewport below the header.
    // Content layers keep their own timeline clips.
    const qreal backgroundHeight = request.viewportSize.height() - state.timelineTop;
    state.baseBackgroundRects.append(Rect{
        QRectF(0.0, 0.0, request.viewportSize.width(), state.timelineTop),
        theme.header,
    });
    state.baseBackgroundRects.append(Rect{
        QRectF(0.0, state.timelineTop, state.timelineLeft, backgroundHeight),
        theme.sidebar,
    });
    state.baseBackgroundRects.append(Rect{
        QRectF(state.timelineLeft, state.timelineTop, request.viewportSize.width() - state.timelineLeft, backgroundHeight),
        theme.base,
    });
    // Outer 1px box (top/left/right/bottom) is omitted: the QML shell already
    // draws pane edges (SplitHandle, StatusBar). Keeping those strokes here
    // stacks two 1px lines at every embed seam.
    state.frameLines.append(Line{
        QPointF(0.0, state.timelineTop - 1.0),
        QPointF(request.viewportSize.width(), state.timelineTop - 1.0),
        theme.border,
        1.0,
    });
    state.frameLines.append(Line{
        QPointF(state.timelineLeft, state.timelineTop - 1.0),
        QPointF(state.timelineLeft, state.timelineTop + state.timelineHeight),
        theme.axis,
        1.0,
    });

    for (int lane = 0; lane < state.laneCount; ++lane) {
        const qreal y = state.timelineTop + lane * state.laneHeight;
        // Match the widget path: waveform is drawn first, then the semi-transparent
        // lane row fills are composited on top to get the final perceived color.
        state.laneOverlayRects.append(Rect{
            QRectF(state.timelineLeft, y, request.viewportSize.width() - state.timelineLeft, state.laneHeight),
            (lane % 2 == 0) ? theme.laneEven : theme.laneOdd,
        });
        if (!showLaneLabels) {
            continue;
        }
        TextLabel label;
        label.text = laneLabelForIndex(lane);
        if (label.text.isEmpty()) {
            continue;
        }
        // Center by advance: digits share one advance width, while per-glyph ink
        // centering shifts narrow or asymmetric digits such as 1 and 4.
        const qreal advance = laneLabelMetrics.horizontalAdvance(label.text);
        label.font = laneLabelFont;
        label.color = theme.label;
        label.logicalSize = timelineTextLogicalSize(label.font, label.text);
        label.topLeft = QPointF(
            qRound((state.timelineLeft - advance) * 0.5 - kTimelineTextHorizontalPadding),
            qRound(y + (state.laneHeight - laneLabelInkRect.height()) * 0.5
                   - laneLabelInkRect.top() - laneLabelMetrics.ascent() - kTimelineTextVerticalPadding));
        state.laneLabels.append(label);
    }

    if (request.waveformData && request.waveformData->durationSeconds > 0.0) {
        const miacode::waveform::WaveformLevel* waveformLevel =
            miacode::waveform::selectWaveformLevelForVisibleRange(
                *request.waveformData,
                qMax(0.001, state.visibleEndSecond - state.visibleStartSecond),
                qMax(1, request.viewportSize.width() - state.timelineLeft));
        if (waveformLevel != nullptr && !waveformLevel->columns.isEmpty()) {
            // Keep one page of surrounding waveform data for transform-only scrolling.
            double cullStartSecond = state.displayStartSeconds;
            double cullEndSecond = state.displayEndSeconds;
            if (request.horizontalCullPaddingPx > 0 && state.pixelsPerSecond > 1e-6) {
                const double paddingSec =
                    static_cast<double>(request.horizontalCullPaddingPx) / state.pixelsPerSecond;
                cullStartSecond = qMax(0.0, state.visibleStartSecond - paddingSec);
                cullEndSecond = state.visibleEndSecond + paddingSec;
            }
            const QPair<int, int> visibleColumns =
                miacode::waveform::visibleWaveformColumnRange(
                    *waveformLevel,
                    qMax(0.0, cullStartSecond),
                    qMax(0.0, cullEndSecond));
            const qreal centerY = state.timelineTop + state.timelineHeight / 2.0;
            const qreal maxAmplitude = (qMax<qreal>(8.0, state.timelineHeight / 2.0 - 8.0) * 7.0) / 9.0;
            for (int index = visibleColumns.first; index < visibleColumns.second; ++index) {
                const miacode::waveform::WaveformColumn& column = waveformLevel->columns.at(index);
                if (qAbs(column.max - column.min) <= 1e-5f) {
                    continue;
                }
                // Waveform columns and chart markers share the audio time origin.
                const double columnStartSecond =
                    waveformLevel->secondsPerColumn * static_cast<double>(index);
                const double columnEndSecond = columnStartSecond + waveformLevel->secondsPerColumn;
                const qreal x0 = secondToXExact(state, columnStartSecond);
                qreal x1 = secondToXExact(state, columnEndSecond);
                if (x1 <= x0) {
                    x1 = x0 + 1.0;
                }
                const qreal topY = centerY - (qBound(-1.0f, column.max, 1.0f) * maxAmplitude);
                const qreal bottomY = centerY - (qBound(-1.0f, column.min, 1.0f) * maxAmplitude);
                // Translucent filled silhouette stacked ABOVE the grid lines:
                // the alpha baked into theme.waveform (timelineWaveStroke)
                // lets the bar/note lines show through the waveform. Colour
                // flows through adjustedTimelineWaveformColor so brightness
                // stays linked — the multiply touches RGB only, so the alpha
                // (grid see-through amount) is preserved across the slider.
                state.waveformBars.append(Rect{
                    QRectF(x0, qMin(topY, bottomY), qMax<qreal>(1.0, x1 - x0), qMax<qreal>(1.0, qAbs(bottomY - topY))),
                    adjustedTimelineWaveformColor(theme.waveform, request.waveformBrightness),
                });
            }
        }
    }

    // Cull in content coordinates, including the caller's page padding.
    qreal gridCullMinX = -std::numeric_limits<qreal>::infinity();
    qreal gridCullMaxX = std::numeric_limits<qreal>::infinity();
    if (request.horizontalCullPaddingPx > 0) {
        const qreal scrollX = state.horizontalScrollValue;
        const qreal padding = static_cast<qreal>(request.horizontalCullPaddingPx);
        gridCullMinX = scrollX + state.timelineLeft - padding - 2.0;
        gridCullMaxX = scrollX + state.viewportSize.width() + padding + 2.0;
    }
    const auto addGridLine = [&](double absoluteSecond, const QColor& color, qreal width,
                                 qreal heightFraction) {
        const qreal x = secondToXExact(state, absoluteSecond);
        if (x < gridCullMinX || x > gridCullMaxX) {
            return;
        }
        const qreal lineHeight = state.timelineHeight * heightFraction;
        state.gridLines.append(Line{
            QPointF(x, state.timelineTop),
            QPointF(x, state.timelineTop + lineHeight),
            color,
            width,
        });
    };
    const QColor measureLineColor = adjustedTimelineMeasureLineColor(
        theme.gridMajor,
        request.measureLineBrightness,
        theme.base);
    const QColor commaLineColor = adjustedTimelineMeasureLineColor(
        theme.gridMinor,
        request.measureLineBrightness,
        theme.base);
    const QColor beatLineColor = adjustedTimelineMeasureLineColor(
        theme.gridSubdivision,
        request.measureLineBrightness,
        theme.base);

    // Search in the same unrounded content coordinates as addGridLine. Converting
    // through xToSecond would clamp negative chart offsets to zero.
    const bool searchGrid = request.horizontalCullPaddingPx > 0
        && state.pixelsPerSecond > 0.0 && qIsFinite(state.pixelsPerSecond)
        && qIsFinite(state.displayStartSeconds)
        && qIsFinite(gridCullMinX) && qIsFinite(gridCullMaxX) && gridCullMinX <= gridCullMaxX
        && request.snapshot.hasOrderedGrid();
    const auto gridRange = [&](const auto& entries, auto entrySecond) {
        model::VisibleLineRange range{0, static_cast<int>(entries.size())};
        if (!searchGrid || entries.isEmpty()) {
            return range;
        }
        const auto first = std::lower_bound(
            entries.cbegin(), entries.cend(), gridCullMinX, [&](const auto& entry, qreal x) {
                return secondToXExact(state, entrySecond(entry)) < x;
            });
        const auto last = std::upper_bound(
            first, entries.cend(), gridCullMaxX, [&](qreal x, const auto& entry) {
                return x < secondToXExact(state, entrySecond(entry));
            });
        // The preceding line/measure can span the left edge. Keep one successor
        // so coincident header labels still collapse to their last line.
        range.begin = qMax(0, static_cast<int>(first - entries.cbegin()) - 1);
        range.end = static_cast<int>((last != entries.cend() ? last + 1 : last) - entries.cbegin());
        return range;
    };
    const auto beatRange = gridRange(request.snapshot.lines, [](const model::Line& line) {
        return line.startSecond;
    });

    for (int lineIndex = beatRange.begin; lineIndex < beatRange.end; ++lineIndex) {
        const miacode::timeline::model::Line& line = request.snapshot.lines.at(lineIndex);
        const auto markers = gridRange(line.beats, [&line](const model::Beat& beat) {
            return model::absoluteSecond(line, beat.secondOffset);
        });
        for (int i = markers.begin; i < markers.end; ++i) {
            const auto& marker = line.beats.at(i);
            if (shouldPaintTimelineBeatMarker(marker)) {
                addGridLine(miacode::timeline::model::absoluteSecond(line, marker.secondOffset), commaLineColor, 1.0,
                            timelineGridLineHeightFraction(kTimelineGridHeightFractionComma));
            }
        }
    }

    // Extremely dense meters can expand even a short audio tail into millions
    // of subpixel lines. Keep their original phase and sample real grid points.
    const qreal pageLeft = request.horizontalCullPaddingPx > 0
        ? gridCullMinX : state.horizontalScrollValue + state.timelineLeft - 2.0;
    const qreal pageRight = request.horizontalCullPaddingPx > 0
        ? gridCullMaxX : state.horizontalScrollValue + state.viewportSize.width() + 2.0;
    const auto gridStride = [&](double stepPixels) {
        if (stepPixels > 0.0 && pageRight - pageLeft > stepPixels * miacode::simai::kMaxMeasureLinesPerStep) {
            return std::ceil(1.0 / stepPixels);
        }
        return 1.0;
    };

    // Emit timeline (within-measure) subdivision lines.
    //   x/4 -> a line at every quarter note (numerator-1 lines per measure)
    //   x/8 -> a line at every eighth  note (numerator-1 lines per measure)
    // Every within-measure line is a uniform subdivision line. (4/4 beat 3 and
    // 6/8 beat 4 used to be thickened to bar-line width as "secondary strong";
    // that mechanism was removed by request.) Other denominators get no
    // within-measure lines (the spec only covers /4 and /8).
    const auto emitSubdivisionsForSpan = [&](double startSecond, double endSecond, int numerator, int denominator, double beatStepSeconds) {
        if (!(endSecond > startSecond + 1e-6)) {
            return;
        }
        if (denominator != 4 && denominator != 8) {
            return;
        }
        const int safeNumerator = qMax(1, numerator);
        if (safeNumerator < 2) {
            return;
        }
        // Lay subdivision lines on the REAL beat grid (one per beat at the
        // measure's BPM) and clip strictly inside the span. A measure that a
        // 变拍/变BPM truncated draws only the beats that fall before the boundary,
        // so old- and new-meter lines never mix (per spec). Fall back to dividing
        // the span equally only when no real step is available (legacy snapshots).
        const double step = beatStepSeconds > 1e-6
            ? beatStepSeconds
            : (endSecond - startSecond) / static_cast<double>(safeNumerator);
        if (!(step > 1e-6)) {
            return;
        }
        // Skip directly to a long measure's visible beats. Keep a guard beat
        // at the left edge and let addGridLine apply the exact pixel test.
        // Legacy/unvalidated snapshots can exceed the parser's meter limit.
        constexpr int limit = miacode::simai::kMaxTimeSignatureComponent + 2;
        double firstBeat = 1.0;
        double stride = 1.0;
        qreal rightX = gridCullMaxX;
        if (endSecond - startSecond > step * kTimelineMaxRenderedSubdivisionBeats) {
            qreal leftX = gridCullMinX;
            if (request.horizontalCullPaddingPx <= 0 && endSecond - startSecond > step * limit) {
                leftX = pageLeft;
                rightX = pageRight;
            }
            const qreal startX = secondToXExact(state, startSecond);
            const double stepPixels = step * state.pixelsPerSecond;
            stride = gridStride(stepPixels);
            firstBeat += stride * qMax(0.0, std::floor((leftX - startX) / (stepPixels * stride)) - 1.0);
        }
        for (int i = 0; i < limit; ++i) {
            const double beatSecond = startSecond + step * (firstBeat + i * stride);
            if (!(beatSecond < endSecond - 1e-6)) {
                break;
            }
            if (secondToXExact(state, beatSecond) > rightX) {
                break;
            }
            addGridLine(beatSecond, beatLineColor, kTimelineSubdivisionLineWidth,
                        timelineGridLineHeightFraction(kTimelineGridHeightFractionSubdivision));
        }
    };
    const auto measureRange = gridRange(request.snapshot.measureLineSeconds, [](double second) {
        return second;
    });
    for (int measureIndex = measureRange.begin; measureIndex < measureRange.end; ++measureIndex) {
        const double measureSecond = request.snapshot.measureLineSeconds.at(measureIndex);
        addGridLine(measureSecond, measureLineColor, kTimelineBeatLineWidth,
                    timelineGridLineHeightFraction(kTimelineGridHeightFractionMeasure));

        double nextMeasureSecond = std::numeric_limits<double>::infinity();
        if (measureIndex + 1 < request.snapshot.measureLineSeconds.size()) {
            nextMeasureSecond = request.snapshot.measureLineSeconds.at(measureIndex + 1);
        } else if (request.snapshot.trailingMeasureLineStepSeconds > 1e-6) {
            nextMeasureSecond = measureSecond + request.snapshot.trailingMeasureLineStepSeconds;
        } else {
            continue;
        }
        const int numerator = measureIndex < request.snapshot.measureLineMeterNumerators.size()
            ? request.snapshot.measureLineMeterNumerators.at(measureIndex)
            : 4;
        const int denominator = measureIndex < request.snapshot.measureLineMeterDenominators.size()
            ? request.snapshot.measureLineMeterDenominators.at(measureIndex)
            : 4;
        const double beatStep = measureIndex < request.snapshot.measureLineBeatStepSeconds.size()
            ? request.snapshot.measureLineBeatStepSeconds.at(measureIndex)
            : 0.0;
        emitSubdivisionsForSpan(measureSecond, nextMeasureSecond, numerator, denominator, beatStep);
    }

    if (request.snapshot.trailingMeasureLineStepSeconds > 1e-6) {
        const double step = request.snapshot.trailingMeasureLineStepSeconds;
        double extensionSecond = request.snapshot.trailingMeasureLineStartSecond;
        if (!request.snapshot.measureLineSeconds.isEmpty()
            && extensionSecond <= request.snapshot.measureLineSeconds.constLast() + 1e-6) {
            const double delta = request.snapshot.measureLineSeconds.constLast() - extensionSecond;
            extensionSecond += step * qMax(1.0, std::floor(delta / step) + 1.0);
        }
        if (extensionSecond <= state.displayStartSeconds - 1.0 + 1e-6) {
            const double delta = (state.displayStartSeconds - 1.0) - extensionSecond;
            extensionSecond += step * qMax(1.0, std::floor(delta / step) + 1.0);
        }
        const int trailingNumerator = qMax(1, request.snapshot.trailingMeasureLineMeterNumerator);
        const int trailingDenominator = qMax(1, request.snapshot.trailingMeasureLineMeterDenominator);
        double increment = step;
        qreal rightX = gridCullMaxX;
        const double end = state.displayEndSeconds + 1.0 + 1e-6;
        if (end - extensionSecond > step * miacode::simai::kMaxMeasureLinesPerStep) {
            increment *= gridStride(step * state.pixelsPerSecond);
            const double skip = (pageLeft - secondToXExact(state, extensionSecond))
                / (increment * state.pixelsPerSecond);
            extensionSecond += increment * qMax(0.0, std::floor(skip) - 1.0);
            rightX = pageRight;
        }
        for (; extensionSecond <= end; extensionSecond += increment) {
            if (secondToXExact(state, extensionSecond) > rightX || !(extensionSecond + increment > extensionSecond)) {
                break;
            }
            addGridLine(extensionSecond, measureLineColor, kTimelineBeatLineWidth,
                        timelineGridLineHeightFraction(kTimelineGridHeightFractionMeasure));
            emitSubdivisionsForSpan(
                extensionSecond,
                extensionSecond + step,
                trailingNumerator,
                trailingDenominator,
                step / static_cast<double>(trailingNumerator));
        }
    }

    // Coincident tiers share one stroke across its full height. Drawing a short
    // tick over a longer line changes opacity and apparent width at the tick's end.
    std::sort(state.gridLines.begin(), state.gridLines.end(), [](const auto& left, const auto& right) {
        return left.start.x() < right.start.x();
    });
    const qreal gridLineMergeTolerance = state.pixelsPerSecond * kTimelineGridLineMergeToleranceSeconds;
    const auto gridLineProminence = [](const Line& line) {
        return std::make_tuple(line.end.y(), line.width, line.color.alpha());
    };
    qsizetype gridLineCount = 0;
    for (qsizetype index = 0; index < state.gridLines.size(); ++index) {
        const Line& line = state.gridLines.at(index);
        if (gridLineCount > 0
            && qAbs(line.start.x() - state.gridLines.at(gridLineCount - 1).start.x()) <= gridLineMergeTolerance) {
            Line& existing = state.gridLines[gridLineCount - 1];
            if (gridLineProminence(line) > gridLineProminence(existing)) {
                existing = line;
            }
        } else {
            state.gridLines[gridLineCount++] = line;
        }
    }
    state.gridLines.resize(gridLineCount);
    // Keep equal colors together for the QSG grid layer's geometry batches.
    std::sort(state.gridLines.begin(), state.gridLines.end(), [](const auto& left, const auto& right) {
        if (left.color.rgba() != right.color.rgba()) {
            return left.color.rgba() < right.color.rgba();
        }
        return left.start.x() < right.start.x();
    });

    QVector<HeaderLineLabel> collapsedHeaderLabels;
    for (int index = beatRange.begin; index < beatRange.end; ++index) {
        const model::Line& line = request.snapshot.lines.at(index);
        const int screenX = secondToSceneX(state, line.startSecond);
        HeaderLineLabel label{qMax(1, line.lineNumber), line.startSecond, screenX};
        if (!collapsedHeaderLabels.isEmpty()) {
            HeaderLineLabel& previous = collapsedHeaderLabels.last();
            if (previous.screenX == label.screenX
                || qAbs(previous.second - label.second) <= kTimelineHeaderLineAnchorToleranceSeconds) {
                previous = label;
                continue;
            }
        }
        collapsedHeaderLabels.append(label);
    }

    const QFont headerFont = timelineHeaderLabelFont(request.headerLineNumberFont);
    const QFontMetricsF headerMetrics(headerFont);
    qreal singleDigitWidth = 0.0;
    for (QChar digit = QLatin1Char('0'); digit <= QLatin1Char('9'); digit = QChar(digit.unicode() + 1)) {
        singleDigitWidth = qMax(singleDigitWidth, static_cast<qreal>(headerMetrics.horizontalAdvance(digit)));
    }
    const qreal markerTipY =
        static_cast<qreal>(state.timelineTop)
        - scaledMetric(kTimelineTopMarkerTipOffsetPx, headerContentScale(state.contentScale));
    const qreal desiredMarkerHeight =
        singleDigitWidth * kTimelineHeaderAnchorMarkerLegacyWidthFactor
            * kTimelineHeaderAnchorMarkerLegacyHeightFactor;
    const qreal headerTextBottom = qMin(
        (state.timelineTop + headerMetrics.height()) * 0.5,
        markerTipY - desiredMarkerHeight - 1.0);
    const qreal markerHeight = qMin(
        qMax(0.0, markerTipY - headerTextBottom
            - scaledMetric(
                static_cast<qreal>(kTimelineHeaderAnchorMarkerTextGapPx),
                headerContentScale(state.contentScale))),
        desiredMarkerHeight);
    QVector<HeaderLineLabel> headerLabels;
    qreal lastHeaderLabelRight = 0.0;
    const qreal headerMarkerHalfWidth =
        markerHeight >= 2.0 ? markerHeight * kTimelineTopMarkerHalfWidthPerHeight : 0.0;
    bool hasLastHeaderMarker = false;
    int lastHeaderMarkerX = 0;
    const qreal headerLabelMinSpacing = kTimelineHeaderLineLabelMinSpacingPx;
    // Header labels and their line-start triangles are static QSG nodes
    // within one horizontal scroll bucket. Emit one viewport of padding
    // on each side so intra-bucket paging only moves the transform; the
    // node trees rebuild at bucket boundaries, not on every scroll tick.
    for (const HeaderLineLabel& label : collapsedHeaderLabels) {
        if (!headerLabelEmitSpanFits(label.screenX, 0.0)
            && !headerMarkerEmitSpanFits(label.screenX, 0.0)) {
            continue;
        }
        const QString labelText = QString::number(label.lineNumber);
        const qreal labelHalfWidth =
            (headerMetrics.horizontalAdvance(labelText) * 0.5) + kTimelineTextHorizontalPadding;
        if (headerLabelEmitSpanFits(label.screenX, labelHalfWidth)
            && (headerLabels.isEmpty()
                || (label.screenX - headerLabels.constLast().screenX >= headerLabelMinSpacing
                    && label.screenX - labelHalfWidth >= lastHeaderLabelRight
                        + kTimelineHeaderMultiDigitLabelSideGapPx))) {
            headerLabels.append(label);
            lastHeaderLabelRight = label.screenX + labelHalfWidth;
            state.headerLabels.append(TextLabel{
                labelText,
                QPointF(
                    label.screenX - labelHalfWidth,
                    headerTextBottom - headerMetrics.height() - kTimelineTextVerticalPadding),
                headerFont,
                theme.textSecondary,
                timelineTextLogicalSize(headerFont, labelText),
            });
        }
        if (markerHeight >= 2.0
            && headerMarkerEmitSpanFits(label.screenX, headerMarkerHalfWidth)
            && (!hasLastHeaderMarker || label.screenX - lastHeaderMarkerX >= headerLabelMinSpacing)) {
            const qreal markerBaseY = markerTipY - markerHeight;
            state.headerMarkers.append(Triangle{
                QPointF(label.screenX - headerMarkerHalfWidth, markerBaseY),
                QPointF(label.screenX + headerMarkerHalfWidth, markerBaseY),
                QPointF(label.screenX, markerTipY),
                theme.textSecondary,
            });
            hasLastHeaderMarker = true;
            lastHeaderMarkerX = label.screenX;
        }
    }

    // Include note tails that cross into the padded viewport.
    miacode::timeline::model::VisibleLineRange visibleNoteRange{0, static_cast<int>(request.snapshot.lines.size())};
    if (request.horizontalCullPaddingPx > 0 && state.pixelsPerSecond > 1e-6) {
        const QVector<double>& noteVisualPrefixMax =
            (request.showSlideTracks || !request.muriMarkersByLocation.isEmpty())
                ? request.snapshot.noteVisualEndPrefixMaxWithSlideTracks
                : request.snapshot.noteVisualEndPrefixMaxWithoutSlideTracks;
        if (noteVisualPrefixMax.size() == request.snapshot.lines.size()) {
            const double paddingSec =
                static_cast<double>(request.horizontalCullPaddingPx) / state.pixelsPerSecond;
            // 2 s extra slop on top of bucket padding — covers tail-
            // extending notes (long slides, fireworks) whose visual
            // range exceeds the head's second.
            const double slopSec = 2.0;
            visibleNoteRange = miacode::timeline::model::visibleNoteLineRange(
                request.snapshot.lines,
                noteVisualPrefixMax,
                state.visibleStartSecond - paddingSec - slopSec,
                state.visibleEndSecond + paddingSec + slopSec);
        }
    }
    const QVector<miacode::timeline::model::VisibleNoteRef> visibleNoteRefs =
        miacode::timeline::model::visibleNotePaintOrder(request.snapshot.lines, visibleNoteRange);

    struct TimelineHeadLayerNoteRef {
        miacode::timeline::model::VisibleNoteRef ref;
        double second = 0.0;
        int sourceSequence = 0;
    };
    QVector<TimelineHeadLayerNoteRef> holdTapHeadRefs;
    holdTapHeadRefs.reserve(visibleNoteRefs.size());
    for (int sequence = 0; sequence < visibleNoteRefs.size(); ++sequence) {
        const miacode::timeline::model::VisibleNoteRef& visibleRef = visibleNoteRefs.at(sequence);
        const miacode::timeline::model::Line& line = request.snapshot.lines.at(visibleRef.lineIndex);
        const miacode::timeline::model::Note& note = line.notes.at(visibleRef.noteIndex);
        switch (note.kind) {
        case miacode::timeline::model::NoteKind::Tap:
        case miacode::timeline::model::NoteKind::Hold:
        case miacode::timeline::model::NoteKind::Slide:
        case miacode::timeline::model::NoteKind::Wifi:
            holdTapHeadRefs.append(TimelineHeadLayerNoteRef{
                visibleRef,
                miacode::timeline::model::absoluteSecond(line, note.secondOffset),
                sequence,
            });
            break;
        default:
            break;
        }
    }
    std::sort(holdTapHeadRefs.begin(), holdTapHeadRefs.end(), [](const TimelineHeadLayerNoteRef& a, const TimelineHeadLayerNoteRef& b) {
        if (!qFuzzyCompare(a.second + 1.0, b.second + 1.0)) {
            return a.second > b.second;
        }
        return a.sourceSequence > b.sourceSequence;
    });

    const auto noteSecond = [](const miacode::timeline::model::Line& line, const miacode::timeline::model::Note& note) {
        return miacode::timeline::model::absoluteSecond(line, note.secondOffset);
    };
    const auto noteEndSecond = [](const miacode::timeline::model::Line& line, const miacode::timeline::model::Note& note) {
        return note.endSecondOffset >= 0.0 ? miacode::timeline::model::absoluteSecond(line, note.endSecondOffset) : -1.0;
    };
    const auto noteTraceSecond = [](const miacode::timeline::model::Line& line, const miacode::timeline::model::Note& note) {
        return note.slideTraceSecondOffset >= 0.0 ? miacode::timeline::model::absoluteSecond(line, note.slideTraceSecondOffset) : -1.0;
    };
    const auto tapIconTypeForFlags = [](bool isBreak, bool isEach, bool isEx) {
        if (isEx && isBreak) return QStringLiteral("tap_break_ex");
        if (isEx && isEach) return QStringLiteral("tap_each_ex");
        if (isEx) return QStringLiteral("tap_ex");
        if (isBreak) return QStringLiteral("tap_break");
        if (isEach) return QStringLiteral("tap_each");
        return QStringLiteral("tap");
    };
    const auto holdIconTypeForFlags = [](bool isBreak, bool isEach, bool isEx) {
        if (isEx && isBreak) return QStringLiteral("hold_break_ex");
        if (isEx && isEach) return QStringLiteral("hold_each_ex");
        if (isEx) return QStringLiteral("hold_ex");
        if (isBreak) return QStringLiteral("hold_break");
        if (isEach) return QStringLiteral("hold_each");
        return QStringLiteral("hold");
    };
    const auto starIconTypeForFlags = [](bool isBreak, bool isEach, bool isEx, bool isDouble) {
        if (isEx && isBreak && isDouble) return QStringLiteral("star_break_ex_double");
        if (isEx && isBreak) return QStringLiteral("star_break_ex");
        if (isEx && isEach && isDouble) return QStringLiteral("star_each_ex_double");
        if (isEx && isEach) return QStringLiteral("star_each_ex");
        if (isEx && isDouble) return QStringLiteral("star_ex_double");
        if (isEx) return QStringLiteral("star_ex");
        if (isBreak && isDouble) return QStringLiteral("star_break_double");
        if (isBreak) return QStringLiteral("star_break");
        if (isEach && isDouble) return QStringLiteral("star_each_double");
        if (isDouble) return QStringLiteral("star_double");
        if (isEach) return QStringLiteral("star_each");
        return QStringLiteral("slide");
    };

    // The skin is the same for the entire page. In particular, do not clean
    // its path or look up the fallback icon for every individual note.
    const QHash<QString, NoteMetrics> emptyMetrics;
    const auto& noteMetrics = visibleNoteRefs.isEmpty() ? emptyMetrics : sceneNoteMetrics(state.skinDirectory);
    const auto tapMetrics = noteMetrics.value(QStringLiteral("tap"));
    state.noteSprites.reserve(visibleNoteRefs.size());

    const auto appendNoteForRef = [&](const miacode::timeline::model::VisibleNoteRef& visibleRef, bool trackLayer) {
        const miacode::timeline::model::Line& line = request.snapshot.lines.at(visibleRef.lineIndex);
        const miacode::timeline::model::Note& note = line.notes.at(visibleRef.noteIndex);
        if (note.lane < 1 || note.lane > state.laneCount) {
            return;
        }

        const bool isSlideLike = note.kind == miacode::timeline::model::NoteKind::Slide || note.kind == miacode::timeline::model::NoteKind::Wifi;
        if (trackLayer && (!request.showSlideTracks || !isSlideLike)) return;

        const double startSecond = noteSecond(line, note);
        const double endSecond = noteEndSecond(line, note);
        const double traceSecond = noteTraceSecond(line, note);
        const quint64 locationId = miacode::timeline::model::locationId(line, note);
        const QVector<MarkerPlacement>* noteMuriMarkers = nullptr;
        if (const auto markersIt = request.muriMarkersByLocation.constFind(locationId);
            markersIt != request.muriMarkersByLocation.constEnd()) {
            noteMuriMarkers = &markersIt.value();
        }
        const bool isHold = note.kind == miacode::timeline::model::NoteKind::Hold && endSecond >= startSecond;
        const bool isTouchHold = note.kind == miacode::timeline::model::NoteKind::TouchHold && endSecond > startSecond;
        const bool isSlideTrack = isSlideLike && traceSecond > startSecond && endSecond > traceSecond;
        if (trackLayer && !isSlideTrack) return;

        const int x = secondToSceneX(state, startSecond);
        const int holdEndX = isHold ? secondToSceneX(state, endSecond) : x;
        const int slideStartX = isSlideTrack ? secondToSceneX(state, traceSecond) : x;
        const int slideEndX = isSlideTrack ? secondToSceneX(state, endSecond) : x;
        int extentLeft = x;
        int extentRight = x;
        if (isHold || isTouchHold) {
            const int endX = secondToSceneX(state, endSecond);
            extentLeft = qMin(extentLeft, endX);
            extentRight = qMax(extentRight, endX);
        }
        if (request.showSlideTracks && isSlideTrack) {
            extentLeft = qMin(extentLeft, qMin(slideStartX, slideEndX));
            extentRight = qMax(extentRight, qMax(slideStartX, slideEndX));
        }
        if (noteMuriMarkers != nullptr) {
            for (const MarkerPlacement& markerPlacement : *noteMuriMarkers) {
                if (!markerPlacement.useTriggerSecond) {
                    continue;
                }
                const int markerX = secondToSceneX(state, markerPlacement.second);
                extentLeft = qMin(extentLeft, markerX);
                extentRight = qMax(extentRight, markerX);
            }
        }
        const int noteCullPadding = scaledMetric(kNoteSize, state.contentScale);
        const qint64 rightLimit = qint64(state.contentWidth) + noteCullPadding;
        if (extentRight < state.timelineLeft - noteCullPadding || extentLeft > rightLimit
            || (extentLeft == std::numeric_limits<int>::max() && secondToXExact(state, startSecond) > rightLimit)) {
            return;
        }

        if (trackLayer) {
            const int startLane = qBound(1, note.lane, kPlayableLaneCount);
            const int endLane = qBound(1, note.endLane, kPlayableLaneCount);
            const int startY =
                state.timelineTop + (startLane - 1) * state.laneHeight + state.laneHeight / 2;
            const int endY =
                state.timelineTop + (endLane - 1) * state.laneHeight + state.laneHeight / 2;
            // A saturated scroll range must not compress the rest of a slide
            // into the final pixel or move its true halfway point.
            const qreal trackStart = slideStartX == std::numeric_limits<int>::max()
                ? std::round(secondToXExact(state, traceSecond)) : slideStartX;
            const qreal trackEnd = slideEndX == std::numeric_limits<int>::max()
                ? std::round(secondToXExact(state, endSecond)) : slideEndX;
            const qreal dx = trackEnd - trackStart;
            const qreal dy = static_cast<qreal>(endY - startY);
            const qreal length = slideEndX == std::numeric_limits<int>::max()
                ? std::hypot(dx, dy) : qSqrt(dx * dx + dy * dy);
            if (!qIsFinite(length)) return;
            const bool forward = dx >= 0.0;
            QString baseTrackType = QStringLiteral("slide_track");
            if (miacode::timeline::model::flagSet(note, miacode::timeline::model::TrackMine)) {
                baseTrackType = QStringLiteral("slide_track_mine");
            } else if (miacode::timeline::model::flagSet(note, miacode::timeline::model::TrackBreak)) {
                baseTrackType = QStringLiteral("slide_track_break");
            } else if (miacode::timeline::model::flagSet(note, miacode::timeline::model::SlideEach)) {
                baseTrackType = QStringLiteral("slide_track_each");
            }
            const qreal zoomTrackScale = qBound<qreal>(0.25, request.zoomScale, 1.0);
            const qreal zoomAdjustedTrackScale = request.zoomScale <= 0.25
                ? 0.5
                : qBound<qreal>(
                    0.5,
                    zoomTrackScale * static_cast<qreal>(state.contentScale),
                    1.0);
            const qreal trackScale = qMin<qreal>(state.contentScale, zoomAdjustedTrackScale);
            const QSize trackTargetSize =
                noteMetrics.value(baseTrackType, tapMetrics).targetSize(trackScale);
            if (!trackTargetSize.isValid()) {
                return;
            }
            const qreal angleDegrees = (!qFuzzyIsNull(dx) || !qFuzzyIsNull(dy))
                ? qRadiansToDegrees(qAtan2(dy, dx))
                : 0.0;
            const qreal minSpacing = trackScale <= 0.5 ? 1.0 : 4.0;
            const qreal spacing =
                qMax<qreal>(minSpacing, static_cast<qreal>(trackTargetSize.width()) * 0.72 + 1.0);
            const qreal estimatedSteps = length / spacing;
            const qreal steps = estimatedSteps > kMaxTrackStepsPerPage
                ? std::floor(estimatedSteps) : qMax(1, static_cast<int>(estimatedSteps));
            qreal firstStep = 0.0;
            qreal lastStep = steps;
            if (steps > kMaxTrackStepsPerPage && dx > 0.0) {
                // Keep the full track's arrow spacing and phase. Only emit
                // arrows touching the padded page, including rotated ends.
                const qreal guard = qMax(trackTargetSize.width(), trackTargetSize.height()) + 1.0;
                const qreal stepX = dx / steps;
                firstStep = qMax<qreal>(0.0, std::floor((pageLeft - guard - trackStart) / stepX));
                lastStep = qMin(steps, std::ceil((pageRight + guard - trackStart) / stepX));
                if (lastStep < firstStep) return;
            }
            const int visibleSteps = static_cast<int>(qMin<qreal>(kMaxTrackStepsPerPage, lastStep - firstStep));
            for (int step = 0; step <= visibleSteps; ++step) {
                const qreal t = (firstStep + step) / steps;
                const qreal cx = trackStart + dx * t;
                const qreal cy = static_cast<qreal>(startY) + dy * t;
                appendSprite(
                    &state.trackSprites,
                    QPointF(cx, cy),
                    baseTrackType,
                    trackScale,
                    angleDegrees,
                    forward);
            }
            return;
        }

        const qreal rowTop = state.timelineTop + (note.lane - 1) * state.laneHeight;
        const qreal rowCenterY = rowTop + (state.laneHeight / 2.0);
        const qreal baseIconScale =
            request.zoomScale <= 0.25 ? qMin<qreal>(0.5, state.contentScale)
                                      : static_cast<qreal>(state.contentScale);
        QString iconType;
        switch (note.kind) {
        case miacode::timeline::model::NoteKind::Tap:
            if (miacode::timeline::model::flagSet(note, miacode::timeline::model::TapUsesStarMaterial)) {
                iconType = starIconTypeForFlags(
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::IsBreak),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEach),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEx),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::TapStarDouble));
            } else {
                iconType = tapIconTypeForFlags(
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::IsBreak),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEach),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEx));
            }
            break;
        case miacode::timeline::model::NoteKind::Hold:
            iconType = holdIconTypeForFlags(
                miacode::timeline::model::flagSet(note, miacode::timeline::model::IsBreak),
                miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEach),
                miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEx));
            break;
        case miacode::timeline::model::NoteKind::Touch:
            iconType = miacode::timeline::model::flagSet(note, miacode::timeline::model::IsBreak)
                ? QStringLiteral("touch_break")
                : (miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEach) ? QStringLiteral("touch_each") : QStringLiteral("touch"));
            break;
        case miacode::timeline::model::NoteKind::TouchHold:
            iconType = miacode::timeline::model::flagSet(note, miacode::timeline::model::IsBreak)
                ? QStringLiteral("touch_hold_border_only_break")
                : (miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEach)
                       ? QStringLiteral("touch_hold_border_only_each")
                       : QStringLiteral("touch_hold_border_only"));
            break;
        case miacode::timeline::model::NoteKind::Slide:
        case miacode::timeline::model::NoteKind::Wifi:
            if (miacode::timeline::model::flagSet(note, miacode::timeline::model::SlideHeadUsesTapMaterial)) {
                iconType = tapIconTypeForFlags(
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::HeadBreak),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::HeadEach),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::HeadEx));
            } else {
                iconType = starIconTypeForFlags(
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::HeadBreak),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::HeadEach),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::HeadEx),
                    miacode::timeline::model::flagSet(note, miacode::timeline::model::SameHeadSlide));
            }
            break;
        default:
            iconType = QStringLiteral("tap");
            break;
        }

        // Mine notes (simai `m`) override the break/each icon with a dedicated
        // mine icon. Mirrors the preview's mine-sprite priority.
        if (miacode::timeline::model::flagSet(note, miacode::timeline::model::IsMine)) {
            switch (note.kind) {
            case miacode::timeline::model::NoteKind::Tap:
                iconType = miacode::timeline::model::flagSet(note, miacode::timeline::model::TapUsesStarMaterial)
                    ? QStringLiteral("star_mine")
                    : QStringLiteral("tap_mine");
                break;
            case miacode::timeline::model::NoteKind::Hold:
                iconType = QStringLiteral("hold_mine");
                break;
            case miacode::timeline::model::NoteKind::Touch:
                iconType = QStringLiteral("touch_mine");
                break;
            case miacode::timeline::model::NoteKind::TouchHold:
                iconType = QStringLiteral("touch_hold_mine");
                break;
            case miacode::timeline::model::NoteKind::Slide:
            case miacode::timeline::model::NoteKind::Wifi:
                iconType = QStringLiteral("star_mine");
                break;
            default:
                break;
            }
        }

        if (isHold) {
            state.holdSpans.append(HoldSpan{
                extentLeft,
                extentRight,
                rowTop,
                state.laneHeight,
                iconType,
                baseIconScale,
                theme.holdBody,
                qMax<qreal>(
                    3.0,
                    static_cast<qreal>(kNoteSize) * kTimelineHoldThicknessRelativeToTap * baseIconScale),
            });
        }
        if (isTouchHold) {
            const QColor touchHoldColor = miacode::timeline::model::flagSet(note, miacode::timeline::model::IsEach)
                ? QColor(255, 214, 64, 120)
                : QColor(44, 214, 255, 120);
            appendTrackLine(
                &state.touchHoldLines,
                QPointF(x, rowCenterY),
                QPointF(secondToSceneX(state, endSecond), rowCenterY),
                touchHoldColor,
                4.0);
        }
        if (miacode::timeline::model::flagSet(note, miacode::timeline::model::IsFirework)
            && (note.kind == miacode::timeline::model::NoteKind::Touch || note.kind == miacode::timeline::model::NoteKind::TouchHold)) {
            const double triggerSecond =
                (note.kind == miacode::timeline::model::NoteKind::TouchHold && endSecond > startSecond) ? endSecond : startSecond;
            const int fireLeft = secondToSceneX(state, triggerSecond);
            const int fireRight = secondToSceneX(state, triggerSecond + miacode::timeline::model::kFireworkDuration);
            const qreal rowHeight =
                qMax<qreal>(1.0, static_cast<qreal>(state.laneHeight) - scaledMetric(4.0, state.contentScale));
            const qreal bandHeight = rowHeight / static_cast<qreal>(theme.fireworkBands.size());
            for (int bandIndex = 0; bandIndex < static_cast<int>(theme.fireworkBands.size()); ++bandIndex) {
                const qreal bandTop =
                    rowTop + scaledMetric(2.0, state.contentScale) + bandHeight * static_cast<qreal>(bandIndex);
                state.fireworkBands.append(Rect{
                    QRectF(
                        fireLeft,
                        bandTop,
                        qMax<qreal>(1.0, static_cast<qreal>(fireRight) - fireLeft),
                        bandIndex + 1 == static_cast<int>(theme.fireworkBands.size())
                            ? ((rowTop + scaledMetric(2.0, state.contentScale) + rowHeight) - bandTop)
                            : bandHeight),
                    theme.fireworkBands.at(bandIndex),
                });
            }
        }

        const bool shouldDrawHead = !isSlideLike || miacode::timeline::model::flagSet(note, miacode::timeline::model::HasHeadStar);
        if (!isHold && shouldDrawHead) {
            const QSize iconTargetSize = noteMetrics.value(
                iconType, tapMetrics).targetSize(baseIconScale);
            if (!iconTargetSize.isValid()) {
                return;
            }
            appendSprite(
                &state.noteSprites,
                QPointF(x, rowCenterY),
                iconType,
                baseIconScale);
        }

        if (noteMuriMarkers != nullptr) {
            for (const MarkerPlacement& markerPlacement : *noteMuriMarkers) {
                const qreal markerX = markerPlacement.useTriggerSecond
                    ? secondToXExact(state, markerPlacement.second)
                    : static_cast<qreal>(x);
                const qreal markerY = markerPlacement.useTriggerSecond
                    ? muriMarkerAnchorY(state, line, note, markerPlacement.second)
                    : static_cast<qreal>(rowCenterY);
                appendGlyph(
                    &state.muriDots,
                    QRectF(
                        markerX + scaledMetric(4.0, state.contentScale),
                        markerY - scaledMetric(8.0, state.contentScale),
                        scaledMetric(7.0, state.contentScale),
                        scaledMetric(7.0, state.contentScale)),
                    GlyphShape::Circle,
                    theme.muriMarker);
                if (!state.muriDots.isEmpty()) {
                    Glyph& glyph = state.muriDots.last();
                    glyph.locationId = locationId;
                    glyph.tooltipText = !markerPlacement.tooltipText.isEmpty()
                        ? markerPlacement.tooltipText
                        : request.muriMarkerTooltips.value(locationId);
                }
            }
        }
    };

    if (request.showSlideTracks) {
        for (int refIndex = visibleNoteRefs.size() - 1; refIndex >= 0; --refIndex) {
            appendNoteForRef(visibleNoteRefs.at(refIndex), true);
        }
    }
    for (const TimelineHeadLayerNoteRef& ref : holdTapHeadRefs) {
        appendNoteForRef(ref.ref, false);
    }
    for (const miacode::timeline::model::VisibleNoteRef& visibleRef : visibleNoteRefs) {
        const miacode::timeline::model::Line& line = request.snapshot.lines.at(visibleRef.lineIndex);
        if (line.notes.at(visibleRef.noteIndex).kind == miacode::timeline::model::NoteKind::Touch) {
            appendNoteForRef(visibleRef, false);
        }
    }
    for (const miacode::timeline::model::VisibleNoteRef& visibleRef : visibleNoteRefs) {
        const miacode::timeline::model::Line& line = request.snapshot.lines.at(visibleRef.lineIndex);
        if (line.notes.at(visibleRef.noteIndex).kind == miacode::timeline::model::NoteKind::TouchHold) {
            appendNoteForRef(visibleRef, false);
        }
    }

    const qreal playbackHeaderScale = headerContentScale(state.contentScale);
    const qreal playbackMarkerTipY =
        static_cast<qreal>(state.timelineTop) - scaledMetric(kTimelineTopMarkerTipOffsetPx, playbackHeaderScale);
    const qreal playbackMarkerHeight =
        scaledMetric(kTimelinePlaybackEntryMarkerHeightPx, playbackHeaderScale);
    const qreal playbackMarkerHalfWidth =
        scaledMetric(kTimelinePlaybackEntryMarkerHalfWidthPx, playbackHeaderScale);
    const qreal playbackMarkerBaseY = qMax<qreal>(0.0, playbackMarkerTipY - playbackMarkerHeight);

    // Exact, like the scroll offset: these ride on top of a sub-pixel scroll now, and the
    // playhead in particular must stay pinned. With follow on, scroll is
    // exactPlayheadX - viewportWidth/2, so an exact playheadX puts the line at exactly the
    // viewport centre every frame; a rounded one would shimmer +-0.5px against content that
    // is now moving smoothly underneath it.
    const qreal entryX = secondToXExact(state, request.playbackEntrySeconds);
    if (entryX > state.timelineLeft && headerMarkerSpanFits(entryX, playbackMarkerHalfWidth)) {
        state.hasEntryMarker = true;
        state.entryMarker = Triangle{
            QPointF(entryX, playbackMarkerTipY),
            QPointF(entryX - playbackMarkerHalfWidth, playbackMarkerBaseY),
            QPointF(entryX + playbackMarkerHalfWidth, playbackMarkerBaseY),
            theme.entryMarker,
        };
    }

    const qreal cursorX = secondToXExact(state, request.cursorSeconds);
    if (cursorX > state.timelineLeft) {
        if (headerMarkerSpanFits(cursorX, playbackMarkerHalfWidth)) {
            state.hasCursorMarker = true;
            state.cursorMarker = Triangle{
                QPointF(cursorX, playbackMarkerTipY),
                QPointF(cursorX - playbackMarkerHalfWidth, playbackMarkerBaseY),
                QPointF(cursorX + playbackMarkerHalfWidth, playbackMarkerBaseY),
                theme.cursorMarker,
            };
        }
        state.hasCursorLine = true;
        state.cursorLine = Line{
            QPointF(cursorX, state.timelineTop),
            QPointF(cursorX, state.timelineTop + state.timelineHeight),
            theme.cursor,
            2.0,
        };
    }
    const qreal playheadX = secondToXExact(state, request.playheadSeconds);
    if (!request.playheadIndicatorSuppressed && playheadX > state.timelineLeft) {
        state.hasPlayheadLine = true;
        state.playheadLine = Line{
            QPointF(playheadX, state.timelineTop),
            QPointF(playheadX, state.timelineTop + state.timelineHeight),
            theme.playhead,
            2.0,
        };
    }
    if (request.dragActive) {
        const qreal dragCenterX = request.viewportSize.width() / 2.0;
        if (dragCenterX > state.timelineLeft) {
            state.hasDragCenterLine = true;
            state.dragCenterLine = Line{
                QPointF(dragCenterX, state.timelineTop),
                QPointF(dragCenterX, state.timelineTop + state.timelineHeight),
                theme.playhead,
                2.0,
            };
        }
    }

    return state;
}

int SceneBuilder::secondToSceneX(const Scene& state, double second)
{
    return ::secondToX(state, second);
}

qreal SceneBuilder::secondToSceneXExact(const Scene& state, double second)
{
    return ::secondToXExact(state, second);
}

double SceneBuilder::sceneXToSecond(const Scene& state, qreal x)
{
    return ::xToSecond(state, x);
}

}  // namespace miacode::timeline
