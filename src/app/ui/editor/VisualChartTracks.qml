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
    readonly property int gutter: 40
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
    // Images, selection and pointer hit tests use the same centered head bounds.
    readonly property var markers: {
        const result = []
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            const before = i > 0 ? row.second - rows[i - 1].second : Infinity
            const after = i + 1 < rows.length ? rows[i + 1].second - row.second : Infinity
            const groups = Array.from({length: 9}, () => [])
            for (const note of row.notes) groups[track(note)].push(note)
            for (let lane = 0; lane <= 8; ++lane) {
                const group = groups[lane]
                const span = lane === 0 ? gutter : laneWidth
                const origin = lane === 0 ? 0 : gutter + (lane - 1) * laneWidth
                for (let n = 0; n < group.length; ++n) {
                    const cell = span / group.length
                    const size = Math.max(2, Math.min(cell, Math.min(before, after) * pixelsPerSecond) * 0.82)
                    result.push({note: group[n], row, x: origin + (n + 0.5) * cell, size})
                }
            }
        }
        return result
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
        if (waveformPeak > 0) {
            const peaks = timeline.waveformPeaks(startSecond, endSecond, Math.ceil((height - header) / 3))
            ctx.fillStyle = "#79b9b7"
            ctx.globalAlpha = 0.32
            const h = (height - header) / peaks.length
            for (let j = 0; j < peaks.length; ++j) {
                const w = (width - gutter) * Math.sqrt(Math.min(1, peaks[j] / waveformPeak))
                ctx.fillRect(gutter + (width - gutter - w) / 2, height - (j + 1) * h, w, h)
            }
        }
        for (const row of rows) {
            ctx.globalAlpha = 0.22
            ctx.fillStyle = lineColor
            ctx.fillRect(gutter, Math.round(yAt(row.second)), width - gutter, 1)
        }
        for (const guide of guides) {
            const time = guide.second
            const y = Math.round(yAt(time))
            const timing = controller.positionAt(time)
            ctx.fillStyle = muted
            ctx.globalAlpha = timing?.downbeat ? 1 : 0.32
            ctx.fillRect(gutter, y, width - gutter, 1)
            if (timing?.downbeat) ctx.fillText(String(timing.measure), gutter / 2, y)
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
        function onWaveformDataChanged() { drawing.requestPaint() }
    }
    Item {
        y: root.header
        width: root.width
        height: Math.max(0, root.height - y)
        clip: true
        Repeater {
            model: root.markers
            delegate: Item {
                id: head
                required property var modelData
                readonly property var note: modelData.note
                readonly property string sprite: "image://noteicon/" + note.icon + "?skin=" + root.iconSkinRevision
                x: modelData.x - width / 2
                y: root.yAt(modelData.row.second) - root.header - height / 2
                width: modelData.size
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
                if (!pressed && distance) {
                    const end = root.transportEnd > root.cursor ? root.transportEnd : Infinity
                    root.pannedSecond = Math.max(Math.min(0, root.controller.firstSeconds),
                        Math.min(end, root.anchor + distance / root.pixelsPerSecond))
                }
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
            const hit = root.markers.find(b => Math.abs(b.x - mouse.x) <= b.size / 2
                && Math.abs(root.yAt(b.row.second) - mouse.y) <= b.size / 2)
            let row = hit?.row
            if (hit) downId = hit.note.noteId
            else {
                if (mouse.button === Qt.RightButton) return
                // Blank space targets the closest visible grid line or real slot.
                const time = root.anchor + (root.lockY - mouse.y) / root.pixelsPerSecond
                const nearest = (best, value) => Math.abs(value - time) < Math.abs(best - time) ? value : best
                const guide = root.controller.guideAt(time, root.subdivision)
                const slotTime = root.rows.reduce((best, r) => nearest(best, r.second), Infinity)
                if (Math.abs(slotTime - time) * root.pixelsPerSecond <= root.laneWidth / 2
                        && Math.abs(slotTime - time) <= Math.abs((guide?.second ?? Infinity) - time) + 1e-7)
                    row = root.rows.find(r => r.second === slotTime)
                else if (guide.second >= root.startSecond && guide.second <= root.endSecond) {
                    const key = root.laneAt(mouse.x)
                    if (!key) root.controller.seekGrid(guide.second)
                    else {
                        root.heldSecond = root.anchor
                        root.holding = true
                        root.controller.pressGuide(guide, key)
                    }
                    return
                }
            }
            if (!row) return
            if (!hit && !root.laneAt(mouse.x)) {
                root.controller.seekSlot(row.slotId)
                return
            }
            root.heldSecond = root.anchor
            root.holding = true
            root.controller.pressSlot(row.slotId, downId, root.laneAt(mouse.x))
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
    Repeater {
        model: root.visible ? (root.controller?.tempos ?? []).filter(t => t.second >= root.startSecond
            && t.second <= root.endSecond) : []
        delegate: Rectangle {
            id: tempoBadge
            required property var modelData
            objectName: "visualTempoBadge_" + modelData.index
            x: 1
            y: root.yAt(modelData.second) - height / 2
            width: root.gutter - 2
            height: 23
            color: root.panelColor
            border.color: root.accent
            radius: 3
            Text {
                anchors.fill: parent
                text: tempoBadge.modelData.bpm + "\nBPM"
                color: root.ink
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                font.pixelSize: 10
                fontSizeMode: Text.Fit
                minimumPixelSize: 7
            }
            MouseArea {
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton | Qt.RightButton
                onClicked: event => root.controller.activateTempo(tempoBadge.modelData.index,
                    tempoBadge.modelData.epoch, event.button === Qt.RightButton)
            }
        }
    }
    onActiveFocusChanged: if (!activeFocus) { controller?.cancelGesture(); holding = false }
}
