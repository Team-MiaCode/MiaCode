pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: root
    objectName: "visualChartTracks"
    readonly property bool visualChartCanvas: true
    required property var controller
    required property var timeline
    required property real rowGap
    required property color ink
    required property color muted
    required property color lineColor
    required property color accent
    required property color panelColor
    property int subdivision: 4
    readonly property real waveformPeak: timeline?.waveformPeak ?? 0
    readonly property int gutter: 40
    readonly property int header: 27
    readonly property real laneWidth: Math.max(1, (width - gutter) / 8)
    readonly property real lockY: header + (height - header) * 0.82
    property int heldAnchor: -1
    readonly property int anchorSlot: heldAnchor >= 0 ? heldAnchor : (controller?.slotId ?? -1)
    readonly property int firstSlot: Math.max(0, anchorSlot - Math.ceil((height - lockY) / rowGap) - 1)
    readonly property var rows: {
        const current = controller?.slotId ?? -1
        if (!visible || current < 0) return []
        return controller.rows(firstSlot, Math.ceil(height / rowGap) + 5)
    }
    function yAt(slot) { return lockY - (slot - anchorSlot) * rowGap }
    function laneAt(x) {
        return x >= gutter && x < width ? 1 + Math.floor((x - gutter) / laneWidth) : 0
    }
    function track(note) {
        if (note.key >= 1 && note.key <= 8) return note.key
        return Number((note.touchPad || "").slice(1)) || 0
    }
    // Split same-key badges across their lane, so each stacked head can be hit.
    function badges(row) {
        const groups = Array.from({length: 9}, () => [])
        for (const note of row.notes) groups[track(note)].push(note)
        const result = []
        for (let lane = 0; lane <= 8; ++lane) {
            const group = groups[lane]
            const span = lane === 0 ? gutter : laneWidth
            const origin = lane === 0 ? 0 : gutter + (lane - 1) * laneWidth
            for (let n = 0; n < group.length; ++n) {
                const w = span / group.length
                result.push({ note: group[n], x: origin + (n + 0.5) * w, width: Math.max(2, w * 0.83) })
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
        ctx.save()
        ctx.beginPath()
        ctx.rect(0, header, width, Math.max(0, height - header))
        ctx.clip()
        // Draw the envelope and musical guides underneath every note and hit line.
        for (let i = 0; timeline && i + 1 < rows.length; ++i) {
            const start = rows[i].second
            const end = rows[i + 1].second
            const y = yAt(rows[i].slotId)
            if (y < header || y - rowGap > height || end <= start) continue
            if (waveformPeak > 0) {
                const peaks = timeline.waveformPeaks(start, end, Math.ceil(rowGap / 3))
                ctx.fillStyle = "#79b9b7"
                ctx.globalAlpha = 0.32
                const h = rowGap / peaks.length
                for (let j = 0; j < peaks.length; ++j) {
                    const w = (width - gutter) * Math.sqrt(Math.min(1, peaks[j] / waveformPeak))
                    ctx.fillRect(gutter + (width - gutter - w) / 2, y - (j + 1) * h, w, h)
                }
            }
            ctx.fillStyle = muted
            ctx.globalAlpha = 0.32
            for (const time of timeline.subdivisionGuides(start, end, subdivision)) {
                const guideY = y - rowGap * (time - start) / (end - start)
                ctx.fillRect(gutter, Math.round(guideY), width - gutter, 1)
            }
            ctx.globalAlpha = 1
        }
        for (let i = 0; i < rows.length; ++i) {
            const row = rows[i]
            const y = yAt(row.slotId)
            if (y < header - rowGap || y > height + rowGap) continue
            const timing = timeline?.musicalPosition(row.second)
            const locked = row.slotId === controller.slotId
            ctx.fillStyle = locked ? "#ef5364" : timing?.downbeat ? muted : lineColor
            // Keep off-grid slot boundaries faint so changing division also reads on dense charts.
            ctx.globalAlpha = locked || timing?.downbeat ? 1 : 0.22
            ctx.fillRect(gutter, y, width - gutter, locked ? 3 : 1)
            ctx.globalAlpha = 1
            if (timing?.downbeat) {
                ctx.fillStyle = muted
                ctx.fillText(String(timing.measure), gutter / 2, y)
            }
            for (const b of badges(row)) {
                const n = b.note
                const selected = controller.selectedNote === n.noteId
                ctx.fillStyle = n.editable ? (n.isBreak ? "#ff7043" : row.notes.length >= 2 ? "#ffd640" : "#ff82af") : muted
                ctx.globalAlpha = n.editable || selected ? 1 : 0.68
                ctx.fillRect(b.x - b.width / 2, y - 7, b.width, 14)
                ctx.globalAlpha = 1
                if (selected || n.isEx) {
                    ctx.strokeStyle = n.isEx ? "#ffffff" : ink
                    ctx.lineWidth = selected ? 3 : 2
                    ctx.strokeRect(b.x - b.width / 2, y - 8, b.width, 16)
                }
                ctx.fillStyle = n.editable ? "#271c22" : panelColor
                ctx.fillText(n.touchPad || (n.editable ? String(n.key) : n.kind.slice(0,1).toUpperCase()), b.x, y)
            }
            if (locked && controller.dragKey > 0) {
                ctx.strokeStyle = accent
                ctx.lineWidth = 2
                ctx.strokeRect(gutter + (controller.dragKey - 1) * laneWidth + 2, y - 10, laneWidth - 4, 20)
            }
        }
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
    onSubdivisionChanged: drawing.requestPaint()
    onRowGapChanged: drawing.requestPaint()
    onAnchorSlotChanged: drawing.requestPaint()
    onInkChanged: drawing.requestPaint()
    onAccentChanged: drawing.requestPaint()
    onLineColorChanged: drawing.requestPaint()
    onPanelColorChanged: drawing.requestPaint()
    onMutedChanged: drawing.requestPaint()
    Connections {
        target: root.controller
        function onSelectionChanged() { drawing.requestPaint() }
    }
    Connections {
        target: root.timeline
        function onMusicalGridChanged() { drawing.requestPaint() }
        function onWaveformDataChanged() { drawing.requestPaint() }
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        preventStealing: true
        property int downId: -1
        property point down
        property real wheelRemainder: 0
        onWheel: event => {
            wheelRemainder += event.angleDelta.y || event.pixelDelta.y * 4
            const steps = Math.trunc(wheelRemainder / 120)
            if (steps && !pressed) {
                wheelRemainder -= steps * 120
                root.controller.seekSlot(Math.max(0, Math.min(root.controller.slotCount - 1, root.controller.slotId + steps)))
            }
            event.accepted = true
        }
        onPressed: mouse => {
            root.forceActiveFocus()
            downId = -1
            down = Qt.point(mouse.x, mouse.y)
            if (mouse.y < root.header) return
            const id = root.anchorSlot + Math.round((root.lockY - mouse.y) / root.rowGap)
            const row = root.rows.find(r => r.slotId === id)
            if (!row) return
            const key = root.laneAt(mouse.x)
            if (Math.abs(mouse.y - root.yAt(id)) <= 9) {
                const b = root.badges(row).find(b => Math.abs(b.x - mouse.x) <= b.width / 2)
                if (b) downId = b.note.noteId
            }
            if (mouse.button === Qt.RightButton && downId < 0) return
            root.heldAnchor = root.anchorSlot
            root.controller.pressSlot(id, downId, key)
        }
        onPositionChanged: mouse => {
            if (root.heldAnchor >= 0 && (pressedButtons & Qt.LeftButton) && downId >= 0)
                root.controller.move(root.laneAt(mouse.x))
        }
        onReleased: mouse => {
            if (root.heldAnchor < 0) return
            if (mouse.button === Qt.RightButton) {
                if (Math.hypot(mouse.x - down.x, mouse.y - down.y) < Qt.styleHints.startDragDistance)
                    root.controller.releaseDelete()
                else root.controller.cancelGesture()
            } else root.controller.release(root.laneAt(mouse.x))
            root.heldAnchor = -1
        }
        onCanceled: { root.controller?.cancelGesture(); root.heldAnchor = -1 }
    }
    onActiveFocusChanged: if (!activeFocus) { controller?.cancelGesture(); heldAnchor = -1 }
}
