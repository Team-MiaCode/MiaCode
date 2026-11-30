pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiaCode.UI

FocusScope {
    id: root
    objectName: "visualChartWorkspace"
    required property var controller
    required property var timeline
    readonly property alias previewHost: preview
    readonly property alias codeHost: code
    property bool codeOpen: false
    property real zoom: 1
    readonly property var selected: controller?.notes.find(n => n.noteId === controller.selectedNote)
    readonly property bool hasTaps: controller?.notes.some(n => n.editable) ?? false
    readonly property bool visualChartCanvas: true
    property int gridRevision: 0
    readonly property var position: {
        const revision = gridRevision
        return controller?.slotId >= 0 ? timeline?.musicalPosition(controller.slotSecond) : null
    }
    Connections {
        target: root.timeline
        function onMusicalGridChanged() { ++root.gridRevision }
    }
    onVisibleChanged: {
        codeOpen = false
        if (visible) tracks.forceActiveFocus()
    }
    function shortcut(event) {
        if (code.activeFocus || !visible || root.Window.window?.activeFocusItem instanceof TextInput) return ""
        if (event.matches(StandardKey.Undo)) return "undo"
        if (event.matches(StandardKey.Redo)) return "redo"
        if (event.modifiers !== Qt.NoModifier) return ""
        switch (event.key) {
        case Qt.Key_Delete: case Qt.Key_Backspace: return "delete"
        case Qt.Key_B: return "b"
        case Qt.Key_X: return "x"
        }
        return ""
    }
    Keys.onShortcutOverride: e => { if (shortcut(e)) e.accepted = true }
    Keys.onPressed: e => {
        const action = shortcut(e)
        if (!action) return
        e.accepted = true
        if (e.isAutoRepeat) return
        if (action === "undo" || action === "redo") controller.requestHistory(action === "redo")
        else if (action === "delete") controller.removeSelected()
        else controller.toggleModifier(action)
    }
    component Caption: Text {
        font.family: Theme.uiFont
        font.pixelSize: Theme.uiFontSize
        font.weight: Font.DemiBold
        color: Theme.colors.text.heading
        wrapMode: Text.WordWrap
        Layout.fillWidth: true
    }
    component Rule: Rectangle {
        Layout.fillWidth: true
        implicitHeight: 1
        color: Theme.separatorColor
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.panelPadding
            Caption { text: qsTrId("editor.visual_chart.mode") }
            AppButton {
                objectName: "visualCodeToggle"
                text: qsTrId(root.codeOpen ? "visual.code.hide" : "visual.code.show")
                selected: root.codeOpen
                onClicked: root.codeOpen = !root.codeOpen
            }
            AppButton {
                objectName: "visualExit"
                text: qsTrId("visual.exit")
                onClicked: root.controller.enabled = false
            }
        }
        Rule {}
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0
            ColumnLayout {
                Layout.fillWidth: true
                Layout.preferredWidth: 360
                Layout.fillHeight: true
                spacing: 0
                Caption { text: qsTrId("visual.tracks"); Layout.margins: Theme.panelPadding }
                VisualChartTracks {
                    id: tracks
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    controller: root.controller
                    timeline: root.timeline
                    rowGap: 30 * root.zoom
                    ink: Theme.colors.text.primary
                    muted: Theme.colors.text.secondary
                    lineColor: Theme.separatorColor
                    panelColor: Theme.colors.background.panel
                    accent: Theme.colors.accent.focus
                }
            }
            Rectangle { Layout.fillHeight: true; implicitWidth: 1; color: Theme.separatorColor }
            ScrollView {
                id: tools
                Layout.preferredWidth: Math.max(196, Math.min(270, root.width * 0.245))
                Layout.fillHeight: true
                clip: true
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                ColumnLayout {
                    width: tools.availableWidth - 2 * Theme.panelPadding
                    x: Theme.panelPadding
                    spacing: 7
                    Caption {
                        Layout.topMargin: Theme.panelPadding
                        text: qsTrId("visual.view")
                    }
                    Caption {
                        font.weight: Font.Normal
                        text: root.position?.bpm ? qsTrId("visual.position")
                            .arg(root.position.measure).arg(Number(root.position.beat.toFixed(2)))
                            .arg(Number(root.position.bpm.toFixed(2))) : "—"
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        AppButton {
                            text: qsTrId("visual.previous")
                            Layout.fillWidth: true
                            enabled: root.controller?.slotId > 0
                            onClicked: root.controller.seekSlot(root.controller.slotId - 1)
                        }
                        AppButton {
                            text: qsTrId("visual.next")
                            Layout.fillWidth: true
                            enabled: root.controller?.slotId >= 0 && root.controller.slotId + 1 < root.controller.slotCount
                            onClicked: root.controller.seekSlot(root.controller.slotId + 1)
                        }
                    }
                    LabeledSlider {
                        label: qsTrId("visual.zoom")
                        labelWidth: 42
                        from: 65; to: 200; stepSize: 5
                        value: root.zoom * 100
                        onMoved: value => root.zoom = value / 100
                    }
                    Rule {}
                    Caption { text: qsTrId("visual.tools") }
                    GridLayout {
                        columns: 2
                        Layout.fillWidth: true
                        Repeater {
                            model: ["Tap", "Hold", "Slide", "Touch"]
                            delegate: AppButton {
                                id: tool
                                required property int index
                                required property string modelData
                                Layout.fillWidth: true
                                Layout.preferredHeight: 55
                                Layout.maximumHeight: 55
                                enabled: index === 0
                                selected: enabled
                                Accessible.name: modelData
                                onClicked: root.controller.press(-1, 0)
                                contentItem: Column {
                                    spacing: 0
                                    Text {
                                        width: parent.width
                                        horizontalAlignment: Text.AlignHCenter
                                        text: ["●", "▮", "↗", "◇"][tool.index]
                                        color: tool.enabled ? Theme.colors.accent.focus : Theme.colors.text.disabled
                                        font.pixelSize: 21
                                    }
                                    Text {
                                        width: parent.width
                                        horizontalAlignment: Text.AlignHCenter
                                        color: tool.enabled ? Theme.colors.text.primary : Theme.colors.text.disabled
                                        text: tool.modelData + (tool.enabled ? "" : " · " + qsTrId("visual.pending"))
                                        font.pixelSize: Theme.compactFontSize
                                    }
                                }
                            }
                        }
                    }
                    Rule {}
                    RowLayout {
                        Layout.fillWidth: true
                        Caption {
                            text: root.selected ? (root.selected.editable ? qsTrId("visual.selected") : qsTrId("editor.visual_chart.readonly"))
                                                : qsTrId("visual.defaults")
                        }
                        ChromeRow {
                            visible: !!root.selected
                            text: qsTrId("visual.deselect")
                            onClicked: root.controller.press(-1, 0)
                        }
                    }
                    Repeater {
                        model: ["b", "x"]
                        delegate: AppCheckBox {
                            required property string modelData
                            Layout.fillWidth: true
                            objectName: "visualModifier_" + modelData
                            enabled: root.controller?.slotId >= 0 && (!root.selected || root.selected.editable)
                            text: qsTrId(modelData === "b" ? "visual.break" : "visual.ex")
                            checked: modelData === "b" ? (root.selected?.isBreak ?? root.controller?.defaultBreak ?? false)
                                : (root.selected?.isEx ?? root.controller?.defaultEx ?? false)
                            onClicked: root.controller.toggleModifier(modelData)
                        }
                    }
                    AppButton {
                        Layout.fillWidth: true
                        enabled: !!root.selected?.editable
                        text: qsTrId("visual.delete")
                        onClicked: root.controller.removeSelected()
                    }
                    Rule {}
                    Caption { text: qsTrId("visual.transform") }
                    Repeater {
                        model: ["mirror_lr", "mirror_ud", "rotate_cw_45", "rotate_ccw_45"]
                        delegate: AppButton {
                            required property string modelData
                            Layout.fillWidth: true
                            objectName: "visualTransform_" + modelData
                            enabled: root.hasTaps
                            text: qsTrId((modelData.startsWith("mirror_") ? "visual." : "action.transform.") + modelData)
                            onClicked: root.controller.transformSlot(modelData)
                        }
                    }
                    Item { implicitHeight: 4 }
                }
            }
            Rectangle { Layout.fillHeight: true; implicitWidth: 1; color: Theme.separatorColor }
            Item {
                id: preview
                Layout.fillWidth: true
                Layout.preferredWidth: 410
                Layout.fillHeight: true
                clip: true
            }
        }
        Rule { visible: root.codeOpen }
        FocusScope {
            id: code
            objectName: "visualCodeHost"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(270, root.height * 0.36)
            visible: root.codeOpen
            clip: true
        }
    }
}
