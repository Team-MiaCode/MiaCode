pragma ComponentBehavior: Bound

import QtQuick
import MiaCode.UI

// Install in each workbench window; each instance uses the shared registry.
Item {
    id: root
    required property var shortcuts
    required property var previewSession
    property var inputContext: null
    property bool commandsEnabled: true
    property bool playbackCommandsEnabled: true
    property bool menuOwnsPreviewRateShortcuts: false

    // Preview commands bind straight to the preview session instead of going
    // through the backend command table.
    // Runtime owns the stop/start decision, including pending startup.
    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "preview.stop_or_play"
        enabled: root.commandsEnabled && root.playbackCommandsEnabled
                 && !root.shortcuts.captureActive
        autoRepeat: false
        onActivated: root.previewSession.stopOrPlay()
    }

    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "preview.play_pause_global"
        enabled: root.commandsEnabled && root.playbackCommandsEnabled
                 && !root.shortcuts.captureActive
        autoRepeat: false
        onActivated: root.previewSession.togglePlayback()
    }

    // Defaults to plain Space, so it must stay out of typing, menus and dialogs.
    // Another command on the same keys wins instead of making Qt drop both.
    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "preview.play_pause_non_text"
        enabled: root.commandsEnabled && root.playbackCommandsEnabled
                 && !root.shortcuts.captureActive
                 && (!root.inputContext || root.inputContext.nonTextCommandsAllowed)
                 && root.shortcuts.revision >= 0
                 && !root.shortcuts.overlapsOtherShortcut("preview.play_pause_non_text")
        autoRepeat: false
        onActivated: root.previewSession.togglePlayback()
    }

    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "preview.speed_down"
        enabled: root.commandsEnabled && root.playbackCommandsEnabled
                 && !root.shortcuts.captureActive
        keyboardEnabled: !root.menuOwnsPreviewRateShortcuts
        onActivated: root.previewSession.adjustRate(-1)
    }

    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "preview.speed_up"
        enabled: root.commandsEnabled && root.playbackCommandsEnabled
                 && !root.shortcuts.captureActive
        keyboardEnabled: !root.menuOwnsPreviewRateShortcuts
        onActivated: root.previewSession.adjustRate(1)
    }
}
