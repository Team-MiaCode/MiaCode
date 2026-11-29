#include "app/ui/chrome/ShortcutBinding.h"

#include <QGuiApplication>
#include <QQuickWindow>
#include <QWheelEvent>

#include "common/InputShortcutGesture.h"

namespace miacode::ui {

ShortcutBinding::ShortcutBinding(QQuickItem* parent) : QQuickItem(parent)
{
    qGuiApp->installEventFilter(this);
    connect(this, &QQuickItem::windowChanged, this, &ShortcutBinding::sync);
    connect(this, &QQuickItem::enabledChanged, this, &ShortcutBinding::sync);
    connect(this, &ShortcutBinding::bindingChanged, this, &ShortcutBinding::sync);
}

ShortcutBinding::~ShortcutBinding()
{
    delete keyboard_;
}

void ShortcutBinding::setShortcuts(ShortcutModel* model)
{
    if (shortcuts_ == model) return;
    if (shortcuts_) disconnect(shortcuts_, nullptr, this, nullptr);
    shortcuts_ = model;
    if (model) {
        connect(model, &ShortcutModel::revisionChanged, this, &ShortcutBinding::sync);
        connect(model, &ShortcutModel::captureActiveChanged, this, &ShortcutBinding::sync);
        connect(model, &QObject::destroyed, this, &ShortcutBinding::sync);
    }
    emit bindingChanged();
}

void ShortcutBinding::setCommand(const QString& command)
{
    if (command_ == command) return;
    command_ = command;
    emit bindingChanged();
}

void ShortcutBinding::setKeyboardEnabled(bool enabled)
{
    if (keyboardEnabled_ == enabled) return;
    keyboardEnabled_ = enabled;
    emit bindingChanged();
}

void ShortcutBinding::setAutoRepeat(bool enabled)
{
    if (autoRepeat_ == enabled) return;
    autoRepeat_ = enabled;
    emit bindingChanged();
}

void ShortcutBinding::sync()
{
    if (keyboard_ && keyboard_->parent() != window()) delete keyboard_;
    if (!keyboard_ && window()) {
        keyboard_ = new QShortcut(window());
        connect(keyboard_, &QShortcut::activated, this, &ShortcutBinding::activated);
    }
    const auto gesture = input_shortcut::parseGesture(shortcuts_ ? shortcuts_->gestureText(command_) : QString());
    wheelClock_.invalidate();
    wheelRemainder_ = 0.0;
    wheel_ = gesture.isWheel() ? gesture.canonicalText : QString();
    if (keyboard_) {
        keyboard_->setKey(gesture.keySequence);
        keyboard_->setAutoRepeat(autoRepeat_);
        keyboard_->setEnabled(isEnabled() && keyboardEnabled_ && shortcuts_ && !shortcuts_->captureActive());
    }
}

bool ShortcutBinding::eventFilter(QObject* object, QEvent* event)
{
    // Consume at the window boundary, before scrolling controls receive it.
    if (event->type() != QEvent::Wheel || object != window() || !window()
        || QGuiApplication::focusWindow() != window() || !isEnabled()
        || !shortcuts_ || shortcuts_->captureActive() || wheel_.isEmpty()
        || QGuiApplication::modalWindow()) return false;
    auto* wheel = static_cast<QWheelEvent*>(event);
    if (!input_shortcut::wheelEventMatchesGesture(wheel, wheel_)) return false;
    if (!wheelClock_.isValid() || wheelClock_.elapsed() > 250 || wheel->phase() == Qt::ScrollBegin)
        wheelRemainder_ = 0.0;
    wheelClock_.restart();
    const auto angle = wheel->angleDelta();
    const auto pixel = wheel->pixelDelta();
    const int delta = !angle.isNull() ? (angle.y() != 0 ? angle.y() : angle.x())
                                     : (pixel.y() != 0 ? pixel.y() : pixel.x());
    wheelRemainder_ += qAbs(delta) / (!angle.isNull() ? 120.0 : 40.0);
    const int accumulated = static_cast<int>(wheelRemainder_);
    wheelRemainder_ -= accumulated;
    const int steps = autoRepeat_ ? accumulated : qMin(accumulated, 1);
    for (int i = 0; i < steps && isEnabled() && shortcuts_ && !shortcuts_->captureActive(); ++i)
        emit activated();
    wheel->accept();
    return true;
}

} // namespace miacode::ui
