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
    readonly property color ink: "#f5fbff"
    readonly property color accent: "#71e1cf"
    readonly property color muted: "#b6bdc6"

    function center(key, pad) {
        return controller?.targetCenter(field, key, pad) ?? Qt.point(0, 0)
    }

    readonly property bool touchTool: controller?.tool.startsWith("touch") ?? false
    readonly property string hoverPad: touchTool && pointer.containsMouse
        ? controller.sensorAt(field, Qt.point(pointer.mouseX, pointer.mouseY)) : ""
    readonly property var sensors: {
        const pads = ["C"]
        for (const ring of ["A", "B", "D", "E"])
            for (let lane = 1; lane <= 8; ++lane) pads.push(ring + lane)
        return pads
    }
    Repeater {
        model: root.touchTool ? root.sensors : []
        delegate: Text {
            required property string modelData
            readonly property point at: root.center(9, modelData)
            x: at.x - width / 2
            y: at.y - height / 2
            text: modelData
            color: root.ink
            opacity: root.hoverPad === modelData ? 1 : 0.68
            style: Text.Outline
            styleColor: "#22373b"
            font.pixelSize: root.badgeSize * 0.42
        }
    }
    Canvas {
        id: sensorHighlight
        anchors.fill: parent
        visible: !!root.hoverPad
        readonly property string pad: root.hoverPad
        readonly property rect field: root.field
        onPadChanged: requestPaint()
        onFieldChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            if (!pad) return
            const center = root.center(9, pad)
            const radius = root.controller.sensorRadius(field, pad)
            ctx.beginPath()
            for (let i = 0; i < 48; ++i) {
                const angle = i * 2 * Math.PI / 48
                const dx = Math.cos(angle), dy = Math.sin(angle)
                // Clip the outline at the native nearest-pad boundary.
                let lo = 0, hi = radius
                for (let j = 0; j < 7; ++j) {
                    const r = (lo + hi) / 2
                    if (root.controller.sensorAt(field, Qt.point(center.x + r * dx, center.y + r * dy)) === pad) lo = r
                    else hi = r
                }
                if (i) ctx.lineTo(center.x + lo * dx, center.y + lo * dy)
                else ctx.moveTo(center.x + lo * dx, center.y + lo * dy)
            }
            ctx.closePath()
            ctx.fillStyle = "#5471e1cf"
            ctx.strokeStyle = root.accent
            ctx.lineWidth = 2
            ctx.fill()
            ctx.stroke()
        }
    }

    readonly property bool pendingSlide: controller?.tool === "slide" && controller.placementStartKey > 0 && !controller.timelineSlidePending
    readonly property var selectedSlide: slotNotes.find(n => n.noteId === controller?.selectedNote && n.slideShape)
    Canvas {
        id: slidePreview
        objectName: "visualSlidePreview"
        anchors.fill: parent
        readonly property bool drawing: root.pendingSlide || ((root.controller?.slideStrokeStart ?? 0) > 0 && pointer.moved)
        readonly property int start: root.pendingSlide ? root.controller.placementStartKey : drawing ? root.controller.slideStrokeStart : (root.selectedSlide?.key ?? 0)
        readonly property int end: root.pendingSlide ? (pointer.containsMouse
            ? root.controller.ringKey(root.field, Qt.point(pointer.mouseX, pointer.mouseY)) : 0) : drawing ? root.controller.dragKey : (root.selectedSlide?.endKey ?? 0)
        readonly property string shape: drawing ? root.controller.inferredSlideShape(start, end)
            : (root.selectedSlide?.slideShape ?? "")
        function branchPaths(notes) {
            const result = []
            for (const note of notes)
                for (const s of note.segments)
                    for (const path of root.controller.slidePaths(root.field, s.start, s.shape, s.end)) result.push(path)
            return result
        }
        readonly property var paths: drawing ? (shape ? root.controller.slidePaths(root.field, start, shape, end) : [])
            : branchPaths(root.selectedSlide ? [root.selectedSlide] : [])
        readonly property var siblings: root.selectedSlide ? branchPaths(root.slotNotes.filter(n =>
            n.groupFirst === root.selectedSlide.groupFirst && (drawing || n.noteId !== root.selectedSlide.noteId))) : []
        readonly property var activeSegment: root.selectedSlide?.segments[root.controller?.segmentIndex ?? 0]
        readonly property var focusPaths: !drawing && activeSegment && root.selectedSlide.segments.length > 1
            ? root.controller.slidePaths(root.field, activeSegment.start, activeSegment.shape, activeSegment.end) : []
        onFocusPathsChanged: requestPaint()
        onSiblingsChanged: requestPaint()
        onPathsChanged: requestPaint()
        onDrawingChanged: requestPaint()
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            ctx.lineJoin = "round"
            ctx.lineCap = "round"
            ctx.strokeStyle = drawing ? "#7be9dd" : "#9adfff"
            ctx.globalAlpha = drawing ? 0.68 : 0.86
            ctx.lineWidth = Math.max(3, root.badgeSize * 0.18)
            const all = []
            for (const collection of [siblings, paths, focusPaths])
                for (const path of collection) all.push(path)
            for (let index = 0; index < all.length; ++index) {
                const path = all[index]
                const focused = index >= siblings.length + paths.length
                ctx.globalAlpha = index < siblings.length ? 0.30 : focused ? 1 : focusPaths.length ? 0.50 : drawing ? 0.68 : 0.86
                if (focused) ctx.strokeStyle = "#fff3a8"
                if (!path.length) continue
                ctx.beginPath()
                ctx.moveTo(path[0].x, path[0].y)
                for (let i = 1; i < path.length; ++i) ctx.lineTo(path[i].x, path[i].y)
                ctx.stroke()
            }
        }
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
        model: root.controller?.mapReady && !root.touchTool ? 8 : 0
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
                text: badge.modelData.sensorId || (badge.modelData.key || "?")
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

    Text {
        objectName: "visualSlideStartAnchor"
        visible: root.pendingSlide
        readonly property point at: root.center(root.controller?.placementStartKey || 1, "")
        x: at.x - width / 2
        y: at.y - height / 2
        text: "★"
        color: root.accent
        style: Text.Outline
        styleColor: "#183942"
        font.pixelSize: root.badgeSize * 1.35
    }

    MouseArea {
        id: pointer
        enabled: !root.controller?.playbackReadOnly
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        hoverEnabled: true
        preventStealing: true
        property point down
        property bool moved: false
        property int downNote: -1
        property bool sensorGesture: false
        property bool slideGesture: false
        property bool completingSlide: false
        property int endKeyPressed: 0
        onPressed: mouse => {
            root.forceActiveFocus()
            down = Qt.point(mouse.x, mouse.y)
            moved = false
            downNote = -1
            slideGesture = false
            completingSlide = root.pendingSlide
            if (completingSlide) {
                endKeyPressed = root.controller.ringKey(root.field, down)
                if (mouse.button === Qt.RightButton) root.controller.cancelPlacement()
                return
            }
            sensorGesture = root.touchTool
            for (let i = markers.count - 1; i >= 0; --i) {
                const badge = markers.itemAt(i)
                if (badge && badge.contains(badge.mapFromItem(root, down))) {
                    downNote = badge.modelData.noteId
                    sensorGesture = !!badge.modelData.touchPad
                    break
                }
            }
            if (mouse.button === Qt.RightButton && downNote < 0) root.controller.cancelPlacement()
            if (mouse.button === Qt.LeftButton || downNote >= 0) {
                const pad = sensorGesture ? root.controller.sensorAt(root.field, down) : ""
                const key = root.controller.ringKey(root.field, down)
                slideGesture = mouse.button === Qt.LeftButton && root.controller.tool === "slide" && key > 0
                if (slideGesture) root.controller.beginSlideStroke(key, downNote)
                else root.controller.press(downNote, sensorGesture ? (pad ? 9 : 0) : key, pad)
            }
        }
        onPositionChanged: mouse => {
            if (completingSlide || !pressedButtons) return
            const p = Qt.point(mouse.x, mouse.y)
            moved = moved || Math.hypot(p.x - down.x, p.y - down.y) >= Qt.styleHints.startDragDistance
            if ((!sensorGesture || slideGesture) && moved && (pressedButtons & Qt.LeftButton)) root.controller?.move(root.controller.ringKey(root.field, p))
        }
        onReleased: mouse => {
            if (completingSlide) {
                completingSlide = false
                const key = root.controller.ringKey(root.field, Qt.point(mouse.x, mouse.y))
                if (root.pendingSlide && mouse.button === Qt.LeftButton && key > 0 && key === endKeyPressed)
                    root.controller.finishSlideStroke(key, false)
                return
            }
            if (mouse.button === Qt.RightButton) {
                if (!moved && downNote >= 0 && Math.hypot(mouse.x - down.x, mouse.y - down.y) < Qt.styleHints.startDragDistance)
                    root.controller?.releaseDelete()
                else root.controller?.cancelGesture()
            } else if (mouse.button === Qt.LeftButton) {
                const p = Qt.point(mouse.x, mouse.y)
                const pad = sensorGesture ? root.controller.sensorAt(root.field, p) : ""
                if (slideGesture) root.controller.finishSlideStroke(root.controller.ringKey(root.field, p),
                    moved || Math.hypot(p.x - down.x, p.y - down.y) >= Qt.styleHints.startDragDistance)
                else if (!moved && downNote >= 0) root.controller.release(0)
                else root.controller.release(sensorGesture ? (pad ? 9 : 0) : root.controller.ringKey(root.field, p), pad)
            }
        }
        onCanceled: root.controller?.cancelGesture()
    }

    function editKey(event) {
        if (controller?.playbackReadOnly) return ""
        if (event.key === Qt.Key_Escape && controller?.placementStartKey) return "cancel"
        if (event.matches(StandardKey.Undo)) return "undo"
        if (event.matches(StandardKey.Redo)) return "redo"
        if (event.modifiers !== Qt.NoModifier) return ""
        switch (event.key) {
        case Qt.Key_Delete: case Qt.Key_Backspace: return "delete"
        case Qt.Key_B: return "b"
        case Qt.Key_X: return "x"
        case Qt.Key_F: return "f"
        }
        return ""
    }
    Keys.onShortcutOverride: event => { if (editKey(event)) event.accepted = true }
    Keys.onPressed: event => {
        const op = editKey(event)
        if (!op) return
        event.accepted = true
        if (event.isAutoRepeat) return
        if (op === "cancel") controller.cancelPlacement()
        else if (op === "undo" || op === "redo") controller.requestHistory(op === "redo")
        else if (op === "delete") controller.removeSelected()
        else controller.toggleModifier(op)
    }
    onActiveFocusChanged: if (!activeFocus) controller?.cancelGesture()
    Component.onDestruction: controller?.cancelGesture()
}
