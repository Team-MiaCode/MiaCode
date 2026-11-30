pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: root
    objectName: "visualChartTracks"
    readonly property bool visualChartCanvas: true
    required property var controller
    required property var timeline
    required property real pixelsPerSecond
    required property color ink
    required property color muted
    required property color lineColor
    required property color accent
    required property color panelColor
    property int subdivision: 4
    onSubdivisionChanged: if (controller) controller.division = subdivision
    Component.onCompleted: if (controller) controller.division = subdivision
    readonly property real waveformPeak: timeline?.waveformPeak ?? 0
    readonly property int gutter: Math.min(88, Math.max(76, width * 0.16))
    readonly property int header: 27
    readonly property real laneWidth: Math.max(1, (width - gutter) / 8)
    readonly property real lockY: header + (height - header) * 0.82
    property string iconSkinRevision: ""
    property real transportEnd: 0
    signal zoomSteps(int steps)
    property bool holding: false
    property real heldSecond: 0
    readonly property real cursor: controller?.enabled ? controller.playheadSecond : 0
    property real pannedSecond: NaN
    readonly property real anchor: holding ? heldSecond : Number.isFinite(pannedSecond)
        ? pannedSecond : cursor
    onVisibleChanged: if (!visible) pannedSecond = NaN
    readonly property real startSecond: anchor - (height - lockY) / pixelsPerSecond
    readonly property real endSecond: anchor + (lockY - header) / pixelsPerSecond
    readonly property var guides: {
        const epoch = controller?.mapEpoch
        return visible && controller?.mapReady ? controller.gridLines(startSecond, endSecond, subdivision) : []
    }
    function stepped(steps) {
        const epoch = controller?.mapEpoch
        return visible && controller?.mapReady ? controller.stepSecond(cursor, subdivision, steps) : cursor
    }
    readonly property bool canStepBack: stepped(-1) < cursor
    readonly property bool canStepForward: stepped(1) > cursor
    function stepGrid(steps) {
        pannedSecond = NaN
        const target = stepped(steps)
        if (target !== cursor) controller.seekGrid(target)
    }

    function panTo(second) {
        const end = transportEnd > cursor ? transportEnd : Infinity
        pannedSecond = Math.max(Math.min(0, controller.firstSeconds), Math.min(end, second))
    }

    // Buffer one lane width so resizing and scrolling never clip a visible note head.
    readonly property point range: {
        const count = controller?.slotCount
        const margin = laneWidth / pixelsPerSecond
        return visible && count ? controller.rowRange(startSecond - margin, endSecond + margin) : Qt.point(0, 0)
    }
    readonly property var rows: {
        const count = controller?.slotCount
        return count && range.y ? controller.rows(range.x, range.y) : []
    }
    function yAt(second) { return lockY - (second - anchor) * pixelsPerSecond }
    function laneAt(x) {
        return x >= gutter && x < width ? 1 + Math.floor((x - gutter) / laneWidth) : 0
    }
    function track(note) {
        if (note.key >= 1 && note.key <= 8) return note.key
        return Number((note.touchPad || "").slice(1)) || 0
    }
    // The provider caches the alpha-tight crop of each composed skin sprite.
    readonly property real headSize: laneWidth * 0.54
    function sprite(icon) { return "image://noteicon/" + icon + "?skin=" + iconSkinRevision }
    readonly property var markers: {
        const result = []
        for (const row of rows) {
            for (const note of row.notes) {
                const lane = track(note)
                const x = lane ? gutter + (lane - 0.5) * laneWidth : gutter / 2
                result.push({note, row, x})
            }
        }
        return result
    }
    function hitAt(x, y) {
        let nearest = []
        let best = Infinity
        for (const m of markers) {
            const dy = Math.abs(yAt(m.row.second) - y)
            if (Math.abs(m.x - x) > headSize / 2 || dy > headSize / 2) continue
            if (dy < best) {
                nearest = [m]
                best = dy
            } else if (dy === best && nearest[0].row.slotId === m.row.slotId && nearest[0].x === m.x) {
                nearest.push(m)
            }
        }
        if (!nearest.length) return null
        // Coincident heads share the lane center; each keeps a slice of the hit area.
        const fraction = (x - nearest[0].x) / headSize + 0.5
        return nearest[Math.min(nearest.length - 1, Math.floor(fraction * nearest.length))]
    }
    function placementAt(y) {
        const epoch = controller?.mapEpoch
        if (!controller?.mapReady || y < header || y >= height) return null
        const time = anchor + (lockY - y) / pixelsPerSecond
        const guide = controller.guideAt(time, subdivision)
        let nearest = null
        for (const row of rows) {
            if (!nearest || Math.abs(row.second - time) < Math.abs(nearest.second - time)) nearest = row
        }
        if (nearest && Math.abs(nearest.second - time) * pixelsPerSecond <= laneWidth / 2
                && Math.abs(nearest.second - time) <= Math.abs((guide.second ?? Infinity) - time) + 1e-7)
            return nearest
        return guide.second >= startSecond && guide.second <= endSecond ? guide : null
    }
    readonly property int hoverLane: pointer.containsMouse ? laneAt(pointer.mouseX) : 0
    readonly property var hoverGuide: {
        if (controller?.playbackReadOnly || !visible || !hoverLane || pointer.pressed || holding || !pointer.containsMouse
                || hitAt(pointer.mouseX, pointer.mouseY)) return null
        return placementAt(pointer.mouseY)
    }
    readonly property var waveformRows: {
        const peak = timeline?.waveformPeak ?? 0
        return visible && peak > 0 && height > header
            ? timeline.waveformPeaks(startSecond, endSecond, Math.ceil(height - header)) : []
    }
    function drawWaveform(ctx) {
        const count = waveformRows.length
        if (!count) return
        const center = (gutter + width) / 2
        const scale = (width - gutter) * 0.375 / waveformPeak
        const step = (height - header) / count
        ctx.beginPath()
        ctx.moveTo(center, height)
        for (let i = 0; i < count; ++i)
            ctx.lineTo(center + waveformRows[i] * scale, height - (i + 0.5) * step)
        ctx.lineTo(center, header)
        for (let i = count - 1; i >= 0; --i)
            ctx.lineTo(center - waveformRows[i] * scale, height - (i + 0.5) * step)
        ctx.closePath()
        ctx.fillStyle = "#74c6ba"
        ctx.globalAlpha = 0.33
        ctx.fill()
    }
    function paintChart(ctx) {
        ctx.clearRect(0, 0, width, height)
        ctx.fillStyle = panelColor
        ctx.fillRect(0, 0, width, height)
        ctx.font = "12px sans-serif"
        ctx.textAlign = "center"
        ctx.textBaseline = "middle"
        for (let lane = 0; lane < 8; ++lane) {
            const x = gutter + lane * laneWidth
            ctx.fillStyle = lineColor
            ctx.fillRect(x, header, 1, height - header)
            ctx.fillStyle = ink
            ctx.fillText(String(lane + 1), x + laneWidth / 2, header / 2)
        }
        if (!controller?.enabled || height <= header) return
        ctx.save()
        ctx.beginPath()
        ctx.rect(0, header, width, height - header)
        ctx.clip()
        drawWaveform(ctx)
        ctx.fillStyle = "#343c49"
        ctx.globalAlpha = 0.55
        for (const row of rows)
            ctx.fillRect(gutter, Math.round(yAt(row.second)), width - gutter, 1)
        for (const guide of guides) {
            const y = Math.round(yAt(guide.second))
            const bar = guide.level === "bar"
            ctx.globalAlpha = 1
            switch (guide.level) {
            case "bar": ctx.fillStyle = "#e9eef5"; break
            case "quarter": ctx.fillStyle = "#a3afbf"; break
            case "eighth": ctx.fillStyle = "#537f90"; break
            case "triplet": ctx.fillStyle = "#716483"; break
            default: ctx.fillStyle = "#454e60"
            }
            ctx.fillRect(gutter, y, width - gutter, bar ? 2 : 1)
            if (guide.label) {
                ctx.font = bar ? "bold 12px sans-serif" : "10px sans-serif"
                ctx.textAlign = "left"
                ctx.fillText(guide.label, 2, y)
            }
        }
        ctx.globalAlpha = 1
        ctx.fillStyle = "#ef5364"
        ctx.fillRect(gutter, yAt(cursor), width - gutter, 3)
        ctx.restore()
    }
    Canvas {
        id: drawing
        anchors.fill: parent
        onPaint: root.paintChart(getContext("2d"))
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
    }
    onRowsChanged: drawing.requestPaint()
    onWaveformRowsChanged: drawing.requestPaint()
    onPixelsPerSecondChanged: drawing.requestPaint()
    onAnchorChanged: drawing.requestPaint()
    onCursorChanged: drawing.requestPaint()
    onGuidesChanged: drawing.requestPaint()
    onInkChanged: drawing.requestPaint()
    onLineColorChanged: drawing.requestPaint()
    onPanelColorChanged: drawing.requestPaint()
    onMutedChanged: drawing.requestPaint()
    Connections {
        target: root.timeline
        function onMusicalGridChanged() {
            drawing.requestPaint()
            root.pannedSecond = NaN
        }

    }
    Item {
        y: root.header
        width: root.width
        height: Math.max(0, root.height - y)
        clip: true
        Rectangle {
            visible: !!root.hoverGuide
            x: root.gutter
            y: root.yAt(root.hoverGuide?.second ?? 0) - root.header
            width: root.width - x
            height: 2
            color: root.accent
            opacity: 0.55
        }
        Image {
            objectName: "visualHoverGhost"
            visible: !!root.hoverGuide
            width: root.headSize
            height: width
            x: root.gutter + (root.hoverLane - 0.5) * root.laneWidth - width / 2
            y: root.yAt(root.hoverGuide?.second ?? 0) - root.header - height / 2
            source: {
                if (!visible) return ""
                const each = root.rows.some(r => Math.abs(r.second - root.hoverGuide.second) < 1e-7 && r.notes.length > 0)
                return root.sprite("tap" + (root.controller.defaultBreak ? "_break" : each ? "_each" : "")
                    + (root.controller.defaultEx ? "_ex" : ""))
            }
            fillMode: Image.PreserveAspectFit
            opacity: 0.4
            mipmap: true
        }
        Repeater {
            model: root.markers
            delegate: Item {
                id: head
                required property var modelData
                readonly property var note: modelData.note
                readonly property string sprite: root.sprite(note.icon)
                x: modelData.x - width / 2
                y: root.yAt(modelData.row.second) - root.header - height / 2
                width: root.headSize
                height: width
                Image {
                    objectName: "visualNote_" + head.note.noteId
                    anchors.fill: parent
                    source: head.note.icon ? head.sprite : ""
                    fillMode: Image.PreserveAspectFit
                    opacity: head.note.editable ? 1 : 0.62
                    mipmap: true
                }
                Text {
                    anchors.centerIn: parent
                    visible: !head.note.icon
                    text: "?"
                    color: root.muted
                }
                Rectangle {
                    anchors.fill: parent
                    visible: root.controller?.selectedNote === head.note.noteId
                    color: "transparent"
                    border.color: root.accent
                    border.width: 2
                    radius: 3
                }
                Image {
                    visible: root.controller?.selectedNote === head.note.noteId && root.controller.dragKey > 0
                    x: root.gutter + (root.controller.dragKey - 0.5) * root.laneWidth - head.modelData.x
                    width: head.width
                    height: width
                    source: visible ? head.sprite : ""
                    fillMode: Image.PreserveAspectFit
                    opacity: 0.55
                }
            }
        }
    }
    MouseArea {
        id: pointer
        hoverEnabled: true
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        preventStealing: true
        property int downId: -1
        property point down
        property real wheelRemainder: 0
        property bool zoomWheel: false
        onWheel: event => {
            const zoom = (event.modifiers & Qt.ControlModifier) !== 0
            if (!zoom && (event.modifiers & Qt.ShiftModifier)) {
                wheelRemainder = 0
                // Shift-wheel can arrive on the horizontal axis. Trackpads supply pixels directly.
                const pixels = event.pixelDelta.y || event.pixelDelta.x
                const angle = event.angleDelta.y || event.angleDelta.x
                const distance = pixels || angle / 120 * (root.height - root.header) / 4
                if (!pressed && distance) root.panTo(root.anchor + distance / root.pixelsPerSecond)
                event.accepted = true
                return
            }
            if (zoom !== zoomWheel) wheelRemainder = 0
            zoomWheel = zoom
            wheelRemainder += event.angleDelta.y || event.pixelDelta.y * 4
            const steps = Math.trunc(wheelRemainder / 120)
            if (steps && !pressed) {
                wheelRemainder -= steps * 120
                if (zoom) root.zoomSteps(steps)
                else root.stepGrid(steps)
            }
            event.accepted = true
        }
        onPressed: mouse => {
            root.forceActiveFocus()
            downId = -1
            down = Qt.point(mouse.x, mouse.y)
            if (mouse.y < root.header) return
            if (root.controller.playbackReadOnly) {
                if (mouse.button === Qt.LeftButton && !root.laneAt(mouse.x)) {
                    const target = root.placementAt(mouse.y)
                    if (target) root.controller.seekGrid(target.second)
                }
                return
            }
            const hit = root.hitAt(mouse.x, mouse.y)
            if (!hit) {
                if (mouse.button === Qt.RightButton) return
                const key = root.laneAt(mouse.x)
                const target = root.placementAt(mouse.y)
                if (!target) return
                if (!key) root.controller.seekGrid(target.second)
                else {
                    root.heldSecond = root.anchor
                    root.holding = true
                    if (target.slotId !== undefined) root.controller.pressSlot(target.slotId, -1, key)
                    else root.controller.pressGuide(target, key)
                }
                return
            }
            downId = hit.note.noteId
            root.heldSecond = root.anchor
            root.holding = true
            root.controller.pressSlot(hit.row.slotId, downId, root.laneAt(mouse.x))
        }
        onPositionChanged: mouse => {
            if (root.holding && (pressedButtons & Qt.LeftButton) && downId >= 0)
                root.controller.move(root.laneAt(mouse.x))
        }
        onReleased: mouse => {
            if (!root.holding) return
            if (mouse.button === Qt.RightButton) {
                if (Math.hypot(mouse.x - down.x, mouse.y - down.y) < Qt.styleHints.startDragDistance)
                    root.controller.releaseDelete()
                else root.controller.cancelGesture()
            } else root.controller.release(root.laneAt(mouse.x))
            root.holding = false
        }
        onCanceled: { root.controller?.cancelGesture(); root.holding = false }
    }
    property var editingTempo: null
    Timer {
        id: singleClick
        property var point
        interval: Qt.styleHints.mouseDoubleClickInterval
        onTriggered: if (point) root.controller.activateTempo(point.index, point.epoch, false)
    }
    function editTempo(point) {
        if (controller.playbackReadOnly) return
        singleClick.stop()
        editingTempo = point
        bpmInput.text = String(point.bpm)
        bpmInput.forceActiveFocus()
        bpmInput.selectAll()
    }
    function finishTempo(apply) {
        const point = editingTempo
        if (!point) return
        const value = Number(bpmInput.text)
        editingTempo = null
        if (apply && !controller.playbackReadOnly && bpmInput.acceptableInput && value > 0)
            controller.setBadgeBpm(point.index, point.epoch, value)
    }
    Connections {
        target: root.controller
        function onPlaybackReadOnlyChanged() {
            if (root.controller.playbackReadOnly) {
                root.holding = false
                if (railPointer.pressedButtons & Qt.RightButton) railPointer.pressEpoch = -1
                root.finishTempo(false)
            }
        }
        function onMapChanged() {
            singleClick.stop()
            root.finishTempo(false)
        }
    }
    Item {
        x: 0
        y: root.header
        width: root.gutter
        height: Math.max(0, root.height - y)
        clip: true
        Item {
            id: badges
            anchors.fill: parent
            Repeater {
                model: root.visible ? root.controller?.tempos ?? [] : []
                delegate: Rectangle {
                    id: tempoBadge
                    required property var modelData
                    objectName: "visualTempoBadge_" + modelData.index
                    visible: modelData.second >= root.startSecond && modelData.second <= root.endSecond
                    width: root.gutter - 21
                    height: 20
                    x: root.gutter - width - 2
                    y: Math.max(0, Math.min(parent.height - height, root.yAt(modelData.second) - root.header - height / 2))
                    radius: height / 2
                    color: modelData.initial ? "#22596b" : "#654383"
                    border.color: modelData.initial ? "#82cdd8" : "#c8a5e8"
                    Text {
                        anchors.fill: parent
                        anchors.margins: 2
                        text: tempoBadge.modelData.bpm + " BPM"
                        font.pixelSize: 11
                        minimumPixelSize: 8
                        fontSizeMode: Text.Fit
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: "#ffffff"
                    }
                }
            }
        }
        MouseArea {
            id: railPointer
            anchors.fill: parent
            hoverEnabled: true
            preventStealing: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: pressed && draggingView ? Qt.ClosedHandCursor : Qt.OpenHandCursor
            property real pressY: 0
            property real pressAnchor: 0
            property int pressEpoch: -1
            property var point: null
            property bool draggingView: false
            onPressed: mouse => {
                if (mouse.button === Qt.RightButton && root.controller.playbackReadOnly) {
                    mouse.accepted = false
                    return
                }
                point = badges.childAt(mouse.x, mouse.y)?.modelData ?? null
                if (!point && root.hitAt(mouse.x, mouse.y + root.header)) {
                    mouse.accepted = false
                    return
                }
                singleClick.stop()
                pressY = mouse.y
                pressAnchor = root.anchor
                pressEpoch = root.controller.mapEpoch
                draggingView = false
            }
            function panDrag(y) {
                if (pressEpoch !== root.controller.mapEpoch) return
                const delta = y - pressY
                if (!draggingView && Math.abs(delta) < Qt.styleHints.startDragDistance) return
                draggingView = true
                root.panTo(pressAnchor + delta / root.pixelsPerSecond)
            }
            onPositionChanged: mouse => { if (pressedButtons & Qt.LeftButton) panDrag(mouse.y) }
            onReleased: mouse => { if (mouse.button === Qt.LeftButton) panDrag(mouse.y) }
            onClicked: event => {
                if (draggingView || pressEpoch !== root.controller.mapEpoch) return
                root.forceActiveFocus()
                if (event.button === Qt.RightButton) {
                    if (point && !point.initial) root.controller.activateTempo(point.index, point.epoch, true)
                } else if (point) {
                    // Seeking moves the badge. Wait for a possible double-click.
                    singleClick.point = point
                    singleClick.restart()
                } else {
                    const target = root.placementAt(event.y + root.header)
                    if (target) root.controller.seekGrid(target.second)
                }
            }
            onDoubleClicked: event => {
                if (point && !draggingView && event.button === Qt.LeftButton && pressEpoch === root.controller.mapEpoch)
                    root.editTempo(point)
            }
            onCanceled: { draggingView = false; point = null; pressEpoch = -1 }
        }
        Rectangle {
            visible: !!root.editingTempo
            width: root.gutter - 21
            height: 20
            x: root.gutter - width - 2
            y: Math.max(0, Math.min(parent.height - height,
                root.yAt(root.editingTempo?.second ?? 0) - root.header - height / 2))
            radius: height / 2
            color: "#253046"
            border.color: "#c8a5e8"
            TextInput {
                id: bpmInput
                objectName: "visualInlineBpm"
                anchors.fill: parent
                anchors.leftMargin: 4
                anchors.rightMargin: 4
                horizontalAlignment: TextInput.AlignHCenter
                verticalAlignment: TextInput.AlignVCenter
                color: "white"
                font.pixelSize: 12
                selectByMouse: true
                clip: true
                validator: DoubleValidator { bottom: 0; locale: "C" }
                Keys.onEscapePressed: event => {
                    root.finishTempo(false)
                    root.forceActiveFocus()
                    event.accepted = true
                }
                onAccepted: {
                    root.finishTempo(true)
                    root.forceActiveFocus()
                }
                onEditingFinished: root.finishTempo(true)
            }
        }
    }
    onActiveFocusChanged: if (!activeFocus) { controller?.cancelGesture(); holding = false }
}
