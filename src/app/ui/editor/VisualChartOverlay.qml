pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: root
    objectName: "visualChartOverlay"
    readonly property bool visualChartCanvas: true
    required property var controller
    required property real layoutScale
    readonly property rect field: controller?.playfield(Qt.size(width, height), layoutScale) ?? Qt.rect(0, 0, 0, 0)
    readonly property var slotNotes: controller?.notes ?? []
    readonly property real badgeSize: Math.max(14, Math.min(34, field.width * 0.066))
    readonly property var selected: slotNotes.find(n => n.noteId === controller?.selectedNote)
    readonly property color ink: "#f5fbff"
    readonly property color accent: "#71e1cf"
    readonly property color muted: "#b6bdc6"

    function center(key, pad) {
        return controller?.targetCenter(field, key, pad) ?? Qt.point(0, 0)
    }

    // Keep stacked taps and shared slide heads individually selectable.
    function noteCenter(index) {
        const n = slotNotes[index]
        const p = center(n.key, n.touchPad)
        const siblings = slotNotes.filter(s => s.key === n.key && s.touchPad === n.touchPad)
        const offset = (siblings.findIndex(s => s.noteId === n.noteId) - (siblings.length - 1) / 2) * badgeSize
        const dx = p.x - field.x - field.width / 2
        const dy = p.y - field.y - field.height / 2
        const radius = Math.hypot(dx, dy)
        return radius > 0 ? Qt.point(p.x - offset * dy / radius, p.y + offset * dx / radius)
                          : Qt.point(p.x + offset, p.y)
    }

    Repeater {
        model: root.controller?.slotId >= 0 ? 8 : 0
        delegate: Rectangle {
            required property int index
            readonly property point at: root.center(index + 1, "")
            x: at.x - width / 2
            y: at.y - height / 2
            width: root.badgeSize
            height: width
            radius: width / 2
            color: "#8022313a"
            border.color: "#98dae4ea"
            Text { anchors.centerIn: parent; text: parent.index + 1; color: root.ink; font.pixelSize: root.badgeSize * 0.47 }
        }
    }

    Repeater {
        id: markers
        model: root.slotNotes
        delegate: Rectangle {
            id: badge
            required property int index
            required property var modelData
            readonly property point at: root.noteCenter(index)
            readonly property bool selected: root.controller?.selectedNote === modelData.noteId
            x: at.x - width / 2
            y: at.y - height / 2
            width: root.badgeSize
            height: width
            radius: modelData.editable ? width / 2 : width * 0.2
            color: modelData.editable ? "#184943" : "#363d45"
            border.width: selected ? 3 : 1
            border.color: selected ? root.ink : modelData.editable ? root.accent : root.muted
            Text {
                anchors.centerIn: parent
                text: badge.modelData.touchPad || (badge.modelData.key || "?")
                color: root.ink
                font.bold: true
                font.pixelSize: root.badgeSize * 0.46
            }
        }
    }

    Rectangle {
        visible: root.controller?.dragKey > 0
        readonly property point at: root.center(root.controller?.dragKey ?? 0, "")
        x: at.x - width / 2
        y: at.y - height / 2
        width: root.badgeSize * 1.2
        height: width
        radius: width / 2
        color: "#6871e1cf"
        border.width: 2
        border.color: root.accent
    }

    Rectangle {
        visible: !!root.selected
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 6
        width: status.implicitWidth + 14
        height: status.implicitHeight + 6
        radius: 4
        color: "#d421292d"
        Text {
            id: status
            anchors.centerIn: parent
            color: root.ink
            text: root.selected ? (root.selected.editable
                ? "Tap " + root.selected.key + (root.selected.isBreak ? " · Break" : "") + (root.selected.isEx ? " · Ex" : "")
                : qsTrId("editor.visual_chart.readonly") + " · " + (root.selected.kind || "?")) : ""
        }
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        hoverEnabled: true
        preventStealing: true
        property point down
        property bool moved: false
        property int downNote: -1
        onPressed: mouse => {
            if (mouse.button !== Qt.LeftButton) return
            root.forceActiveFocus()
            down = Qt.point(mouse.x, mouse.y)
            moved = false
            downNote = -1
            for (let i = markers.count - 1; i >= 0; --i) {
                const badge = markers.itemAt(i)
                if (badge && badge.contains(badge.mapFromItem(root, down))) {
                    downNote = badge.modelData.noteId
                    break
                }
            }
            root.controller?.press(downNote, root.controller.ringKey(root.field, down))
        }
        onPositionChanged: mouse => {
            if (!(pressedButtons & Qt.LeftButton)) return
            const p = Qt.point(mouse.x, mouse.y)
            moved = moved || Math.hypot(p.x - down.x, p.y - down.y) >= Qt.styleHints.startDragDistance
            if (moved) root.controller?.move(root.controller.ringKey(root.field, p))
        }
        onReleased: mouse => {
            if (mouse.button === Qt.LeftButton)
                root.controller?.release(!moved && downNote >= 0 ? 0
                    : root.controller.ringKey(root.field, Qt.point(mouse.x, mouse.y)))
        }
        onCanceled: root.controller?.cancelGesture()
    }

    function editKey(event) {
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
    Keys.onShortcutOverride: event => { if (editKey(event)) event.accepted = true }
    Keys.onPressed: event => {
        const op = editKey(event)
        if (!op) return
        event.accepted = true
        if (event.isAutoRepeat) return
        if (op === "undo" || op === "redo") controller.requestHistory(op === "redo")
        else if (op === "delete") controller.removeSelected()
        else controller.toggleModifier(op)
    }
    onActiveFocusChanged: if (!activeFocus) controller?.cancelGesture()
    Component.onDestruction: controller?.cancelGesture()
}
