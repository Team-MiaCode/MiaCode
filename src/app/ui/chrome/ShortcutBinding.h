#pragma once

#include <QPointer>
#include <QElapsedTimer>
#include <QQuickItem>
#include <QShortcut>
#include <QtQml/qqmlregistration.h>

#include "app/ui/chrome/ShortcutModel.h"

namespace miacode::ui {

// A command has one keyboard registration and an optional wheel gesture.
class ShortcutBinding : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(ShortcutModel* shortcuts READ shortcuts WRITE setShortcuts NOTIFY bindingChanged)
    Q_PROPERTY(QString command READ command WRITE setCommand NOTIFY bindingChanged)
    Q_PROPERTY(bool keyboardEnabled READ keyboardEnabled WRITE setKeyboardEnabled NOTIFY bindingChanged)
    Q_PROPERTY(bool autoRepeat READ autoRepeat WRITE setAutoRepeat NOTIFY bindingChanged)

public:
    explicit ShortcutBinding(QQuickItem* parent = nullptr);
    ~ShortcutBinding() override;
    ShortcutModel* shortcuts() const { return shortcuts_; }
    void setShortcuts(ShortcutModel* model);
    QString command() const { return command_; }
    void setCommand(const QString& command);
    bool keyboardEnabled() const { return keyboardEnabled_; }
    void setKeyboardEnabled(bool enabled);
    bool autoRepeat() const { return autoRepeat_; }
    void setAutoRepeat(bool enabled);

signals:
    void bindingChanged();
    void activated();

private:
    void sync();
    bool eventFilter(QObject* object, QEvent* event) override;
    QPointer<ShortcutModel> shortcuts_;
    QPointer<QShortcut> keyboard_;
    QString command_;
    QString wheel_;
    QElapsedTimer wheelClock_;
    double wheelRemainder_ = 0.0;
    bool keyboardEnabled_ = true;
    bool autoRepeat_ = true;
};

} // namespace miacode::ui
