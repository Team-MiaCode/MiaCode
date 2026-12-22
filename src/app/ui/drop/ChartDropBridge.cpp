#include "app/ui/drop/ChartDropBridge.h"

#include "core/chart/ChartAssetPaths.h"

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFileInfo>
#include <QMimeData>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include <utility>

namespace miacode::ui {

namespace {

constexpr int kDragLeaveDelayMs = 160;

}

ChartDropBridge::ChartDropBridge(QObject& window,
                                       std::function<void()> enableDropTarget,
                                       Submit submit,
                                       Completion completion,
                                       QObject* parent)
    : QObject(parent)
    , window_(&window)
    , enableDropTarget_(std::move(enableDropTarget))
    , submit_(std::move(submit))
    , completion_(std::move(completion))
    , leaveTimer_(new QTimer(this))
{
    leaveTimer_->setSingleShot(true);
    leaveTimer_->setInterval(kDragLeaveDelayMs);
    connect(leaveTimer_, &QTimer::timeout, this, [this]() {
        setDragState(false);
    });
    if (enableDropTarget_) {
        enableDropTarget_();
    }
    window.installEventFilter(this);
}

ChartDropBridge::~ChartDropBridge()
{
    release();
}

bool ChartDropBridge::chartDocumentDrag() const
{
    return acceptedPaths_.size() == 1
        && miacode::chart_assets::isChartDocumentPath(acceptedPaths_.constFirst());
}

QStringList ChartDropBridge::supportedPaths(const QMimeData* mimeData) const
{
    QStringList paths;
    if (mimeData == nullptr || !mimeData->hasUrls()) {
        return paths;
    }
    for (const QUrl& url : mimeData->urls()) {
        if (!url.isLocalFile()) {
            continue;
        }
        const QString path = QFileInfo(url.toLocalFile()).absoluteFilePath();
        if (!miacode::chart_assets::isChartDocumentPath(path)
            && !miacode::chart_assets::isSupportedTrackFilePath(path)) {
            continue;
        }
        if (!paths.contains(path, Qt::CaseInsensitive)) {
            paths.append(path);
        }
    }
    if (paths.size() != 1) {
        return {};
    }
    return paths;
}

void ChartDropBridge::setDragState(bool active, const QStringList& paths)
{
    const bool pathsChanged = acceptedPaths_ != paths;
    const bool activeChanged = dragActive_ != active;
    dragActive_ = active;
    acceptedPaths_ = paths;
    if (pathsChanged) {
        const QPointer<ChartDropBridge> guard(this);
        emit acceptedPathsChanged();
        if (!guard) return;
    }
    if (activeChanged) {
        emit dragActiveChanged();
    }
}

void ChartDropBridge::scheduleDragLeave()
{
    if (leaveTimer_ != nullptr) {
        leaveTimer_->start();
    }
}

void ChartDropBridge::clearDragLeaveTimer()
{
    if (leaveTimer_ != nullptr) {
        leaveTimer_->stop();
    }
}

void ChartDropBridge::submitDrop(const QStringList& paths)
{
    const QPointer<ChartDropBridge> guard(this);
    clearDragLeaveTimer();
    setDragState(false);
    if (!guard || released_) return;
    if (busy_) {
        emit dropBusy();
        return;
    }

    busy_ = true;
    const quint64 requestId = ++nextRequestId_;
    const quint64 requestGeneration = generation_;
    activeRequestId_ = requestId;
    emit busyChanged();
    if (!guard || released_) return;
    const auto finished = [guard, requestId, requestGeneration](const ChartDropResult& result) {
        if (!guard || guard->released_ || !guard->busy_
            || guard->activeRequestId_ != requestId || guard->generation_ != requestGeneration) {
            return;
        }
        guard->busy_ = false;
        guard->activeRequestId_ = 0;
        emit guard->busyChanged();
        if (!guard || guard->released_) return;
        // A synchronous completion may close the window and destroy its bridge.
        const auto completion = guard->completion_;
        if (completion) completion(result);
        if (guard && !guard->released_) {
            emit guard->dropCompleted(result);
        }
    };

    const auto submit = submit_;
    if (!submit) {
        finished(ChartDropResult{requestId, requestGeneration, true, true, false, 0, 1, {}});
        return;
    }
    submit(paths, requestId, requestGeneration, finished);
}

bool ChartDropBridge::eventFilter(QObject* watched, QEvent* event)
{
    if (released_ || watched != window_ || event == nullptr) {
        return QObject::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::MouseButtonPress: {
        auto* window = qobject_cast<QQuickWindow*>(window_.data());
        if (window != nullptr && window->property("sourceEditorFocused").toBool()
            && !window->property("sourceEditorOverlayHeld").toBool()) {
            if (QQuickItem* focus = window->activeFocusItem()) {
                const QPointF scene = static_cast<QMouseEvent*>(event)->scenePosition();
                if (!focus->contains(focus->mapFromScene(scene))) {
                    focus->setFocus(false);
                }
            }
        }
        return false;
    }
    case QEvent::DragLeave:
        scheduleDragLeave();
        return false;
    case QEvent::DragEnter:
    case QEvent::DragMove: {
        const auto* dropEvent = static_cast<const QDropEvent*>(event);
        const QStringList paths = supportedPaths(dropEvent->mimeData());
        if (paths.isEmpty()) {
            scheduleDragLeave();
            return false;
        }
        clearDragLeaveTimer();
        setDragState(true, paths);
        static_cast<QDropEvent*>(event)->acceptProposedAction();
        return true;
    }
    case QEvent::Drop: {
        const auto* dropEvent = static_cast<const QDropEvent*>(event);
        const QStringList paths = supportedPaths(dropEvent->mimeData());
        if (paths.isEmpty()) {
            scheduleDragLeave();
            return false;
        }
        if (busy_) {
            const QPointer<ChartDropBridge> guard(this);
            event->ignore();
            setDragState(false);
            if (guard && !guard->released_) emit guard->dropBusy();
            return true;
        }
        static_cast<QDropEvent*>(event)->acceptProposedAction();
        submitDrop(paths);
        return true;
    }
    default:
        return QObject::eventFilter(watched, event);
    }
}

void ChartDropBridge::release()
{
    if (released_) {
        return;
    }
    released_ = true;
    ++generation_;
    clearDragLeaveTimer();
    if (window_ != nullptr) {
        window_->removeEventFilter(this);
    }
    submit_ = {};
    completion_ = {};
    const bool wasBusy = busy_;
    busy_ = false;
    activeRequestId_ = 0;
    const QPointer<ChartDropBridge> guard(this);
    setDragState(false);
    if (guard && wasBusy) emit guard->busyChanged();
}

} // namespace miacode::ui
