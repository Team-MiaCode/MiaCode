pragma ComponentBehavior: Bound

import QtQuick
import MiaCode.UI
import QtQuick.Controls

// Registry commands installed on the active workbench window.
Item {
    id: root

    required property var shortcuts
    required property var commands
    required property var previewSession
    property var timelineStateBridge: null
    property var inputContext: null
    readonly property string zoomInGesture: timelineStateBridge && shortcuts.revision >= 0
        ? shortcuts.gestureText("timeline.zoom_in", "Ctrl+WheelUp") : ""
    readonly property string zoomOutGesture: timelineStateBridge && shortcuts.revision >= 0
        ? shortcuts.gestureText("timeline.zoom_out", "Ctrl+WheelDown") : ""

    function syncTimelineGestures() {
        if (timelineStateBridge) {
            const active = commandsEnabled && chartCommandsEnabled && !shortcuts.captureActive
            timelineStateBridge.setZoomWheelShortcuts(
                active ? [zoomInGesture] : [],
                active ? [zoomOutGesture] : [])
        }
    }
    onCommandsEnabledChanged: syncTimelineGestures()
    onChartCommandsEnabledChanged: syncTimelineGestures()
    onZoomInGestureChanged: syncTimelineGestures()
    onZoomOutGestureChanged: syncTimelineGestures()
    onTimelineStateBridgeChanged: syncTimelineGestures()
    Component.onCompleted: syncTimelineGestures()

    Connections {
        target: root.shortcuts
        function onCaptureActiveChanged() { root.syncTimelineGestures() }
        function onRevisionChanged() {
            root.syncTimelineGestures()
        }
    }
    // Transforms edit the chart, so they are inert without one.
    property bool commandsEnabled: true
    property bool chartCommandsEnabled: true
    property bool chartNormalizationEnabled: false
    property bool playbackCommandsEnabled: true
    property bool menuOwnsChartTransformShortcuts: false
    property bool menuOwnsPreviewRateShortcuts: false

    // A transform acts on the editor's selection, which only the editor knows.
    // Routing it through the backend meant reading a hidden widget's cursor
    // that nothing ever synced from here, so every transform found an empty
    // selection and silently did nothing.
    signal chartTransformRequested(string opId)
    signal chartNormalizationRequested()

    ShortcutBinding {
        shortcuts: root.shortcuts
        command: "editor.normalize_chart"
        enabled: root.commandsEnabled && root.chartNormalizationEnabled
            && !root.shortcuts.captureActive
        autoRepeat: false
        onActivated: root.chartNormalizationRequested()
    }

    Shortcut {
        sequence: root.timelineStateBridge && root.shortcuts.revision >= 0
            ? root.shortcuts.sequence("timeline.zoom_in") : ""
        enabled: root.commandsEnabled && root.chartCommandsEnabled
            && !root.shortcuts.captureActive
        onActivated: root.timelineStateBridge.stepZoomIn()
    }

    Shortcut {
        sequence: root.timelineStateBridge && root.shortcuts.revision >= 0
            ? root.shortcuts.sequence("timeline.zoom_out") : ""
        enabled: root.commandsEnabled && root.chartCommandsEnabled
            && !root.shortcuts.captureActive
        onActivated: root.timelineStateBridge.stepZoomOut()
    }

    Repeater {
        model: root.commands.shortcutCommandIds()
        delegate: ShortcutBinding {
            required property string modelData
            shortcuts: root.shortcuts
            command: modelData
            enabled: root.commandsEnabled && root.chartCommandsEnabled
                     && !root.shortcuts.captureActive
            keyboardEnabled: !root.menuOwnsChartTransformShortcuts
            onActivated: root.chartTransformRequested(modelData)
        }
    }

    PreviewShortcuts {
        shortcuts: root.shortcuts
        previewSession: root.previewSession
        inputContext: root.inputContext
        commandsEnabled: root.commandsEnabled
        playbackCommandsEnabled: root.playbackCommandsEnabled
        menuOwnsPreviewRateShortcuts: root.menuOwnsPreviewRateShortcuts
    }
}
