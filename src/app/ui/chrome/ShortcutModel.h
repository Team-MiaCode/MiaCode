#pragma once

#include <QObject>
#include <QVariant>
#include <QVariantList>
#include <QString>
#include <QStringList>

namespace miacode::ui {

class ShortcutRegistry;

// Registry bindings, capture state and platform display text for QML.
class ShortcutModel final : public QObject
{
    Q_OBJECT
    // Bumped when the registry reloads, so every QML binding that resolved a
    // sequence re-evaluates after the user edits their shortcuts.
    Q_PROPERTY(qulonglong revision READ revision NOTIFY revisionChanged)
    Q_PROPERTY(bool captureActive READ captureActive WRITE setCaptureActive NOTIFY captureActiveChanged)

public:
    explicit ShortcutModel(QObject* parent = nullptr);
    explicit ShortcutModel(ShortcutRegistry& registry, QObject* parent = nullptr);

    qulonglong revision() const;
    bool captureActive() const;
    void setCaptureActive(bool active);

    // A typed QKeySequence for Qt bindings, or an empty string when unbound.
    Q_INVOKABLE QVariant sequence(const QString& id, const QString& fallback = QString()) const;
    // Unlike sequence(), this preserves wheel gestures for non-keyboard consumers.
    Q_INVOKABLE QString gestureText(const QString& id, const QString& fallback = QString()) const;
    // True when another editable command starts with, or is a prefix of, this binding.
    // Qt would treat both as ambiguous and run neither.
    Q_INVOKABLE bool overlapsOtherShortcut(const QString& id) const;
    // Platform spelling for menu rows and tooltips.
    Q_INVOKABLE QString displayText(const QString& id, const QString& fallback = QString()) const;
    // Preferences spelling of a portable binding, such as a key just recorded:
    // the platform text, with "+" after each macOS modifier symbol ("⌘+C").
    Q_INVOKABLE QString nativeText(const QString& shortcutText) const;
    Q_INVOKABLE QString reservedShortcutOwner(const QString& shortcutText) const;
    Q_INVOKABLE QString standardDisplayText(int standardKey) const;
    Q_INVOKABLE void reload();

    // Shortcut editing. editableShortcuts() returns one row per command. Assigning or
    // resetting a binding unbinds every other command that overlaps it.
    Q_INVOKABLE QVariantList editableShortcuts() const;
    Q_INVOKABLE bool setShortcutText(const QString& id, const QString& shortcutText);
    Q_INVOKABLE bool acceptsModifierKey(const QString& id) const;
    Q_INVOKABLE bool acceptsWheel(const QString& id) const;
    Q_INVOKABLE bool unbindShortcut(const QString& id);
    Q_INVOKABLE void resetShortcut(const QString& id);
    Q_INVOKABLE void resetAllShortcuts();
    // Converts a captured key or wheel event into Qt's portable storage syntax.
    Q_INVOKABLE QString shortcutTextForKeyEvent(int key, int modifiers) const;
    Q_INVOKABLE QString shortcutTextForWheelEvent(int deltaY, int deltaX, int modifiers) const;

signals:
    void revisionChanged();
    void captureActiveChanged();

private:
    void publishRevision();
    void releaseOverlaps(const QString& id);
    ShortcutRegistry& registry_;
    qulonglong revision_ = 1;
    bool captureActive_ = false;
};

} // namespace miacode::ui
