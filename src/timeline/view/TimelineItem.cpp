#include "timeline/view/TimelineItem.h"
#include "timeline/view/PresentationClock.h"
#include "common/quick/WindowPresentation.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLocale>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGNode>
#include <QSGRendererInterface>
#include <QStringList>
#include <QMetaObject>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>

#include "common/DebugLog.h"
#include "common/ProcessDiagnostics.h"
#include "common/DebugOptions.h"
#include "common/InputShortcutGesture.h"
#include "common/PixelGeometry.h"
#include "core/video/PreviewInteractionConfig.h"
#include "timeline/scene/Theme.h"
#include "audio/waveform/WaveformCache.h"
#include "timeline/scene/SceneBuilder.h"
#include "timeline/render/GridLayer.h"
#include "timeline/render/GridLinesLayer.h"
#include "timeline/render/HeaderLayer.h"
#include "timeline/render/Batches.h"
#include "timeline/render/NotesLayer.h"
#include "timeline/render/OverlayLayer.h"
#include "timeline/view/State.h"
#include "timeline/render/TextureCache.h"
#include "timeline/render/WaveformLayer.h"

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>
#include <dxgi1_4.h>

#endif

namespace miacode::timeline::view {

namespace {

std::shared_ptr<PresentationClock> presentationClockForWindow(QQuickWindow* window)
{
    // Editor tabs in the same window consume one presentation history.
    static QHash<QQuickWindow*, std::weak_ptr<PresentationClock>> clocks;
    if (auto clock = clocks.value(window).lock()) return clock;
    auto clock = std::make_shared<PresentationClock>();
    clocks.insert(window, clock);
    QObject::connect(window, &QObject::destroyed, [window]() { clocks.remove(window); });
    return clock;
}

constexpr int kTimelineLayerSlotCount = 6;  // grid + header + gridLines + wave(translucent,on-top) + notes + overlay

// beta7 leak gauge (probes 1.2 + ②③) — live QSG node count AND geometry vertex/index bytes
// under a timeline scene subtree. Walks firstChild()/nextSibling() once per pause (only when the
// render gauge is armed), never per frame. Flat counts while GPU/private memory climbs localises
// the leak BELOW our nodes (Qt-internal RHI deferred release); climbing counts convict orphaned
// render-thread nodes / growing geometry buffers. Called per-slot to break the total down by layer.
struct SceneGraphStats {
    int nodes = 0;
    qint64 geomBytes = 0;
};

void accumulateSceneGraphStats(const QSGNode* node, SceneGraphStats* out)
{
    if (node == nullptr || out == nullptr) {
        return;
    }
    out->nodes += 1;
    if (node->type() == QSGNode::GeometryNodeType) {
        const auto* geometryNode = static_cast<const QSGGeometryNode*>(node);
        if (const QSGGeometry* geometry = geometryNode->geometry()) {
            out->geomBytes += static_cast<qint64>(geometry->vertexCount()) * geometry->sizeOfVertex();
            out->geomBytes += static_cast<qint64>(geometry->indexCount()) * geometry->sizeOfIndex();
        }
    }
    for (const QSGNode* child = node->firstChild(); child != nullptr; child = child->nextSibling()) {
        accumulateSceneGraphStats(child, out);
    }
}

// beta7 leak gauge (probe ① — the decisive CPU-vs-GPU discriminator). private_mb on an integrated
// GPU conflates CPU heap + GPU/D3D11 resources (shared system RAM). DXGI's per-process
// QueryVideoMemoryInfo isolates the GPU portion: if gpu_kb climbs monotonically while our
// node/geometry/texture counts stay flat, the leak is Qt-internal RHI deferred release. Reads the
// RHI's ID3D11Device via QSGRendererInterface on the render thread (where it is valid). KB, or -1.
//
// The QueryVideoMemoryInfo call itself now lives in miacode::diag (common/ProcessDiagnostics)
// so the 30 s per-adapter VRAM gauge and this per-pause leak gauge share one implementation.
// What stays here is the render-thread-only part: getting from the QQuickWindow to an
// IDXGIAdapter. The returned value is unchanged (LOCAL + NON_LOCAL CurrentUsage, KB).
qint64 timelineGpuProcessMemoryKb(QQuickWindow* window)
{
#ifdef Q_OS_WIN
    if (window == nullptr) {
        return -1;
    }
    QSGRendererInterface* rendererInterface = window->rendererInterface();
    if (rendererInterface == nullptr
        || rendererInterface->graphicsApi() != QSGRendererInterface::Direct3D11) {
        return -1;
    }
    void* devicePtr =
        rendererInterface->getResource(window, QSGRendererInterface::DeviceResource);
    if (devicePtr == nullptr) {
        return -1;
    }
    auto* device = reinterpret_cast<ID3D11Device*>(devicePtr);
    IDXGIDevice* dxgiDevice = nullptr;
    if (FAILED(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice)))
        || dxgiDevice == nullptr) {
        return -1;
    }
    qint64 usageKb = -1;
    IDXGIAdapter* adapter = nullptr;
    if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter != nullptr) {
        usageKb = miacode::diag::adapterProcessVideoMemoryUsageKb(adapter);
        adapter->Release();
    }
    dxgiDevice->Release();
    return usageKb;
#else
    Q_UNUSED(window);
    return -1;
#endif
}


QSGNode* ensureSlotRoot(QSGNode* oldNode)
{
    auto childCountFor = [](QSGNode* node) {
        int count = 0;
        for (QSGNode* child = node != nullptr ? node->firstChild() : nullptr; child != nullptr; child = child->nextSibling()) {
            ++count;
        }
        return count;
    };
    if (oldNode != nullptr && childCountFor(oldNode) == kTimelineLayerSlotCount) {
        return oldNode;
    }
    delete oldNode;
    auto* root = new QSGNode();
    for (int index = 0; index < kTimelineLayerSlotCount; ++index) {
        root->appendChildNode(new QSGNode());
    }
    return root;
}

QSGNode* layerSlotAt(QSGNode* root, int index)
{
    if (root == nullptr || index < 0) {
        return nullptr;
    }
    QSGNode* slot = root->firstChild();
    for (int currentIndex = 0; slot != nullptr && currentIndex < index; ++currentIndex) {
        slot = slot->nextSibling();
    }
    return slot;
}

template <typename UpdateFn>
void updateLayerSlot(QSGNode* slot, UpdateFn&& updateFn)
{
    if (slot == nullptr) {
        return;
    }
    QSGNode* oldChild = slot->firstChild();
    QSGNode* newChild = updateFn(oldChild);
    QSGNode* child = slot->firstChild();
    while (child != nullptr) {
        QSGNode* next = child->nextSibling();
        if (child != newChild) {
            slot->removeChildNode(child);
            delete child;
        }
        child = next;
    }
    if (newChild != nullptr && newChild->parent() != slot) {
        slot->appendChildNode(newChild);
    }
}

// Theme identity comes from the palette, independent of which chart labels
// and markers happen to be visible in the current scroll window.
quint64 timelineThemeSignatureHash()
{
    const auto& colors = miacode::timeline::timelineChromeColors();
    quint64 h = 0;
    const auto mix = [&](quint64 v) {
        // Boost-style hash combine. The magic constant is ~ golden
        // ratio in 64 bits; XOR + shift produces good diffusion.
        h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    };
    for (const QColor& color : {
             colors.window, colors.header, colors.sidebar, colors.base,
             colors.border, colors.axis,
             colors.gridMajor, colors.gridSubdivision, colors.gridMinor,
             colors.laneEven, colors.laneOdd,
             colors.label, colors.textSecondary, colors.waveStroke}) {
        mix(static_cast<quint64>(color.rgba()));
    }
    return h;
}


quint64 overlayDynamicRevisionForState(const State* stateBridge, bool dragActive)
{
    const quint64 bridgeRevision = stateBridge != nullptr ? stateBridge->overlayDynamicRevision() : 0;
    return (bridgeRevision << 1U) | (dragActive ? 1ULL : 0ULL);
}

void applyDynamicSceneState(
    miacode::timeline::Scene* state,
    const State* stateBridge,
    bool dragActive)
{
    if (state == nullptr || stateBridge == nullptr) {
        return;
    }

    state->horizontalScrollValue = stateBridge->horizontalScrollValue();
    state->overlayDynamicRevision = overlayDynamicRevisionForState(stateBridge, dragActive);
    state->visibleStartSecond =
        miacode::timeline::SceneBuilder::sceneXToSecond(*state, state->timelineLeft);
    state->visibleEndSecond =
        miacode::timeline::SceneBuilder::sceneXToSecond(*state, state->viewportSize.width());

    state->hasCursorLine = false;
    state->hasCursorMarker = false;
    state->hasPlayheadLine = false;
    state->hasDragCenterLine = false;

    const miacode::timeline::ThemeColors theme = miacode::timeline::timelineThemeColors();
    // Cached-scene updates use the same sub-pixel coordinates as a full scene
    // build and centerOnSecond(), so the followed playhead stays at the center.
    const qreal cursorX =
        miacode::timeline::SceneBuilder::secondToSceneXExact(*state, stateBridge->cursorSeconds());
    if (cursorX > state->timelineLeft) {
        state->hasCursorMarker = true;
        const qreal headerScale = 0.5 + (qBound(0.5, state->contentScale, 1.0) * 0.5);
        const qreal tipY = static_cast<qreal>(state->timelineTop) - (1.0 * headerScale);
        const qreal markerHeight = 8.0 * headerScale;
        const qreal markerHalfWidth = 6.0 * headerScale;
        const qreal baseY = qMax<qreal>(0.0, tipY - markerHeight);
        state->cursorMarker = miacode::timeline::Triangle{
            QPointF(cursorX, tipY),
            QPointF(cursorX - markerHalfWidth, baseY),
            QPointF(cursorX + markerHalfWidth, baseY),
            theme.cursorMarker,
        };
        state->hasCursorLine = true;
        state->cursorLine = miacode::timeline::Line{
            QPointF(cursorX, state->timelineTop),
            QPointF(cursorX, state->timelineTop + state->timelineHeight),
            theme.cursor,
            2.0,
        };
    }

    const qreal playheadX =
        miacode::timeline::SceneBuilder::secondToSceneXExact(*state, stateBridge->playheadSeconds());
    if (!stateBridge->playheadIndicatorSuppressed() && playheadX > state->timelineLeft) {
        state->hasPlayheadLine = true;
        state->playheadLine = miacode::timeline::Line{
            QPointF(playheadX, state->timelineTop),
            QPointF(playheadX, state->timelineTop + state->timelineHeight),
            theme.playhead,
            2.0,
        };
    }

    if (dragActive) {
        const qreal dragCenterX = state->viewportSize.width() / 2.0;
        if (dragCenterX > state->timelineLeft) {
            state->hasDragCenterLine = true;
            state->dragCenterLine = miacode::timeline::Line{
                QPointF(dragCenterX, state->timelineTop),
                QPointF(dragCenterX, state->timelineTop + state->timelineHeight),
                theme.playhead,
                2.0,
            };
        }
    }
}

qreal renderMapSecondToSceneXExact(
    const miacode::timeline::Scene& state,
    double second)
{
    return static_cast<qreal>(state.timelineLeft)
        + static_cast<qreal>((second - state.displayStartSeconds) * state.pixelsPerSecond)
        + static_cast<qreal>(state.leadingCenteringPadding);
}

double renderMapWorldXToSecond(
    const miacode::timeline::Scene& state,
    qreal worldX)
{
    return miacode::timeline::SceneBuilder::sceneXToSecond(
        state,
        worldX - state.horizontalScrollValue);
}

QString renderMapPointPayload(
    const QString& name,
    const miacode::timeline::Scene& state,
    double second)
{
    const int worldX =
        miacode::timeline::SceneBuilder::secondToSceneX(state, second);
    const qreal worldXExact = renderMapSecondToSceneXExact(state, second);
    const qreal viewX = worldX - state.horizontalScrollValue;
    const qreal viewXExact = worldXExact - state.horizontalScrollValue;
    const double roundtrip =
        miacode::timeline::SceneBuilder::sceneXToSecond(state, viewX);
    const double roundtripExact =
        miacode::timeline::SceneBuilder::sceneXToSecond(state, viewXExact);
    const bool inView = viewXExact >= static_cast<qreal>(state.timelineLeft)
        && viewXExact <= static_cast<qreal>(state.viewportSize.width());
    return QStringLiteral(
               "action=sample name=%1 sec=%2 world_x=%3 world_x_exact=%4 "
               "view_x=%5 view_x_exact=%6 roundtrip_delta_ms=%7 "
               "roundtrip_exact_delta_ms=%8 in_view=%9")
        .arg(name)
        .arg(second, 0, 'f', 6)
        .arg(worldX)
        .arg(worldXExact, 0, 'f', 3)
        .arg(viewX, 0, 'f', 3)
        .arg(viewXExact, 0, 'f', 3)
        .arg((roundtrip - second) * 1000.0, 0, 'f', 3)
        .arg((roundtripExact - second) * 1000.0, 0, 'f', 3)
        .arg(inView ? 1 : 0);
}

QString renderMapRectPayload(
    const QString& prefix,
    const miacode::timeline::Scene& state,
    const QRectF& rect)
{
    const qreal worldX = rect.left();
    const qreal viewX = worldX - state.horizontalScrollValue;
    return QStringLiteral(
               "%1_sec=%2 %1_world_x=%3 %1_view_x=%4 %1_w=%5")
        .arg(prefix)
        .arg(renderMapWorldXToSecond(state, worldX), 0, 'f', 6)
        .arg(worldX, 0, 'f', 3)
        .arg(viewX, 0, 'f', 3)
        .arg(rect.width(), 0, 'f', 3);
}

QString renderMapLinePayload(
    const QString& prefix,
    const miacode::timeline::Scene& state,
    qreal worldX)
{
    const qreal viewX = worldX - state.horizontalScrollValue;
    return QStringLiteral("%1_sec=%2 %1_world_x=%3 %1_view_x=%4")
        .arg(prefix)
        .arg(renderMapWorldXToSecond(state, worldX), 0, 'f', 6)
        .arg(worldX, 0, 'f', 3)
        .arg(viewX, 0, 'f', 3);
}

double renderMapWaveformColumnEnergy(const miacode::waveform::WaveformColumn& column)
{
    return qMax(qAbs(static_cast<double>(column.min)), qAbs(static_cast<double>(column.max)));
}

QString renderMapWaveformPayload(
    const miacode::timeline::Scene& state,
    const State* stateBridge)
{
    if (stateBridge == nullptr) {
        return QStringLiteral("wave=0");
    }
    const std::shared_ptr<const miacode::waveform::WaveformData> waveform =
        stateBridge->waveformData();
    if (!waveform || waveform->durationSeconds <= 0.0) {
        return QStringLiteral("wave=0");
    }

    QString payload = QStringLiteral("wave=1 wave_duration=%1")
        .arg(waveform->durationSeconds, 0, 'f', 6);
    const miacode::waveform::WaveformLevel* level =
        miacode::waveform::selectWaveformLevelForVisibleRange(
            *waveform,
            qMax(0.001, state.visibleEndSecond - state.visibleStartSecond),
            qMax(1, state.viewportSize.width() - state.timelineLeft));
    if (level == nullptr || level->columns.isEmpty()) {
        payload += QStringLiteral(" wave_level=0");
        return payload;
    }

    const QPair<int, int> visibleColumns =
        miacode::waveform::visibleWaveformColumnRange(
            *level,
            qMax(0.0, state.visibleStartSecond),
            qMax(0.0, state.visibleEndSecond));
    const double firstColumnSecond =
        level->secondsPerColumn * static_cast<double>(visibleColumns.first);
    const double firstColumnRenderedSecond = firstColumnSecond;
    const qreal firstColumnWorldX = renderMapSecondToSceneXExact(state, firstColumnRenderedSecond);
    payload += QStringLiteral(
                   " wave_level=1 wave_spc_ms=%1 wave_cols=%2 "
                   "wave_visible_col_begin=%3 wave_visible_col_end=%4 "
                   "presentation_lead_ms=%5 wave_visible_first_sec=%6 "
                   "wave_visible_first_render_sec=%7 wave_visible_first_world_x=%8 "
                   "wave_visible_first_view_x=%9")
        .arg(level->secondsPerColumn * 1000.0, 0, 'f', 3)
        .arg(level->columns.size())
        .arg(visibleColumns.first)
        .arg(visibleColumns.second)
        .arg(stateBridge->presentationLeadSeconds() * 1000.0, 0, 'f', 3)
        .arg(firstColumnSecond, 0, 'f', 6)
        .arg(firstColumnRenderedSecond, 0, 'f', 6)
        .arg(firstColumnWorldX, 0, 'f', 3)
        .arg(firstColumnWorldX - state.horizontalScrollValue, 0, 'f', 3);

    const double playheadSecond = stateBridge->playheadSeconds();
    const bool playheadInDuration =
        playheadSecond >= 0.0 && playheadSecond <= waveform->durationSeconds;
    if (level->secondsPerColumn <= 0.0 || !std::isfinite(playheadSecond)) {
        payload += QStringLiteral(" wave_playhead_col=-1 wave_playhead_in_duration=%1")
            .arg(playheadInDuration ? 1 : 0);
        return payload;
    }

    const int playheadColumn = qBound(
        0,
        static_cast<int>(std::floor(qMax(0.0, playheadSecond) / level->secondsPerColumn)),
        level->columns.size() - 1);
    const double playheadColumnStartSecond =
        level->secondsPerColumn * static_cast<double>(playheadColumn);
    const double playheadColumnEndSecond = playheadColumnStartSecond + level->secondsPerColumn;
    const double playheadColumnCenterSecond =
        playheadColumnStartSecond + (level->secondsPerColumn * 0.5);
    const double playheadColumnStartRenderedSecond =
        playheadColumnStartSecond;
    const double playheadColumnCenterRenderedSecond =
        playheadColumnCenterSecond;
    const double playheadColumnEndRenderedSecond =
        playheadColumnEndSecond;
    const qreal playheadViewX =
        renderMapSecondToSceneXExact(state, playheadSecond)
        - state.horizontalScrollValue;
    const qreal playheadColumnStartWorldX =
        renderMapSecondToSceneXExact(state, playheadColumnStartRenderedSecond);
    const qreal playheadColumnCenterWorldX =
        renderMapSecondToSceneXExact(state, playheadColumnCenterRenderedSecond);
    const qreal playheadColumnEndWorldX =
        renderMapSecondToSceneXExact(state, playheadColumnEndRenderedSecond);
    const qreal playheadColumnCenterViewX =
        playheadColumnCenterWorldX - state.horizontalScrollValue;
    const miacode::waveform::WaveformColumn& playheadWaveColumn =
        level->columns.at(playheadColumn);
    const double playheadColumnEnergy = renderMapWaveformColumnEnergy(playheadWaveColumn);

    constexpr double kPeakSearchHalfWindowSeconds = 0.125;
    const int peakBeginColumn = qBound(
        0,
        static_cast<int>(std::floor(qMax(0.0, playheadSecond - kPeakSearchHalfWindowSeconds)
                                    / level->secondsPerColumn)),
        level->columns.size());
    const int peakEndColumn = qBound(
        peakBeginColumn,
        static_cast<int>(std::ceil(qMax(0.0, playheadSecond + kPeakSearchHalfWindowSeconds)
                                   / level->secondsPerColumn))
            + 1,
        level->columns.size());
    int peakColumn = -1;
    double peakEnergy = 0.0;
    for (int index = peakBeginColumn; index < peakEndColumn; ++index) {
        const double energy = renderMapWaveformColumnEnergy(level->columns.at(index));
        if (peakColumn < 0 || energy > peakEnergy) {
            peakColumn = index;
            peakEnergy = energy;
        }
    }

    payload += QStringLiteral(
                   " wave_playhead_sec=%1 wave_playhead_view_x=%2 "
                   "wave_playhead_col=%3 wave_playhead_in_duration=%4 "
                   "wave_playhead_col_start_sec=%5 wave_playhead_col_center_sec=%6 "
                   "wave_playhead_col_end_sec=%7 wave_playhead_col_start_render_sec=%8 "
                   "wave_playhead_col_center_render_sec=%9 wave_playhead_col_end_render_sec=%10 "
                   "wave_playhead_col_start_world_x=%11 wave_playhead_col_center_world_x=%12 "
                   "wave_playhead_col_end_world_x=%13 wave_playhead_col_start_view_x=%14 "
                   "wave_playhead_col_center_view_x=%15 wave_playhead_col_end_view_x=%16 "
                   "wave_playhead_col_center_dx_px=%17 wave_playhead_col_center_dt_ms=%18 "
                   "wave_playhead_col_amp=%19 wave_playhead_col_min=%20 wave_playhead_col_max=%21")
        .arg(playheadSecond, 0, 'f', 6)
        .arg(playheadViewX, 0, 'f', 3)
        .arg(playheadColumn)
        .arg(playheadInDuration ? 1 : 0)
        .arg(playheadColumnStartSecond, 0, 'f', 6)
        .arg(playheadColumnCenterSecond, 0, 'f', 6)
        .arg(playheadColumnEndSecond, 0, 'f', 6)
        .arg(playheadColumnStartRenderedSecond, 0, 'f', 6)
        .arg(playheadColumnCenterRenderedSecond, 0, 'f', 6)
        .arg(playheadColumnEndRenderedSecond, 0, 'f', 6)
        .arg(playheadColumnStartWorldX, 0, 'f', 3)
        .arg(playheadColumnCenterWorldX, 0, 'f', 3)
        .arg(playheadColumnEndWorldX, 0, 'f', 3)
        .arg(playheadColumnStartWorldX - state.horizontalScrollValue, 0, 'f', 3)
        .arg(playheadColumnCenterViewX, 0, 'f', 3)
        .arg(playheadColumnEndWorldX - state.horizontalScrollValue, 0, 'f', 3)
        .arg(playheadColumnCenterViewX - playheadViewX, 0, 'f', 3)
        .arg((playheadColumnCenterSecond - playheadSecond) * 1000.0, 0, 'f', 3)
        .arg(playheadColumnEnergy, 0, 'f', 6)
        .arg(playheadWaveColumn.min, 0, 'f', 6)
        .arg(playheadWaveColumn.max, 0, 'f', 6);

    if (peakColumn >= 0) {
        const double peakCenterSecond =
            (static_cast<double>(peakColumn) + 0.5) * level->secondsPerColumn;
        const double peakCenterRenderedSecond = peakCenterSecond;
        const qreal peakCenterWorldX = renderMapSecondToSceneXExact(state, peakCenterRenderedSecond);
        const qreal peakCenterViewX =
            peakCenterWorldX - state.horizontalScrollValue;
        payload += QStringLiteral(
                       " wave_near_peak_window_ms=%1 wave_near_peak_col=%2 "
                       "wave_near_peak_sec=%3 wave_near_peak_render_sec=%4 "
                       "wave_near_peak_view_x=%5 wave_near_peak_dx_px=%6 "
                       "wave_near_peak_dt_ms=%7 wave_near_peak_amp=%8")
            .arg(kPeakSearchHalfWindowSeconds * 2000.0, 0, 'f', 0)
            .arg(peakColumn)
            .arg(peakCenterSecond, 0, 'f', 6)
            .arg(peakCenterRenderedSecond, 0, 'f', 6)
            .arg(peakCenterViewX, 0, 'f', 3)
            .arg(peakCenterViewX - playheadViewX, 0, 'f', 3)
            .arg((peakCenterSecond - playheadSecond) * 1000.0, 0, 'f', 3)
            .arg(peakEnergy, 0, 'f', 6);
    } else {
        payload += QStringLiteral(
                       " wave_near_peak_window_ms=%1 wave_near_peak_col=-1")
            .arg(kPeakSearchHalfWindowSeconds * 2000.0, 0, 'f', 0);
    }
    return payload;
}

QString renderMapPrimitivePayload(
    const miacode::timeline::Scene& state)
{
    QStringList parts;
    const qreal worldLeft =
        (state.horizontalScrollValue + state.timelineLeft);
    const qreal worldRight =
        (state.horizontalScrollValue + state.viewportSize.width());

    if (!state.waveformBars.isEmpty()) {
        parts.append(renderMapRectPayload(
            QStringLiteral("wave_emit_first"),
            state,
            state.waveformBars.constFirst().rect));
        for (const auto& bar : state.waveformBars) {
            if (bar.rect.right() >= worldLeft && bar.rect.left() <= worldRight) {
                parts.append(renderMapRectPayload(QStringLiteral("wave_view_first"), state, bar.rect));
                break;
            }
        }
    }

    for (const auto& line : state.gridLines) {
        const qreal x = line.start.x();
        if (x >= worldLeft && x <= worldRight) {
            parts.append(renderMapLinePayload(QStringLiteral("grid_view_first"), state, x));
            break;
        }
    }

    for (const auto& sprite : state.noteSprites) {
        const qreal x = sprite.center.x();
        if (x >= worldLeft && x <= worldRight) {
            parts.append(renderMapLinePayload(QStringLiteral("note_sprite_first"), state, x));
            parts.append(QStringLiteral("note_sprite_first_type=%1").arg(sprite.spriteType));
            break;
        }
    }

    return parts.join(QLatin1Char(' '));
}

QString renderMapDataAnchorPayload(
    const miacode::timeline::Scene& state,
    const State* stateBridge)
{
    if (stateBridge == nullptr) {
        return QString();
    }
    const miacode::timeline::model::Snapshot& snapshot = stateBridge->renderSnapshot();
    QStringList parts;

    const auto measureIt = std::lower_bound(
        snapshot.measureLineSeconds.cbegin(),
        snapshot.measureLineSeconds.cend(),
        state.visibleStartSecond - 1e-6);
    if (measureIt != snapshot.measureLineSeconds.cend()
        && *measureIt <= state.visibleEndSecond + 1e-6) {
        const double second = *measureIt;
        const qreal worldX = renderMapSecondToSceneXExact(state, second);
        parts.append(QStringLiteral(
                         "measure_first_sec=%1 measure_first_world_x=%2 "
                         "measure_first_view_x=%3")
            .arg(second, 0, 'f', 6)
            .arg(worldX, 0, 'f', 3)
            .arg(worldX - state.horizontalScrollValue, 0, 'f', 3));
    }

    double firstNoteSecond = std::numeric_limits<double>::infinity();
    int firstNoteLine = -1;
    int firstNoteCol = -1;
    int firstNoteLane = -1;
    int firstNoteKind = -1;
    for (const miacode::timeline::model::Line& line : snapshot.lines) {
        if (line.startSecond > state.visibleEndSecond + 1e-6) {
            break;
        }
        if (line.endSecond < state.visibleStartSecond - 1e-6) {
            continue;
        }
        for (const miacode::timeline::model::Note& note : line.notes) {
            const double second = miacode::timeline::model::absoluteSecond(line, note.secondOffset);
            if (second < state.visibleStartSecond - 1e-6
                || second > state.visibleEndSecond + 1e-6
                || second >= firstNoteSecond) {
                continue;
            }
            firstNoteSecond = second;
            firstNoteLine = line.lineNumber;
            firstNoteCol = note.sourceCol;
            firstNoteLane = note.lane;
            firstNoteKind = static_cast<int>(note.kind);
        }
    }
    if (std::isfinite(firstNoteSecond)) {
        const qreal worldX = renderMapSecondToSceneXExact(state, firstNoteSecond);
        parts.append(QStringLiteral(
                         "data_note_first_sec=%1 data_note_first_world_x=%2 "
                         "data_note_first_view_x=%3 data_note_first_line=%4 "
                         "data_note_first_col=%5 data_note_first_lane=%6 "
                         "data_note_first_kind=%7")
            .arg(firstNoteSecond, 0, 'f', 6)
            .arg(worldX, 0, 'f', 3)
            .arg(worldX - state.horizontalScrollValue, 0, 'f', 3)
            .arg(firstNoteLine)
            .arg(firstNoteCol)
            .arg(firstNoteLane)
            .arg(firstNoteKind));
    }

    return parts.join(QLatin1Char(' '));
}

void appendTimelineRenderMapDiagnostics(
    const miacode::timeline::Scene& state,
    const State* stateBridge,
    int scrollBucket,
    quint64 rebuildCount)
{
    if (stateBridge == nullptr || !miacode::debug_options::runtimeDebugOutputEnabled()) {
        return;
    }

    const miacode::timeline::model::Snapshot& snapshot = stateBridge->renderSnapshot();
    QString payload = QStringLiteral(
                          "action=state rebuild_count=%1 bucket=%2 viewport=%3x%4 "
                          "scroll=%5 max_scroll=%6 timeline_left=%7 leading_pad=%8 "
                          "content_width=%9 display_start=%10 display_end=%11 "
                          "visible_start=%12 visible_end=%13 pps=%14 "
                          "revs=grid:%15,wave:%16,header:%17,notes:%18,overlay:%19,dyn:%20 "
                          "counts=wave:%21,grid:%22,notes:%23,tracks:%24,holds:%25,touch:%26,muri:%27 "
                          "lines=%28 measure_lines=%29")
        .arg(rebuildCount)
        .arg(scrollBucket)
        .arg(state.viewportSize.width())
        .arg(state.viewportSize.height())
        .arg(state.horizontalScrollValue, 0, 'f', 3)
        .arg(qMax(0, state.contentWidth - state.viewportSize.width()))
        .arg(state.timelineLeft)
        .arg(state.leadingCenteringPadding)
        .arg(state.contentWidth)
        .arg(state.displayStartSeconds, 0, 'f', 6)
        .arg(state.displayEndSeconds, 0, 'f', 6)
        .arg(state.visibleStartSecond, 0, 'f', 6)
        .arg(state.visibleEndSecond, 0, 'f', 6)
        .arg(state.pixelsPerSecond, 0, 'f', 3)
        .arg(state.gridRevision)
        .arg(state.waveformRevision)
        .arg(state.headerRevision)
        .arg(state.notesRevision)
        .arg(state.overlayRevision)
        .arg(state.overlayDynamicRevision)
        .arg(state.waveformBars.size())
        .arg(state.gridLines.size())
        .arg(state.noteSprites.size())
        .arg(state.trackSprites.size())
        .arg(state.holdSpans.size())
        .arg(state.touchHoldLines.size())
        .arg(state.muriDots.size())
        .arg(snapshot.lines.size())
        .arg(snapshot.measureLineSeconds.size());

    const QString waveformPayload = renderMapWaveformPayload(state, stateBridge);
    const QString primitivePayload = renderMapPrimitivePayload(state);
    const QString dataPayload = renderMapDataAnchorPayload(state, stateBridge);
    if (!waveformPayload.isEmpty()) {
        payload += QLatin1Char(' ') + waveformPayload;
    }
    if (!primitivePayload.isEmpty()) {
        payload += QLatin1Char(' ') + primitivePayload;
    }
    if (!dataPayload.isEmpty()) {
        payload += QLatin1Char(' ') + dataPayload;
    }

    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("timeline/render_map"),
        payload);
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("timeline/render_map"),
        renderMapPointPayload(QStringLiteral("playhead"), state, stateBridge->playheadSeconds()));
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("timeline/render_map"),
        renderMapPointPayload(QStringLiteral("cursor"), state, stateBridge->cursorSeconds()));
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("timeline/render_map"),
        renderMapPointPayload(QStringLiteral("entry"), state, stateBridge->playbackEntrySeconds()));
}

void appendSceneRebuildSummary(const miacode::diagnostics::RebuildSummary& summary)
{
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("timeline/scene"),
        QStringLiteral("action=scene_state_rebuild_summary window_start_ms=%1 rebuild_count=%2 "
                       "total_elapsed_ms=%3 max_elapsed_ms=%4 last_lines=%5")
            .arg(summary.windowStartMs)
            .arg(summary.rebuildCount)
            .arg(summary.totalElapsedMs)
            .arg(summary.maxElapsedMs)
            .arg(summary.lastLines));
}

}  // namespace

TimelineItem::TimelineItem(QQuickItem* parent)
    : QQuickItem(parent)
    , textures_(std::make_unique<miacode::timeline::render::TextureCache>())
    , gridLayer_(std::make_unique<miacode::timeline::render::GridLayer>())
    , waveformLayer_(std::make_unique<miacode::timeline::render::WaveformLayer>())
    , headerLayer_(std::make_unique<miacode::timeline::render::HeaderLayer>())
    , gridLinesLayer_(std::make_unique<miacode::timeline::render::GridLinesLayer>())
    , notesLayer_(std::make_unique<miacode::timeline::render::NotesLayer>())
    , overlayLayer_(std::make_unique<miacode::timeline::render::OverlayLayer>())
{
    connect(this, &QQuickItem::activeFocusChanged, this, [this] {
        if (!hasActiveFocus()) stopKeyScroll();
    });

    setFlag(ItemHasContents, true);
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setFocus(true);
    connect(this, &QQuickItem::visibleChanged, this, [this]() {
        if (isVisible()) update();
    });
    keyTimer_.setSingleShot(false);
    keyTimer_.setInterval(keyTickMs);
    connect(&keyTimer_, &QTimer::timeout, this, &TimelineItem::tickKeyScroll);

    // Phase 3e-diag — force-log every TimelineItem construction so
    // we can identify if QML is creating multiple instances (which
    // would explain the two-popup symptom in the user's log).
    {
        static std::atomic<int> sInstanceCounter{0};
        const int instanceId = ++sInstanceCounter;
        miacode::debug_log::appendLine(
            miacode::debug_log::Channel::Runtime,
            QStringLiteral("timeline/view"),
            QStringLiteral("action=construct instance=%1 ptr=0x%2")
                .arg(instanceId)
                .arg(reinterpret_cast<quintptr>(this), 0, 16),
            /*force=*/true);
    }
}

TimelineItem::~TimelineItem()
{
    if (const auto summary = sceneRebuildLogWindow_.flushForDestruction(); summary.has_value()) {
        appendSceneRebuildSummary(*summary);
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("timeline/view"),
        QStringLiteral("action=destruct ptr=0x%1")
            .arg(reinterpret_cast<quintptr>(this), 0, 16),
        /*force=*/true);
}

State* TimelineItem::stateBridge() const
{
    return stateBridge_;
}

QObject* TimelineItem::stateBridgeObject() const
{
    return stateBridge_;
}

void TimelineItem::setStateBridge(State* stateBridge)
{
    if (stateBridge_ == stateBridge) {
        return;
    }
    if (bridgeRenderStateConnection_) {
        QObject::disconnect(bridgeRenderStateConnection_);
    }
    if (bridgePlayheadConnection_) {
        QObject::disconnect(bridgePlayheadConnection_);
    }
    stateBridge_ = stateBridge;
    sceneCache_.invalidate();
    lastPaintedHorizontalScrollValue_ = -1;
    if (stateBridge_ != nullptr) {
        bridgeRenderStateConnection_ =
            connect(stateBridge_, &State::renderStateChanged, this, &TimelineItem::syncSourceState);
        bridgePlayheadConnection_ =
            connect(stateBridge_, &State::playheadChanged, this, &TimelineItem::playheadChanged);
        stateBridge_->setViewport(miacode::pixel_geometry::coveringSize(boundingRect().size()));
    }
    syncSourceState();
    emit stateBridgeChanged();
}

void TimelineItem::setStateBridgeObject(QObject* stateBridgeObject)
{
    setStateBridge(qobject_cast<State*>(stateBridgeObject));
}

int TimelineItem::headerLeftLimit() const
{
    return headerLeftLimit_;
}

void TimelineItem::setHeaderLeftLimit(int value)
{
    const int normalized = qMax(0, value);
    if (headerLeftLimit_ == normalized) {
        return;
    }
    headerLeftLimit_ = normalized;
    ++appearanceRevision_;
    update();
    emit headerInsetsChanged();
}

int TimelineItem::headerRightLimit() const
{
    return headerRightLimit_;
}

void TimelineItem::setHeaderRightLimit(int value)
{
    const int normalized = qMax(0, value);
    if (headerRightLimit_ == normalized) {
        return;
    }
    headerRightLimit_ = normalized;
    ++appearanceRevision_;
    update();
    emit headerInsetsChanged();
}

int TimelineItem::headerMarkerLeftLimit() const
{
    return headerMarkerLeftLimit_;
}

void TimelineItem::setHeaderMarkerLeftLimit(int value)
{
    const int normalized = qMax(0, value);
    if (headerMarkerLeftLimit_ == normalized) {
        return;
    }
    headerMarkerLeftLimit_ = normalized;
    ++appearanceRevision_;
    update();
    emit headerInsetsChanged();
}

int TimelineItem::headerMarkerRightLimit() const
{
    return headerMarkerRightLimit_;
}

void TimelineItem::setHeaderMarkerRightLimit(int value)
{
    const int normalized = qMax(0, value);
    if (headerMarkerRightLimit_ == normalized) {
        return;
    }
    headerMarkerRightLimit_ = normalized;
    ++appearanceRevision_;
    update();
    emit headerInsetsChanged();
}

qreal TimelineItem::zoomScale() const
{
    return cachedZoomScale_;
}

bool TimelineItem::followPreviewEnabled() const
{
    return cachedFollowPreviewEnabled_;
}

void TimelineItem::setFollowPreviewEnabled(bool enabled)
{
    const bool changed = cachedFollowPreviewEnabled_ != enabled;
    if (stateBridge_ != nullptr) {
        // Bridge::setFollowPreviewEnabled emits renderStateChanged,
        // which is connected to syncSourceState (DirectConnection,
        // same thread). syncSourceState observes
        // cachedFollowPreviewEnabled_ != bridge's new value, performs
        // the cached-update + emit + appearanceRevision_ bump +
        // update() call. By the time control returns here, the
        // visual rebuild is already scheduled and the
        // followPreviewEnabledChanged() signal has fired.
        stateBridge_->setFollowPreviewEnabled(enabled);
    }
    if (!changed) {
        return;
    }
    if (cachedFollowPreviewEnabled_ != enabled) {
        cachedFollowPreviewEnabled_ = enabled;
        emit followPreviewEnabledChanged();
    }
    emit followPreviewToggled(enabled);
    update();
}

bool TimelineItem::viewportLockEnabled() const
{
    return cachedViewportLockEnabled_;
}

void TimelineItem::setViewportLockEnabled(bool enabled)
{
    const bool changed = cachedViewportLockEnabled_ != enabled;
    if (stateBridge_ != nullptr) {
        stateBridge_->setViewportLockEnabled(enabled);
    }
    if (!changed) {
        return;
    }
    if (cachedViewportLockEnabled_ != enabled) {
        cachedViewportLockEnabled_ = enabled;
        emit viewportLockEnabledChanged();
    }
    emit viewportLockToggled(enabled);
    update();
}

bool TimelineItem::followProgressEnabled() const
{
    return cachedFollowProgressEnabled_;
}

void TimelineItem::setFollowProgressEnabled(bool enabled)
{
    const bool changed = cachedFollowProgressEnabled_ != enabled;
    if (stateBridge_ != nullptr) {
        stateBridge_->setFollowProgressEnabled(enabled);
    }
    if (!changed) {
        return;
    }
    if (cachedFollowProgressEnabled_ != enabled) {
        cachedFollowProgressEnabled_ = enabled;
        emit followProgressEnabledChanged();
    }
    emit followProgressToggled(enabled);
    update();
}

int TimelineItem::timelineTop() const
{
    return cachedTimelineTop_;
}

QRectF TimelineItem::noteViewportRect() const
{
    return cachedNoteViewportRect_;
}

int TimelineItem::minimumViewportHeight() const
{
    return miacode::timeline::SceneBuilder::minimumViewportHeight();
}

QString TimelineItem::hoverTooltipText() const
{
    return hoverTooltipText_;
}

QPointF TimelineItem::hoverTooltipPosition() const
{
    return hoverTooltipPosition_;
}

bool TimelineItem::isReady() const
{
    return ready_;
}

void TimelineItem::cycleZoomPreset()
{
    if (stateBridge_ == nullptr) {
        return;
    }
    const miacode::timeline::Scene state = currentSceneState();
    stateBridge_->cycleZoomPreset(
        miacode::timeline::SceneBuilder::sceneXToSecond(state, state.viewportSize.width() / 2.0));
}

void TimelineItem::stepZoomPreset(int deltaSteps)
{
    if (stateBridge_ == nullptr || deltaSteps == 0) {
        return;
    }
    const miacode::timeline::Scene state = currentSceneState();
    stateBridge_->stepZoomPreset(
        deltaSteps,
        miacode::timeline::SceneBuilder::sceneXToSecond(state, state.viewportSize.width() / 2.0));
}

void TimelineItem::setZoomScale(qreal scale)
{
    if (stateBridge_ == nullptr) {
        return;
    }
    const miacode::timeline::Scene state = currentSceneState();
    stateBridge_->setZoomScaleAnchored(
        static_cast<double>(scale),
        miacode::timeline::SceneBuilder::sceneXToSecond(state, state.viewportSize.width() / 2.0));
}

void TimelineItem::refreshTheme()
{
    cachedThemeSignature_ = 0;
    cachedThemeSignatureValid_ = false;
    sceneCache_.invalidate();
    ++appearanceRevision_;
    pendingThemeInvalidation_ = true;
    update();
}

void TimelineItem::syncSourceState()
{
    const qreal nextZoom = stateBridge_ != nullptr ? stateBridge_->zoomScale() : 0.5;
    const bool nextFollow = stateBridge_ != nullptr && stateBridge_->followPreviewEnabled();
    const bool nextViewportLock = stateBridge_ != nullptr && stateBridge_->viewportLockEnabled();
    const bool nextProgressFollow = stateBridge_ == nullptr || stateBridge_->followProgressEnabled();
    const int nextTimelineTop = stateBridge_ != nullptr ? stateBridge_->timelineTop() : 0;
    bool appearanceBumpNeeded = false;
    if (!qFuzzyCompare(cachedZoomScale_ + 1.0, nextZoom + 1.0)) {
        cachedZoomScale_ = nextZoom;
        emit zoomScaleChanged();
        appearanceBumpNeeded = true;
    }
    if (cachedFollowPreviewEnabled_ != nextFollow) {
        cachedFollowPreviewEnabled_ = nextFollow;
        emit followPreviewEnabledChanged();
        appearanceBumpNeeded = true;
    }
    if (cachedViewportLockEnabled_ != nextViewportLock) {
        cachedViewportLockEnabled_ = nextViewportLock;
        emit viewportLockEnabledChanged();
    }
    if (appearanceBumpNeeded) {
        ++appearanceRevision_;
    }
    if (cachedFollowProgressEnabled_ != nextProgressFollow) {
        cachedFollowProgressEnabled_ = nextProgressFollow;
        emit followProgressEnabledChanged();
    }
    if (cachedTimelineTop_ != nextTimelineTop) {
        cachedTimelineTop_ = nextTimelineTop;
        emit sceneMetricsChanged();
    }
    syncNoteViewportRect();
    if (!canBecomeReady()) {
        updateReadyState(false);
    }
    if (isVisible()) update();
}

void TimelineItem::syncNoteViewportRect()
{
    const QRectF nextRect = stateBridge_ != nullptr
        ? stateBridge_->noteViewportRect().intersected(boundingRect())
        : QRectF();
    if (cachedNoteViewportRect_ == nextRect) {
        return;
    }
    cachedNoteViewportRect_ = nextRect;
    emit noteViewportRectChanged();
}

void TimelineItem::updateReadyState(bool ready)
{
    if (ready_ == ready) {
        return;
    }
    ready_ = ready;
    if (ready_ && miacode::debug_options::runtimeDebugOutputEnabled()) {
        miacode::debug_log::appendLine(
            miacode::debug_log::Channel::Runtime,
            QStringLiteral("timeline/view"),
            QStringLiteral("action=ready_emitted width=%1 height=%2 dpr=%3")
                .arg(width(), 0, 'f', 2)
                .arg(height(), 0, 'f', 2)
                .arg(window() != nullptr ? window()->effectiveDevicePixelRatio() : 0.0, 0, 'f', 2)
        );
    }
    emit readyChanged();
    if (ready_) {
        emit timelineSurfaceReady();
    }
}

bool TimelineItem::canBecomeReady() const
{
    return window() != nullptr && stateBridge_ != nullptr && width() > 0.0 && height() > 0.0;
}

miacode::timeline::Scene TimelineItem::currentSceneState() const
{
    if (stateBridge_ == nullptr) {
        return miacode::timeline::Scene();
    }
    const QSize viewportSize = miacode::pixel_geometry::coveringSize(boundingRect().size());
    const int bucketSize = viewportSize.width();
    const double currentScroll = stateBridge_->horizontalScrollValue();
    const int currentScrollBucket = scrollPage(currentScroll, bucketSize);
    const SceneKey key{
        viewportSize, currentScrollBucket,
        {headerLeftLimit_, headerRightLimit_, headerMarkerLeftLimit_, headerMarkerRightLimit_},
        {appearanceRevision_, stateBridge_->layoutRevision(), stateBridge_->gridRevision(),
         stateBridge_->waveformRevision(), stateBridge_->headerRevision(),
         stateBridge_->notesRevision(), stateBridge_->overlayRevision()},
        stateBridge_->zoomScale(), stateBridge_->contentScale(),
    };
    const bool rebuildNeeded = !sceneCache_.contains(key);
    QElapsedTimer timer;
    if (rebuildNeeded) {
        timer.start();
        miacode::timeline::BuildRequest request;
        request.snapshot = stateBridge_->renderSnapshot();
        request.waveformData = stateBridge_->waveformData();
        request.muriMarkersByLocation = stateBridge_->muriMarkersByLocation();
        request.muriMarkerTooltips = stateBridge_->muriMarkerTooltips();
        request.viewportSize = viewportSize;
        request.headerLineNumberFont = stateBridge_->headerLineNumberFont();
        request.skinDirectory = stateBridge_->skinDirectory();
        request.horizontalScrollValue = currentScroll;
        // Emit a viewport of padding on each side for transform-only scrolling.
        request.horizontalCullPaddingPx = bucketSize;
        request.headerLeftLimit = headerLeftLimit_;
        request.headerRightLimit = headerRightLimit_ > 0 ? headerRightLimit_ : request.viewportSize.width();
        request.headerMarkerLeftLimit = headerMarkerLeftLimit_;
        request.headerMarkerRightLimit =
            headerMarkerRightLimit_ > 0 ? headerMarkerRightLimit_ : request.viewportSize.width();
        request.zoomScale = stateBridge_->zoomScale();
        request.contentScale = stateBridge_->contentScale();
        request.fitViewportHeight = true;
        request.waveformBrightness = stateBridge_->waveformBrightness();
        request.measureLineBrightness = stateBridge_->measureLineBrightness();
        request.playbackEntrySeconds = stateBridge_->playbackEntrySeconds();
        request.playheadSeconds = stateBridge_->playheadSeconds();
        request.cursorSeconds = stateBridge_->cursorSeconds();
        request.playheadUpperLimitSeconds = stateBridge_->playheadUpperLimitSeconds();
        request.showSlideTracks = stateBridge_->showSlideTracks();
        request.playheadIndicatorSuppressed = stateBridge_->playheadIndicatorSuppressed();
        request.dragActive = dragActive_;
        request.appearanceRevision = appearanceRevision_;
        request.layoutRevision = stateBridge_->layoutRevision();
        request.gridRevision = stateBridge_->gridRevision();
        request.waveformRevision = stateBridge_->waveformRevision();
        request.headerRevision = stateBridge_->headerRevision();
        request.notesRevision = stateBridge_->notesRevision();
        request.overlayRevision = stateBridge_->overlayRevision();
        request.overlayDynamicRevision = overlayDynamicRevisionForState(stateBridge_, dragActive_);
        sceneCache_.state = miacode::timeline::SceneBuilder::build(request);
        sceneCache_.state.page = key.page;
        sceneCache_.key = key;
    }
    if (rebuildNeeded && miacode::debug_options::runtimeDebugOutputEnabled()) {
        const qint64 elapsedMs = timer.elapsed();
        const auto decision = sceneRebuildLogWindow_.observe(
            QDateTime::currentMSecsSinceEpoch(),
            elapsedMs,
            QString::number(stateBridge_->renderSnapshot().lines.size()));
        if (decision.summary.has_value()) {
            appendSceneRebuildSummary(*decision.summary);
        }
        if (decision.emitIndividual) {
            miacode::debug_log::appendLine(
                miacode::debug_log::Channel::Runtime,
                QStringLiteral("timeline/scene"),
                QStringLiteral("action=scene_state_rebuild_begin reason=current_scene_state count=%1")
                    .arg(sceneBuilds_ + 1));
            miacode::debug_log::appendLine(
                miacode::debug_log::Channel::Runtime,
                QStringLiteral("timeline/scene"),
                QStringLiteral("action=scene_state_rebuild_end reason=current_scene_state count=%1 elapsed_ms=%2 lines=%3")
                    .arg(sceneBuilds_ + 1)
                    .arg(decision.individualElapsedMs)
                    .arg(decision.individualLastLines));
        }
    }
    if (rebuildNeeded) {
        ++sceneBuilds_;
    }
    miacode::timeline::Scene state = sceneCache_.state;
    applyDynamicSceneState(&state, stateBridge_, dragActive_);
    if (miacode::debug_options::previewWaveformAlignmentDiagnosticsEnabled()
        && miacode::debug_options::runtimeDebugOutputEnabled()) {
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        const int intervalMs = miacode::debug_options::previewWaveformAlignmentDiagnosticSampleMs();
        if (renderMapLastLogMs_ == 0 || nowMs - renderMapLastLogMs_ >= intervalMs) {
            renderMapLastLogMs_ = nowMs;
            appendTimelineRenderMapDiagnostics(
                state,
                stateBridge_,
                currentScrollBucket,
                sceneBuilds_);
        }
    }
    return state;
}

double TimelineItem::clampSceneSecond(double second) const
{
    const miacode::timeline::Scene& state = currentSceneState();
    return qBound(0.0, second, state.maxNavigableSecond);
}

double TimelineItem::scrollCenter(double horizontalScrollValue) const
{
    miacode::timeline::Scene state = currentSceneState();
    state.horizontalScrollValue = qMax(0.0, horizontalScrollValue);
    return clampSceneSecond(
        miacode::timeline::SceneBuilder::sceneXToSecond(state, state.viewportSize.width() / 2.0));
}

bool TimelineItem::playheadCentered() const
{
    const miacode::timeline::Scene state = currentSceneState();
    return qAbs(
               (stateBridge_ != nullptr ? stateBridge_->playheadSeconds() : 0.0)
               - miacode::timeline::SceneBuilder::sceneXToSecond(state, state.viewportSize.width() / 2.0))
        <= (0.5 / qMax(1.0, state.pixelsPerSecond));
}

void TimelineItem::beginKeyScroll(int direction, int key)
{
    if (direction == 0) {
        return;
    }
    keyDirection_ = direction > 0 ? 1 : -1;
    heldKey_ = key;
    keyElapsedMs_ = 0;
    keyRemainder_ = 0.0;
    keyClock_.invalidate();
}

void TimelineItem::stopKeyScroll(int key)
{
    if (key != 0 && heldKey_ != key) {
        return;
    }
    keyDirection_ = 0;
    heldKey_ = 0;
    keyElapsedMs_ = 0;
    keyRemainder_ = 0.0;
    keyClock_.invalidate();
    keyTimer_.stop();
}

QSGNode* TimelineItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data)
{
    Q_UNUSED(data);

    QElapsedTimer paintNodeTimer;
    paintNodeTimer.start();
    if (!canBecomeReady()) {
        auto* root = ensureSlotRoot(oldNode);
        updateReadyState(false);
        return root;
    }

    const QString targetSkinDirectory = stateBridge_ != nullptr ? stateBridge_->skinDirectory() : QString();
    bool resetNodeTreeBeforeTextureInvalidation =
        textures_ != nullptr && textures_->requiresReset(window(), targetSkinDirectory);

    const qreal currentDpr = window()->effectiveDevicePixelRatio();
    if (!qFuzzyCompare(cachedDevicePixelRatio_ + 1.0, currentDpr + 1.0)) {
        cachedDevicePixelRatio_ = currentDpr;
        if (!pendingDprInvalidation_) {
            ++appearanceRevision_;
        }
        pendingDprInvalidation_ = true;
    }
    if (pendingDprInvalidation_ || pendingThemeInvalidation_) {
        resetNodeTreeBeforeTextureInvalidation = true;
    }

    // Capacity flush — a runaway guard, expected never to fire in normal use. The
    // cache had no other bound: window / skin / DPR only fire on configuration
    // changes, and the theme invalidation deliberately spares the `note|` and `hold_`
    // prefixes, which are exactly the keys that grow (slide-arrow rotation is derived
    // from on-screen geometry and quantised to 0.1 degrees, so every chart contributes
    // a fresh batch that never retires — measured at ~30 per chart switch). But the
    // same capture showed paint time does not scale with cache size, so this is here
    // to bound residency in a pathological session, NOT to keep the cache small; see
    // the limits in miacode::timeline::render::TextureCache.cpp for why firing it routinely would be
    // a net loss. Routed through the same reset flag as every other invalidation so it
    // inherits the ordering contract below: node tree first, textures second.
    const bool textureCapacityFlushRequired =
        textures_ != nullptr && textures_->capacityFlushRequired();
    if (textureCapacityFlushRequired) {
        resetNodeTreeBeforeTextureInvalidation = true;
    }

    const quint64 themeSignature = timelineThemeSignatureHash();
    if (cachedThemeSignatureValid_ && cachedThemeSignature_ != themeSignature) {
        ++appearanceRevision_;
        pendingThemeInvalidation_ = true;
        resetNodeTreeBeforeTextureInvalidation = true;
    }
    cachedThemeSignature_ = themeSignature;
    cachedThemeSignatureValid_ = true;
    const miacode::timeline::Scene state = currentSceneState();

    if (resetNodeTreeBeforeTextureInvalidation && oldNode != nullptr) {
        delete oldNode;
        oldNode = nullptr;
    }
    auto* root = ensureSlotRoot(oldNode);

    textures_->setWindow(window());
    textures_->setSkinDirectory(targetSkinDirectory);
    // The capacity flush is a superset of both partial invalidations, so it wins and
    // consumes their pending flags. Checked first (rather than as a third `else if`)
    // because a theme invalidation landing in the same frame would otherwise remove
    // only the text keys, leave the cache still over its cap, and defer the real flush
    // by a frame.
    if (textureCapacityFlushRequired) {
        // The guard is expected never to fire, which is exactly why it is worth one
        // line when it does: the flush costs a node-tree teardown plus a re-upload of
        // the working set, and this line is the only thing that could later attribute
        // that hitch. Snapshot BEFORE invalidateAll() — it zeroes every count, so a
        // read afterwards would report an empty cache instead of the one that tripped
        // the cap. Render thread (appendLine is mutex-guarded + async, and the debug
        // predicate is a relaxed atomic load), same as the leak-gauge emission below.
        if (miacode::debug_options::runtimeDebugOutputEnabled()) {
            const miacode::timeline::render::CacheCapacity capacity = textures_->capacitySnapshot();
            miacode::debug_log::appendLine(
                miacode::debug_log::Channel::Runtime,
                QStringLiteral("timeline/texture_cache"),
                QStringLiteral(
                    "action=capacity_flush tex=%1 tex_bytes=%2 tex_limit=%3 tex_byte_limit=%4")
                    .arg(capacity.textureCount)
                    .arg(capacity.textureBytes)
                    .arg(capacity.textureCountLimit)
                    .arg(capacity.textureByteLimit));
        }
        textures_->invalidateAll();
        pendingDprInvalidation_ = false;
        pendingThemeInvalidation_ = false;
    } else if (pendingDprInvalidation_) {
        textures_->invalidateDprDependent();
        pendingDprInvalidation_ = false;
        pendingThemeInvalidation_ = false;
    } else if (pendingThemeInvalidation_) {
        textures_->invalidateThemeDependent();
        pendingThemeInvalidation_ = false;
    }

    if (!qFuzzyCompare(state.horizontalScrollValue + 1.0, lastPaintedHorizontalScrollValue_ + 1.0)
        && miacode::debug_options::timelineHotpathDiagnosticsEnabled()) {
        miacode::debug_log::appendLine(
            miacode::debug_log::Channel::Runtime,
            QStringLiteral("timeline/scene"),
            QStringLiteral("action=content_transform_update scroll=%1 max_scroll=%2")
                .arg(state.horizontalScrollValue, 0, 'f', 3)
                .arg(qMax(0, state.contentWidth - state.viewportSize.width())));
    }
    lastPaintedHorizontalScrollValue_ = state.horizontalScrollValue;
    int slotIndex = 0;
    updateLayerSlot(layerSlotAt(root, slotIndex++), [&](QSGNode* oldChild) {
        return gridLayer_->updateNode(oldChild, state);
    });
    updateLayerSlot(layerSlotAt(root, slotIndex++), [&](QSGNode* oldChild) {
        return headerLayer_->updateNode(oldChild, state, window());
    });
    updateLayerSlot(layerSlotAt(root, slotIndex++), [&](QSGNode* oldChild) {
        return gridLinesLayer_->updateNode(oldChild, state, window());
    });
    // Waveform-on-top — the waveform now stacks ABOVE the grid lines (and
    // lane overlays) instead of below them. It is a TRANSLUCENT filled
    // silhouette (alpha baked into timelineWaveStroke), so the bar/note lines
    // show through the waveform and the audio shape reads on top of the grid
    // without hiding it. Still BELOW note sprites + the overlay (playhead/
    // cursor) which follow.
    updateLayerSlot(layerSlotAt(root, slotIndex++), [&](QSGNode* oldChild) {
        return waveformLayer_->updateNode(oldChild, state, window());
    });
    updateLayerSlot(layerSlotAt(root, slotIndex++), [&](QSGNode* oldChild) {
        return notesLayer_->updateNode(oldChild, state, window(), textures_.get());
    });
    updateLayerSlot(layerSlotAt(root, slotIndex++), [&](QSGNode* oldChild) {
        return overlayLayer_->updateNode(oldChild, state, window(), textures_.get());
    });
    updateReadyState(true);

    const qint64 elapsedNs = paintNodeTimer.nsecsElapsed();
    ++updatePaintNodeCount_;
    // beta7 leak gauge (probe ④) — count every timeline present so the pause gauge can report how
    // many actually ran during the playback window (a stall = starved RHI deferred-release queue).
    miacode::diag::leak_gauge::noteTimelinePresent();
    updatePaintNodeSumNs_ += elapsedNs;
    if (elapsedNs > updatePaintNodeMaxNs_) updatePaintNodeMaxNs_ = elapsedNs;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (updatePaintNodeLastLogMs_ == 0) {
        updatePaintNodeLastLogMs_ = nowMs;
    } else if (nowMs - updatePaintNodeLastLogMs_ >= 1000) {
        const double avgMs = updatePaintNodeCount_ > 0
            ? static_cast<double>(updatePaintNodeSumNs_)
                / static_cast<double>(updatePaintNodeCount_) / 1.0e6
            : 0.0;
        const double maxMs =
            static_cast<double>(updatePaintNodeMaxNs_) / 1.0e6;
        miacode::debug_log::appendLine(
            miacode::debug_log::Channel::Runtime,
            QStringLiteral("timeline/scene"),
            QStringLiteral(
                "action=update_paint_node_stats samples=%1 avg_ms=%2 max_ms=%3 "
                "interval_ms=%4")
                .arg(updatePaintNodeCount_)
                .arg(avgMs, 0, 'f', 3)
                .arg(maxMs, 0, 'f', 3)
                .arg(nowMs - updatePaintNodeLastLogMs_));
        updatePaintNodeCount_ = 0;
        updatePaintNodeSumNs_ = 0;
        updatePaintNodeMaxNs_ = 0;
        updatePaintNodeLastLogMs_ = nowMs;
    }

    // beta7 leak gauge (probes 1.1 d_render / 1.2 nodes / 3.1 tex). Fires at most ONCE per pause
    // cycle — only when the GUI pause handler armed a render sample (itself gated on
    // runtimeDebugOutputEnabled). Never per-frame. Splits the per-cycle private-bytes growth into
    // the render-present window (d_render) and reports our live render-thread node + texture-cache
    // counts so a --debug reader can tell whether the 178 MB/cycle climb is OUR accumulation
    // (nodes/tex climb) or Qt-internal RHI deferred release (nodes/tex flat, private_mb climbs).
    {
        qint64 pausePrivBytes = -1;
        quint64 gaugeTxn = 0;
        if (miacode::diag::leak_gauge::takeRenderSample(&pausePrivBytes, &gaugeTxn)) {
            const qint64 presentPrivBytes = miacode::diag::processPrivateBytes();
            const qint64 gpuKb = timelineGpuProcessMemoryKb(window());
            SceneGraphStats total;
            accumulateSceneGraphStats(root, &total);
            // Per-layer breakdown (slot order matches updatePaintNode: grid, header, gridLines,
            // waveform, notes, overlay) — localises a climb to a specific layer.
            int layerNodes[kTimelineLayerSlotCount] = {0};
            qint64 layerGeomKb[kTimelineLayerSlotCount] = {0};
            for (int i = 0; i < kTimelineLayerSlotCount; ++i) {
                SceneGraphStats layerStats;
                accumulateSceneGraphStats(layerSlotAt(root, i), &layerStats);
                layerNodes[i] = layerStats.nodes;
                layerGeomKb[i] = layerStats.geomBytes / 1024;
            }
            int texCount = 0;
            int texHoldCount = 0;
            int texRotCount = 0;
            quint64 texCreateTotal = 0;
            if (textures_) {
                textures_->debugCacheStats(
                    &texCount, &texHoldCount, &texRotCount, &texCreateTotal);
            }
            miacode::debug_log::appendLine(
                miacode::debug_log::Channel::Runtime,
                QStringLiteral("timeline/leak_gauge"),
                QStringLiteral(
                    "txn=%1 priv_present_mb=%2 d_render_kb=%3 gpu_kb=%4 nodes=%5 gbytes_kb=%6 "
                    "geom_create=%7 tex=%8 tex_hold=%9 tex_rot=%10 tex_create=%11 "
                    "layer_nodes=%12 layer_gkb=%13")
                    .arg(gaugeTxn)
                    .arg(presentPrivBytes >= 0 ? presentPrivBytes / (1024 * 1024) : -1)
                    .arg((presentPrivBytes >= 0 && pausePrivBytes >= 0)
                             ? (presentPrivBytes - pausePrivBytes) / 1024
                             : 0)
                    .arg(gpuKb)
                    .arg(total.nodes)
                    .arg(total.geomBytes / 1024)
                    .arg(miacode::timeline::render::geometryCount())
                    .arg(texCount)
                    .arg(texHoldCount)
                    .arg(texRotCount)
                    .arg(texCreateTotal)
                    .arg(QStringLiteral("%1,%2,%3,%4,%5,%6")
                             .arg(layerNodes[0]).arg(layerNodes[1]).arg(layerNodes[2])
                             .arg(layerNodes[3]).arg(layerNodes[4]).arg(layerNodes[5]))
                    .arg(QStringLiteral("%1,%2,%3,%4,%5,%6")
                             .arg(layerGeomKb[0]).arg(layerGeomKb[1]).arg(layerGeomKb[2])
                             .arg(layerGeomKb[3]).arg(layerGeomKb[4]).arg(layerGeomKb[5])));
        }
    }
    return root;
}

void TimelineItem::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) {
        pendingViewportSize_ = miacode::pixel_geometry::coveringSize(newGeometry.size());
        viewportUpdatePending_ = true;
        polish();
    }
}

void TimelineItem::updatePolish()
{
    if (!viewportUpdatePending_) {
        return;
    }
    viewportUpdatePending_ = false;
    if (stateBridge_ != nullptr) {
        stateBridge_->setViewport(pendingViewportSize_);
    }
    // Fractional size changes can keep the same rounded render viewport.
    syncNoteViewportRect();
}

void TimelineItem::itemChange(ItemChange change, const ItemChangeData& value)
{
    if (change == ItemSceneChange) {
        bindRenderCadence(value.window);
    }
    QQuickItem::itemChange(change, value);
}

void TimelineItem::bindRenderCadence(QQuickWindow* window)
{
    if (boundCadenceWindow_ == window && renderCadenceConnection_) {
        return;
    }
    if (renderCadenceConnection_) {
        QObject::disconnect(renderCadenceConnection_);
        renderCadenceConnection_ = QMetaObject::Connection();
    }
    QObject::disconnect(renderFrameSampleConnection_);
    QObject::disconnect(renderFramePresentConnection_);
    QObject::disconnect(nativePresentationConnection_);
    boundCadenceWindow_ = window;
    if (window == nullptr) {
        return;
    }
    const auto presentationClock = presentationClockForWindow(window);
    const auto nativePresentation = miacode::quick::windowPresentation(window);
    nativePresentationConnection_ = QObject::connect(
        window, &QQuickWindow::afterFrameEnd, this,
        [nativePresentation, presentationClock]() {
            const auto sample = presentationClock->renderFrameSample();
            if (nativePresentation) {
                nativePresentation->observeFrame([presentationClock, sample](qint64 presentedAtNs) {
                    presentationClock->recordNativePresentation(sample, presentedAtNs);
                });
            }
        },
        Qt::DirectConnection);
    renderFrameSampleConnection_ = QObject::connect(
        window, &QQuickWindow::beforeSynchronizing, this,
        [presentationClock]() { presentationClock->beginRenderFrame(); }, Qt::DirectConnection);
    renderFramePresentConnection_ = QObject::connect(
        window, &QQuickWindow::frameSwapped, this,
        [presentationClock]() { presentationClock->framePresented(); }, Qt::DirectConnection);
    // Sample on the GUI thread for this frame. Completed frames provide the measured
    // sample-to-present latency used to project its playhead into presentation time.
    renderCadenceConnection_ = QObject::connect(
        window, &QQuickWindow::afterAnimating, this,
        [this, presentationClock]() {
            if (stateBridge_ == nullptr || !isVisible()) {
                return;
            }
            presentationClock->beginGuiFrame(stateBridge_->playbackCadenceActive());
            stateBridge_->notifyRenderCadenceTick(presentationClock->presentationLeadSeconds());
            // Keep the loop spinning for as long as playback owns the cadence. The tick above
            // normally dirties this item (renderStateChanged -> syncSourceState -> update),
            // but whether an update() issued inside afterAnimating also queues the NEXT frame
            // is a render-loop implementation detail. Asking the window directly makes the
            // continuation explicit, and it costs nothing while paused because the flag is
            // only set during playback.
            if (stateBridge_->playbackCadenceActive()) {
                if (QQuickWindow* const w = QQuickItem::window()) {
                    w->update();
                }
            }
        });
}

}  // namespace miacode::timeline::view
