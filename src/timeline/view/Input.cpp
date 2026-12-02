#include "timeline/view/TimelineItem.h"

#include <QHoverEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QWheelEvent>

#include "common/DebugLog.h"
#include "common/DebugOptions.h"
#include "common/InputShortcutGesture.h"
#include "timeline/scene/SceneBuilder.h"
#include "timeline/view/State.h"

namespace miacode::timeline::view {

namespace {

double heldRate(double heldSeconds, double maxPlaybackRate)
{
    if (heldSeconds <= 0.0) {
        return 1.0;
    }
    const double accelerated = 1.0 + heldSeconds;
    return accelerated > maxPlaybackRate ? maxPlaybackRate : accelerated;
}

int dominantAxisDelta(const QPoint& delta)
{
    if (delta.x() == 0) {
        return delta.y();
    }
    if (delta.y() == 0) {
        return delta.x();
    }
    return qAbs(delta.x()) >= qAbs(delta.y()) ? delta.x() : delta.y();
}

void logInteraction(const QString& action, const QString& payload = QString())
{
    if (!miacode::debug_options::runtimeDebugOutputEnabled()) {
        return;
    }
    QString text = QStringLiteral("action=%1").arg(action);
    if (!payload.trimmed().isEmpty()) {
        text += QStringLiteral(" ") + payload.trimmed();
    }
    miacode::debug_log::appendLine(
        miacode::debug_log::Channel::Runtime,
        QStringLiteral("timeline/interaction"),
        text
    );
}

}  // namespace

void TimelineItem::mousePressEvent(QMouseEvent* event)
{
    if (event == nullptr || event->button() != Qt::LeftButton) {
        QQuickItem::mousePressEvent(event);
        return;
    }
    forceActiveFocus(Qt::MouseFocusReason);
    const miacode::timeline::Scene state = currentSceneState();
    const double clickSecond = clampSceneSecond(
        miacode::timeline::SceneBuilder::sceneXToSecond(state, event->position().x()));
    // The number strip is the timeline's navigation area.
    const QRectF headerRect(
        state.timelineLeft,
        0.0,
        width() - state.timelineLeft,
        static_cast<qreal>(state.timelineTop));
    const QRectF bodyRect(state.timelineLeft, state.timelineTop, width() - state.timelineLeft, state.timelineHeight);
    if (headerRect.contains(event->position())) {
        emit timelineUserInteractionStarted();
        emit headerNavigateRequested(clickSecond);
        event->accept();
        return;
    }
    if (!bodyRect.contains(event->position())) {
        QQuickItem::mousePressEvent(event);
        return;
    }
    if (event->modifiers().testFlag(Qt::ControlModifier) || event->modifiers().testFlag(Qt::MetaModifier)) {
        emit timelineUserInteractionStarted();
        emit headerNavigateRequested(clickSecond);
        event->accept();
        return;
    }

    emit timelineUserInteractionStarted();
    if (followProgressEnabled() && !playheadCentered()) {
        const double centerSecond = scrollCenter(
            stateBridge_ != nullptr ? stateBridge_->horizontalScrollValue() : 0.0);
        emit centerNavigateRequested(centerSecond);
    }
    dragActive_ = true;
    dragStartX_ = event->position().x();
    dragStartScrollValue_ = stateBridge_ != nullptr ? stateBridge_->horizontalScrollValue() : 0.0;
    logInteraction(
        QStringLiteral("drag_begin"),
        QString("x=%1 scroll_start=%2")
            .arg(dragStartX_)
            .arg(dragStartScrollValue_));
    if (stateBridge_ != nullptr) {
        stateBridge_->focusPlayhead(false);
        if (followProgressEnabled()) {
            stateBridge_->suppressPlayheadIndicator();
        }
    }
    emit timelineDragStarted();
    update();
    event->accept();
}

void TimelineItem::mouseMoveEvent(QMouseEvent* event)
{
    if (event == nullptr || !dragActive_ || stateBridge_ == nullptr) {
        QQuickItem::mouseMoveEvent(event);
        return;
    }
    const double newScroll =
        dragStartScrollValue_ - (event->position().x() - dragStartX_);
    stateBridge_->setHorizontalScrollValue(newScroll);
    const double centerSecond = scrollCenter(stateBridge_->horizontalScrollValue());
    if (followProgressEnabled()) {
        emit centerNavigateRequested(centerSecond);
    }
    event->accept();
}

void TimelineItem::hoverMoveEvent(QHoverEvent* event)
{
    if (event == nullptr || window() == nullptr) {
        QQuickItem::hoverMoveEvent(event);
        return;
    }
    const miacode::timeline::Scene state = currentSceneState();
    QPointF hitPosition = event->position();
    hitPosition.rx() += state.horizontalScrollValue;
    QString tooltipText;
    for (const auto& glyph : state.muriDots) {
        if (!glyph.tooltipText.isEmpty() && glyph.rect.contains(hitPosition)) {
            tooltipText = glyph.tooltipText;
            break;
        }
    }
    updateHoverTooltip(tooltipText, event->position());
    QQuickItem::hoverMoveEvent(event);
}

void TimelineItem::hoverLeaveEvent(QHoverEvent* event)
{
    updateHoverTooltip(QString(), hoverTooltipPosition_);
    QQuickItem::hoverLeaveEvent(event);
}

void TimelineItem::updateHoverTooltip(const QString& text, const QPointF& position)
{
    if (hoverTooltipText_ == text && hoverTooltipPosition_ == position) {
        return;
    }
    hoverTooltipText_ = text;
    hoverTooltipPosition_ = position;
    emit hoverTooltipChanged();
}

void TimelineItem::finishDrag()
{
    if (!dragActive_) {
        return;
    }
    dragActive_ = false;
    const double scrollValue = stateBridge_ != nullptr ? stateBridge_->horizontalScrollValue() : 0.0;
    const double centerSecond = scrollCenter(scrollValue);
    logInteraction(
        QStringLiteral("drag_end"),
        QString("scroll=%1 center_second=%2")
            .arg(scrollValue, 0, 'f', 3)
            .arg(centerSecond, 0, 'f', 6));
    emit timelineDragFinished(centerSecond);
    // Publish the final seek before replacing the fixed drag indicator with the playhead.
    if (stateBridge_ != nullptr && followProgressEnabled()) {
        stateBridge_->restorePlayheadIndicator(true);
    }
    update();
}

void TimelineItem::resetWheelScrollGesture()
{
    wheelScrollAxis_ = WheelScrollAxis::None;
    wheelScrollAccumAbsX_ = 0;
    wheelScrollAccumAbsY_ = 0;
}

void TimelineItem::mouseReleaseEvent(QMouseEvent* event)
{
    if (event != nullptr && event->button() == Qt::LeftButton && dragActive_) {
        finishDrag();
        event->accept();
        return;
    }
    QQuickItem::mouseReleaseEvent(event);
}

void TimelineItem::mouseUngrabEvent()
{
    if (dragActive_) {
        finishDrag();
    }
    QQuickItem::mouseUngrabEvent();
}

void TimelineItem::wheelEvent(QWheelEvent* event)
{
    if (event == nullptr || stateBridge_ == nullptr) {
        QQuickItem::wheelEvent(event);
        return;
    }

    const Qt::ScrollPhase phase = event->phase();
    if (phase == Qt::ScrollBegin) {
        resetWheelScrollGesture();
    } else if (phase == Qt::NoScrollPhase
               && (!wheelScrollClock_.isValid() || wheelScrollClock_.elapsed() > kWheelGestureResetMs)) {
        resetWheelScrollGesture();
    }

    const QPoint angleDelta = event->angleDelta();
    const QPoint pixelDelta = event->pixelDelta();
    if (angleDelta.isNull() && pixelDelta.isNull()) {
        if (phase == Qt::ScrollEnd) {
            resetWheelScrollGesture();
        }
        QQuickItem::wheelEvent(event);
        return;
    }

    const bool zoomInWheel = miacode::input_shortcut::wheelEventMatchesAnyGesture(
        event,
        stateBridge_->zoomInWheelShortcuts());
    const bool zoomOutWheel = miacode::input_shortcut::wheelEventMatchesAnyGesture(
        event,
        stateBridge_->zoomOutWheelShortcuts());
    if (zoomInWheel || zoomOutWheel) {
        resetWheelScrollGesture();
        const int zoomDelta = !angleDelta.isNull()
            ? dominantAxisDelta(angleDelta)
            : dominantAxisDelta(pixelDelta);
        logInteraction(
            QStringLiteral("wheel_zoom"),
            QString("delta=%1 modifiers=%2 scroll_before=%3")
                .arg(zoomDelta)
                .arg(static_cast<int>(event->modifiers()))
                .arg(stateBridge_->horizontalScrollValue(), 0, 'f', 3));
        const miacode::timeline::Scene state = currentSceneState();
        const int steps = qMax(1, qAbs(qRound(static_cast<double>(zoomDelta) / 120.0)))
            * (zoomInWheel ? 1 : -1);
        stateBridge_->stepZoomPreset(
            steps,
            miacode::timeline::SceneBuilder::sceneXToSecond(state, state.viewportSize.width() / 2.0));
        event->accept();
        return;
    }

    // Prefer pixel deltas for phased touch/trackpad scrolls and fall back to angle deltas for mice.
    const bool usePixelDelta = !pixelDelta.isNull()
        && (phase != Qt::NoScrollPhase || angleDelta.isNull());
    const QPoint rawDelta = usePixelDelta ? pixelDelta : angleDelta;
    const int absX = qAbs(rawDelta.x());
    const int absY = qAbs(rawDelta.y());
    const int lockThreshold = usePixelDelta ? 4 : 24;

    wheelScrollClock_.restart();
    if (wheelScrollAxis_ == WheelScrollAxis::None) {
        wheelScrollAccumAbsX_ += absX;
        wheelScrollAccumAbsY_ += absY;
        if (wheelScrollAccumAbsX_ >= lockThreshold || wheelScrollAccumAbsY_ >= lockThreshold) {
            wheelScrollAxis_ = wheelScrollAccumAbsX_ >= wheelScrollAccumAbsY_
                ? WheelScrollAxis::Horizontal
                : WheelScrollAxis::Vertical;
        }
    } else if (phase != Qt::ScrollMomentum) {
        // Allow deliberate axis changes during active contact while ignoring minor orthogonal drift.
        if (wheelScrollAxis_ == WheelScrollAxis::Vertical
            && absX >= lockThreshold
            && absX >= absY * 2) {
            wheelScrollAxis_ = WheelScrollAxis::Horizontal;
            wheelScrollAccumAbsX_ = absX;
            wheelScrollAccumAbsY_ = absY;
        } else if (wheelScrollAxis_ == WheelScrollAxis::Horizontal
                   && absY >= lockThreshold * 2
                   && absY >= absX * 3) {
            wheelScrollAxis_ = WheelScrollAxis::Vertical;
            wheelScrollAccumAbsX_ = absX;
            wheelScrollAccumAbsY_ = absY;
        }
    }

    int axisDelta = 0;
    const char* axisLabel = "horizontal";
    if (wheelScrollAxis_ == WheelScrollAxis::Horizontal) {
        axisDelta = rawDelta.x();
        axisLabel = "horizontal";
    } else if (wheelScrollAxis_ == WheelScrollAxis::Vertical) {
        axisDelta = rawDelta.y();
        axisLabel = "vertical";
    } else if (absX >= absY) {
        axisDelta = rawDelta.x();
        axisLabel = "horizontal";
    } else {
        axisDelta = rawDelta.y();
        axisLabel = "vertical";
    }

    if (phase == Qt::ScrollEnd) {
        resetWheelScrollGesture();
    }

    if (axisDelta == 0) {
        event->accept();
        return;
    }

    // Scrolling leaves keyboard focus where it is, usually the chart editor.
    logInteraction(
        QStringLiteral("wheel_scroll"),
        QString("axis=%1 delta=%2 dx=%3 dy=%4 pixel=%5 modifiers=%6 scroll_before=%7")
            .arg(QLatin1String(axisLabel))
            .arg(axisDelta)
            .arg(rawDelta.x())
            .arg(rawDelta.y())
            .arg(usePixelDelta ? 1 : 0)
            .arg(static_cast<int>(event->modifiers()))
            .arg(stateBridge_->horizontalScrollValue(), 0, 'f', 3));

    emit timelineUserInteractionStarted();
    stateBridge_->focusPlayhead(false);
    const double scrollDelta = usePixelDelta
        ? static_cast<double>(axisDelta)
        : static_cast<double>(axisDelta) / 2.0;
    stateBridge_->setHorizontalScrollValue(stateBridge_->horizontalScrollValue() - scrollDelta);
    const double centerSecond = scrollCenter(stateBridge_->horizontalScrollValue());
    logInteraction(
        QStringLiteral("wheel_scroll_applied"),
        QString("scroll_after=%1 center_second=%2")
            .arg(stateBridge_->horizontalScrollValue(), 0, 'f', 3)
            .arg(centerSecond, 0, 'f', 6));
    if (followProgressEnabled()) {
        emit timelineWheelNavigateRequested(centerSecond);
    }
    event->accept();
}

void TimelineItem::keyPressEvent(QKeyEvent* event)
{
    if (event != nullptr
        && stateBridge_ != nullptr
        && event->modifiers() == Qt::NoModifier
        && (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
        const int direction = event->key() == Qt::Key_Left ? -1 : 1;
        if (!event->isAutoRepeat()) {
            emit timelineUserInteractionStarted();
            if (followProgressEnabled() && !playheadCentered()) {
                emit centerNavigateRequested(scrollCenter(stateBridge_->horizontalScrollValue()));
            }
            beginKeyScroll(direction, event->key());
            keyElapsedMs_ = 0;
            keyClock_.restart();
            keyTimer_.start();
        }
        event->accept();
        return;
    }
    QQuickItem::keyPressEvent(event);
}

void TimelineItem::keyReleaseEvent(QKeyEvent* event)
{
    if (event != nullptr
        && !event->isAutoRepeat()
        && event->key() == heldKey_) {
        stopKeyScroll(event->key());
        event->accept();
        return;
    }
    QQuickItem::keyReleaseEvent(event);
}

void TimelineItem::tickKeyScroll()
{
    if (!hasActiveFocus() || !window() || !window()->isActive()) {
        stopKeyScroll();
        return;
    }
    if (stateBridge_ == nullptr
        || keyDirection_ == 0
        || heldKey_ == 0
        || !keyClock_.isValid()) {
        return;
    }
    const int elapsedMs = static_cast<int>(keyClock_.elapsed());
    const int deltaMs = keyElapsedMs_ > 0
        ? (elapsedMs - keyElapsedMs_)
        : keyTickMs;
    keyElapsedMs_ = elapsedMs;
    const miacode::timeline::Scene state = currentSceneState();
    const double heldSeconds = static_cast<double>(elapsedMs) / 1000.0;
    const double totalPixelDelta =
        (((static_cast<double>(deltaMs > 0 ? deltaMs : 1) / 1000.0)
          * heldRate(heldSeconds, qMax(0.0, stateBridge_->zoomScale() * 2.0))
          * state.pixelsPerSecond * keyDirection_))
        + keyRemainder_;
    const int pixelDelta = qRound(totalPixelDelta);
    keyRemainder_ = totalPixelDelta - static_cast<double>(pixelDelta);
    if (pixelDelta != 0) {
        stateBridge_->setHorizontalScrollValue(stateBridge_->horizontalScrollValue() + pixelDelta);
        if (followProgressEnabled()) {
            emit centerNavigateRequested(scrollCenter(stateBridge_->horizontalScrollValue()));
        }
        logInteraction(
            QStringLiteral("held_key_scroll"),
            QString("direction=%1 pixel_delta=%2 scroll=%3")
                .arg(keyDirection_)
                .arg(pixelDelta)
                .arg(stateBridge_->horizontalScrollValue(), 0, 'f', 3));
    }
}

}  // namespace miacode::timeline::view
