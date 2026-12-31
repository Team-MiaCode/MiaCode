#pragma once

#include <QElapsedTimer>
#include <QtQml/qqmlregistration.h>
#include <QHash>
#include <QMetaObject>
#include <QPointer>
#include <QQuickItem>
#include <QRectF>
#include <QTimer>

#include <memory>

#include "common/LogEmissionPolicy.h"
#include "timeline/view/SceneCache.h"

class QHoverEvent;
namespace miacode::timeline::view { class State; }
namespace miacode::timeline::render { class TextureCache; }
namespace miacode::timeline::render { class GridLayer; }
namespace miacode::timeline::render { class WaveformLayer; }
namespace miacode::timeline::render { class HeaderLayer; }
namespace miacode::timeline::render { class GridLinesLayer; }
namespace miacode::timeline::render { class NotesLayer; }
namespace miacode::timeline::render { class OverlayLayer; }

namespace miacode::timeline::view {

class TimelineItem : public QQuickItem
{
    Q_OBJECT
    QML_NAMED_ELEMENT(TimelineView)
    Q_PROPERTY(QObject* stateBridge READ stateBridgeObject WRITE setStateBridgeObject NOTIFY stateBridgeChanged)
    Q_PROPERTY(int headerLeftLimit READ headerLeftLimit WRITE setHeaderLeftLimit NOTIFY headerInsetsChanged)
    Q_PROPERTY(int headerRightLimit READ headerRightLimit WRITE setHeaderRightLimit NOTIFY headerInsetsChanged)
    Q_PROPERTY(int headerMarkerLeftLimit READ headerMarkerLeftLimit WRITE setHeaderMarkerLeftLimit NOTIFY headerInsetsChanged)
    Q_PROPERTY(int headerMarkerRightLimit READ headerMarkerRightLimit WRITE setHeaderMarkerRightLimit NOTIFY headerInsetsChanged)
    Q_PROPERTY(qreal zoomScale READ zoomScale NOTIFY zoomScaleChanged)
    Q_PROPERTY(bool followPreviewEnabled READ followPreviewEnabled WRITE setFollowPreviewEnabled NOTIFY followPreviewEnabledChanged)
    Q_PROPERTY(bool viewportLockEnabled READ viewportLockEnabled WRITE setViewportLockEnabled NOTIFY viewportLockEnabledChanged)
    Q_PROPERTY(bool followProgressEnabled READ followProgressEnabled WRITE setFollowProgressEnabled NOTIFY followProgressEnabledChanged)
    Q_PROPERTY(int timelineTop READ timelineTop NOTIFY sceneMetricsChanged)
    Q_PROPERTY(QRectF noteViewportRect READ noteViewportRect NOTIFY noteViewportRectChanged)
    Q_PROPERTY(int minimumViewportHeight READ minimumViewportHeight CONSTANT)
    Q_PROPERTY(bool ready READ isReady NOTIFY readyChanged)
    Q_PROPERTY(QString hoverTooltipText READ hoverTooltipText NOTIFY hoverTooltipChanged)
    Q_PROPERTY(QPointF hoverTooltipPosition READ hoverTooltipPosition NOTIFY hoverTooltipChanged)

public:
    explicit TimelineItem(QQuickItem* parent = nullptr);
    ~TimelineItem() override;

    State* stateBridge() const;
    QObject* stateBridgeObject() const;
    void setStateBridge(State* stateBridge);
    void setStateBridgeObject(QObject* stateBridgeObject);

    int headerLeftLimit() const;
    void setHeaderLeftLimit(int value);
    int headerRightLimit() const;
    void setHeaderRightLimit(int value);
    int headerMarkerLeftLimit() const;
    void setHeaderMarkerLeftLimit(int value);
    int headerMarkerRightLimit() const;
    void setHeaderMarkerRightLimit(int value);

    qreal zoomScale() const;
    bool followPreviewEnabled() const;
    void setFollowPreviewEnabled(bool enabled);
    bool viewportLockEnabled() const;
    void setViewportLockEnabled(bool enabled);
    bool followProgressEnabled() const;
    void setFollowProgressEnabled(bool enabled);
    int timelineTop() const;
    QRectF noteViewportRect() const;
    int minimumViewportHeight() const;
    bool isReady() const;
    QString hoverTooltipText() const;
    QPointF hoverTooltipPosition() const;

    Q_INVOKABLE void cycleZoomPreset();
    Q_INVOKABLE void stepZoomPreset(int deltaSteps);
    Q_INVOKABLE void setZoomScale(qreal scale);
    Q_INVOKABLE void refreshTheme();

signals:
    void stateBridgeChanged();
    void headerInsetsChanged();
    void zoomScaleChanged();
    void followPreviewEnabledChanged();
    void viewportLockEnabledChanged();
    void followProgressEnabledChanged();
    void sceneMetricsChanged();
    void noteViewportRectChanged();
    void readyChanged();
    void hoverTooltipChanged();
    void timelineSurfaceReady();
    void playheadChanged(double second);
    void headerNavigateRequested(double second);
    void timelineWheelNavigateRequested(double second);
    void centerNavigateRequested(double second);
    void timelineDragStarted();
    void timelineDragFinished(double second);
    void timelineUserInteractionStarted();
    void followPreviewToggled(bool enabled);
    void viewportLockToggled(bool enabled);
    void followProgressToggled(bool enabled);

protected:
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* data) override;
    void updatePolish() override;
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseUngrabEvent() override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    enum class WheelScrollAxis {
        None,
        Horizontal,
        Vertical,
    };

    static constexpr int keyTickMs = 16;
    static constexpr qint64 kWheelGestureResetMs = 120;
    void syncSourceState();
    void syncNoteViewportRect();
    void updateReadyState(bool ready);
    bool canBecomeReady() const;
    miacode::timeline::Scene currentSceneState() const;
    double clampSceneSecond(double second) const;
    double scrollCenter(double horizontalScrollValue) const;
    bool playheadCentered() const;
    void finishDrag();
    void resetWheelScrollGesture();
    void beginKeyScroll(int direction, int key);
    void stopKeyScroll(int key = 0);
    void tickKeyScroll();
    void bindRenderCadence(QQuickWindow* window);
    void updateHoverTooltip(const QString& text, const QPointF& position);
    QPointer<State> stateBridge_;
    QMetaObject::Connection bridgeRenderStateConnection_;
    QMetaObject::Connection bridgePlayheadConnection_;
    // afterAnimating hook on the item's current window — the phase-locked sampling point for
    // playback. Rebound whenever the item moves between windows (ItemSceneChange).
    QMetaObject::Connection renderCadenceConnection_;
    QMetaObject::Connection renderFrameSampleConnection_;
    QMetaObject::Connection renderFramePresentConnection_;
    QMetaObject::Connection nativePresentationConnection_;
    QPointer<QQuickWindow> boundCadenceWindow_;
    int headerLeftLimit_ = 0;
    int headerRightLimit_ = 0;
    int headerMarkerLeftLimit_ = 0;
    int headerMarkerRightLimit_ = 0;
    qreal cachedZoomScale_ = 0.5;
    bool cachedFollowPreviewEnabled_ = false;
    bool cachedViewportLockEnabled_ = false;
    bool cachedFollowProgressEnabled_ = true;
    int cachedTimelineTop_ = 0;
    QRectF cachedNoteViewportRect_;
    bool ready_ = false;
    QString hoverTooltipText_;
    QPointF hoverTooltipPosition_;
    quint64 appearanceRevision_ = 0;
    qreal cachedDevicePixelRatio_ = 0.0;
    // Palette identity stays independent of scroll-window contents and marker visibility.
    quint64 cachedThemeSignature_ = 0;
    bool cachedThemeSignatureValid_ = false;
    bool pendingThemeInvalidation_ = false;
    bool pendingDprInvalidation_ = false;
    mutable SceneCache sceneCache_;
    mutable quint64 sceneBuilds_ = 0;
    mutable miacode::diagnostics::RebuildWindow sceneRebuildLogWindow_;
    // Per-second timing of updatePaintNode itself, so we can locate the
    // actual cost (currentSceneState walk, layer updateNode work, QSG
    // sync handoff). Logged once per second to avoid spamming the
    // hot path. Tells us whether a GUI-thread block is coming from this
    // updatePaintNode running long, or from the QSG infrastructure
    // surrounding it.
    mutable qint64 updatePaintNodeCount_ = 0;
    mutable qint64 updatePaintNodeSumNs_ = 0;
    mutable qint64 updatePaintNodeMaxNs_ = 0;
    mutable qint64 updatePaintNodeLastLogMs_ = 0;
    mutable qint64 renderMapLastLogMs_ = 0;
    bool dragActive_ = false;
    qreal dragStartX_ = 0.0;
    double dragStartScrollValue_ = 0.0;
    double lastPaintedHorizontalScrollValue_ = -1.0;
    WheelScrollAxis wheelScrollAxis_ = WheelScrollAxis::None;
    int wheelScrollAccumAbsX_ = 0;
    int wheelScrollAccumAbsY_ = 0;
    QElapsedTimer wheelScrollClock_;
    int keyDirection_ = 0;
    int heldKey_ = 0;
    int keyElapsedMs_ = 0;
    double keyRemainder_ = 0.0;
    QElapsedTimer keyClock_;
    QTimer keyTimer_;
    QSize pendingViewportSize_;
    bool viewportUpdatePending_ = false;
    std::unique_ptr<miacode::timeline::render::TextureCache> textures_;
    std::unique_ptr<miacode::timeline::render::GridLayer> gridLayer_;
    std::unique_ptr<miacode::timeline::render::WaveformLayer> waveformLayer_;
    std::unique_ptr<miacode::timeline::render::HeaderLayer> headerLayer_;
    std::unique_ptr<miacode::timeline::render::GridLinesLayer> gridLinesLayer_;
    std::unique_ptr<miacode::timeline::render::NotesLayer> notesLayer_;
    std::unique_ptr<miacode::timeline::render::OverlayLayer> overlayLayer_;

};

}  // namespace miacode::timeline::view
