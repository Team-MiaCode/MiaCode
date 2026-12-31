pragma ComponentBehavior: Bound

import QtQuick
import MiaCode.UI

// Install once in each top-level window. The active window owns the key
// dispatch; the shared preferences model applies its scale to every window.
Item {
    id: root

    required property var shortcuts
    required property var preferencesModel
    property bool commandsEnabled: true

    function adjustScale(delta) {
        root.preferencesModel.uiScalePercent = Math.max(75,
            Math.min(200, root.preferencesModel.uiScalePercent + delta))
    }

    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "ui.zoom_out"
        enabled: root.commandsEnabled && !root.shortcuts.captureActive
        onActivated: root.adjustScale(-10)
    }

    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "ui.zoom_in"
        enabled: root.commandsEnabled && !root.shortcuts.captureActive
        onActivated: root.adjustScale(10)
    }

    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "ui.zoom_reset"
        enabled: root.commandsEnabled && !root.shortcuts.captureActive
        onActivated: root.preferencesModel.uiScalePercent = 100
    }
}
