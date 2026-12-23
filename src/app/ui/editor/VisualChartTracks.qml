pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls as Controls
import QtQuick.Controls.impl as ControlsImpl
import MiaCode.UI

Item {
    id: root
    objectName: "visualChartTracks"
    readonly property bool visualChartCanvas: true
    readonly property bool pointerEditing: pointer.pressed || holding
    function cancelPointerEdit() {
        pointer.cancelPointer()
        controller?.cancelPlacement()
    }
    property int branchPreviewId: -1
    property var endpointPreview: null
    property bool invalidHeadDrop: false
    readonly property int previewStart: endpointPreview?.keys[tracedHead]?.[0] ?? 0
    onPreviewStartChanged: drawing.requestPaint()
    readonly property bool boxTool: controller?.boxSelectionMode ?? false
    readonly property bool pastePending: controller?.pastePending ?? false
    onBoxToolChanged: {
        pointer.boxing = false
        holding = false
        closeTouches()
    }
    readonly property var pasteInfo: controller?.pasteInfo ?? ({})
    readonly property bool pasteBlocked: pastePending && Number.isFinite(pasteInfo.blockedSecond)
    readonly property bool pasteOverlaps: pastePending && !!pasteInfo.overlapCount
    property var viewBeforePaste: null
    property bool committingPaste: false
    function commitPaste() {
        committingPaste = true
        controller.confirmPaste()
        committingPaste = false
    }
    onPastePendingChanged: {
        if (pastePending) {
            closeTouches()
            expandedGroup = null
            singleClick.stop()
            finishTempo(false)
            const target = controller.pasteInfo.second
            const y = yAt(target)
            if (y < header + headSize || y > height - headSize) {
                const followY = lockY - (target - cursor) * pixelsPerSecond
                const follow = followY >= header + headSize && followY <= height - headSize
                viewBeforePaste = {pan: pannedSecond, cursor, epoch: controller.mapEpoch, focus: follow ? cursor : target}
                pannedSecond = follow ? NaN : target
            }
        } else {
            pointer.pasteY = NaN
            pointer.pasteClick = false
            const before = viewBeforePaste
            if (before && !committingPaste && visible && controller?.mapEpoch === before.epoch
                    && cursor === before.cursor && anchor === before.focus)
                pannedSecond = before.pan
            viewBeforePaste = null
        }
    }
    required property var controller
    required property var timeline
    required property real pixelsPerSecond
    required property color ink
    required property color muted
    required property color lineColor
    required property color accent
    required property color panelColor
    property int subdivision: 4
    onSubdivisionChanged: if (controller) {
        controller.division = subdivision
        updatePasteAt(pointer.pasteY)
    }
    Component.onCompleted: if (controller) controller.division = subdivision
    readonly property real waveformPeak: timeline?.waveformPeak ?? 0
    readonly property int gutter: Math.min(88, Math.max(76, width * 0.16))
    readonly property int header: 27
    readonly property int measureWidth: Math.min(34, Math.round(gutter * 0.36))
    // Reserve two legible sensor labels even in the narrowest layout.
    readonly property real touchWidth: Math.max(44, (width - gutter) * 1.5 / 9.5)
    readonly property real touchLeft: width - touchWidth
    readonly property real laneWidth: Math.max(1, (touchLeft - gutter) / 8)
    readonly property real lockY: header + (height - header) * 0.82
    property string iconSkinRevision: ""
    property real transportEnd: 0
    property string fontFamily: ""
    function canvasFont(px, bold = false) {
        const fam = root.fontFamily ? '"' + root.fontFamily.replace(/"/g, '') + '", sans-serif' : "sans-serif"
        return (bold ? "bold " : "") + px + "px " + fam
    }
    signal zoomSteps(int steps)
    property bool holding: false
    property real heldSecond: 0
    readonly property real cursor: controller?.enabled ? controller.playheadSecond : 0
    property real pannedSecond: NaN
    readonly property real anchor: holding ? heldSecond : Number.isFinite(pannedSecond)
        ? pannedSecond : cursor
    onVisibleChanged: if (!visible) { pannedSecond = NaN; closeTouches() }
    readonly property real startSecond: anchor - (height - lockY) / pixelsPerSecond
    readonly property real endSecond: anchor + (lockY - header) / pixelsPerSecond
    // Consecutive tempo changes can each begin a new bar only a pixel
    // apart. Resolve those collisions in the painting layer only.
    function spacedGuides(lines, minPixels) {
        const result = []
        let previous = null
        for (const guide of lines) {
            if (previous && (guide.second - previous.second) * pixelsPerSecond < minPixels - 1e-5) {
                if (previous.level === "bar" || (guide.level !== "bar" && (!guide.label || previous.label))) continue
                result.pop()
            }
            result.push(guide)
            previous = guide
        }
        return result
    }
    readonly property var guides: {
        const epoch = controller?.mapEpoch
        return visible && controller?.mapReady && pixelsPerSecond > 0
            ? spacedGuides(controller.gridLines(startSecond, endSecond, subdivision, 6 / pixelsPerSecond), 6) : []
    }
    readonly property var guideLabels: spacedGuides(guides.filter(g => g.label), 16)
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

    // Keep the playhead and zoom intact. A tail can outlive the audio, so
    // frame the selected note itself rather than clamping it to transportEnd.
    function revealSpan(first, last, toEnd) {
        const inset = Math.min((height - header) / 4, Math.max(44, headSize))
        const span = (height - header - 2 * inset) / pixelsPerSecond
        const low = toEnd ? Math.max(first, last - span) : first
        const high = Math.min(last, low + span)
        const center = (low + high) / 2 + ((height + header) / 2 - lockY) / pixelsPerSecond
        // Returning to a head on the playhead resumes the normal follow view.
        pannedSecond = !toEnd && Math.abs(first - cursor) < 0.0005 && last - first > span
            ? NaN : Math.max(Math.min(0, controller.firstSeconds), center)
        forceActiveFocus()
    }

    // Move the current delegates at full pointer precision. Only rebuild
    // their model when crossing a band or changing chart/zoom/geometry.
    readonly property real bandHeight: Math.max(64, Math.min(128, (height - header) / 5))
    readonly property int visibleBand: Math.floor(anchor * pixelsPerSecond / bandHeight)
    readonly property var rows: {
        const epoch = controller?.mapEpoch
        if (!visible || !controller?.mapReady || !(pixelsPerSecond > 0)) return []
        const base = visibleBand * bandHeight
        const margin = Math.max(headSize, 20)
        return controller.visibleRows((base - (height - lockY) - margin) / pixelsPerSecond,
            (base + bandHeight + lockY - header + margin) / pixelsPerSecond)
    }
    function yAt(second) { return lockY - (second - anchor) * pixelsPerSecond }
    function laneAt(x) {
        if (x < gutter || x >= width) return 0
        return x >= touchLeft ? 9 : 1 + Math.floor((x - gutter) / laneWidth)
    }
    function laneX(key) { return key === 9 ? touchLeft + touchWidth / 2 : gutter + (key - 0.5) * laneWidth }
    function acceptsLane(key) { return controller?.tool.startsWith("touch") ? key === 9 : key >= 1 && key <= 8 }
    // The provider caches the alpha-tight crop of each composed skin sprite.
    // Keep the sprite recognizable in a compressed pane without entering
    // the adjacent lane. Full-size tracks retain the original proportions.
    readonly property real headSize: Math.min(0.76 * laneWidth, Math.max(14, laneWidth * 0.54))
    function sprite(icon) { return "image://noteicon/" + icon + "?skin=" + iconSkinRevision }
    // Give the pad ID an opaque surface. Adjacent touches keep separate
    // labels; a single touch also has room for its skin next to the text.
    component PadLabel: Rectangle {
        id: pad
        required property var marker
        property bool ghost: false
        objectName: marker.members ? (ghost ? "visualPasteTouchCount_" + marker.note.noteId
            : "visualTouchCount_" + marker.row.slotId) : (ghost ? "visualPastePad_" : "visualPad_") + marker.note.noteId
        readonly property bool each: !marker.members && marker.note.icon.includes("_each")
        radius: 4
        color: each ? "#342c19" : "#102a32"
        border.color: each ? "#e5c775" : "#71d0e9"
        opacity: ghost || marker.note.editable ? 1 : 0.68
        Text {
            objectName: "visualPadCode"
            anchors.verticalCenter: parent.verticalCenter
            x: glyph.visible ? glyph.x + glyph.width + 1 : 1
            width: Math.max(1, pad.width - x - 1)
            horizontalAlignment: Text.AlignHCenter
            text: pad.marker.members ? "×" + pad.marker.members.length : (pad.marker.note.sensorId || "?")
            color: pad.each ? "#fff0c8" : "#e3faff"
            font.family: root.fontFamily
            font.pixelSize: Math.min(12, Math.floor(pad.height * 0.65))
            font.weight: Font.DemiBold
            fontSizeMode: Text.HorizontalFit
            minimumPixelSize: 8
        }
        Image {
            id: glyph
            visible: pad.width >= 38
            x: 3
            anchors.verticalCenter: parent.verticalCenter
            width: Math.min(16, pad.height - 5)
            height: width
            source: visible ? root.sprite(pad.marker.note.icon) : ""
            fillMode: Image.PreserveAspectFit
            mipmap: true
        }
    }
    // Replacing a JS array model destroys every delegate in a Repeater.
    // Grow and shrink only at the end. Keep the list of indices independent
    // of chart data so an edit or a scroll reuses the existing scene items.
    component MarkerLayer: Repeater {
        required property var batch
        property var entries: []
        model: ListModel { id: indices }
        function sync() {
            if (!indices || !batch) return
            const size = batch.length
            if (size < indices.count) indices.remove(size, indices.count - size)
            entries = batch
            if (size > indices.count) {
                const added = []
                for (let i = indices.count; i < size; ++i) added.push({markerIndex: i})
                indices.append(added)
            }
        }
        // Repeater detaches a delegate before Qt destroys its child bindings.
        // Freeze its last marker while it is waiting for deferred deletion.
        onItemRemoved: (index, item) => { if (item) item.modelData = entries[index] }
        onBatchChanged: sync()
        Component.onCompleted: sync()
    }

    component HoldStrip: Item {
        id: strip
        required property string icon
        required property real centerX
        required property real headY
        required property real tailY
        property int noteId: -1
        x: centerX - width / 2
        // Leave both cap cuts outside the clip when an endpoint is off screen.
        y: Math.max(-2 * width, tailY)
        height: Math.max(0, Math.min(root.height + 2 * width, headY) - y)
        visible: headY >= -width && tailY <= root.height + width
        BorderImage {
            objectName: "visualHoldSkin_" + strip.noteId
            source: root.sprite("strip/" + strip.icon)
            border.top: Math.max(0, Math.floor((sourceSize.height - 1) / 2))
            border.bottom: border.top
            verticalTileMode: BorderImage.Stretch
            horizontalTileMode: BorderImage.Stretch
            // Uniformly scale the native caps. Between their centers only the middle row grows.
            transformOrigin: Item.TopLeft
            width: Math.max(1, sourceSize.width)
            scale: strip.width / width
            height: Math.max(2 * border.top + 1, strip.height / Math.max(scale, 0.000001) + border.top)
            y: (strip.height - height * scale) / 2
            smooth: true
        }
    }
    function sustainLayer(id) {
        return id === hoverNoteId ? 3 : id === selectedId ? 2 : highlightedIds.has(id) ? 1 : 0
    }
    component SlidePath: Item {
        id: path
        required property var m
        property bool ghost: false
        readonly property var note: m.note
        readonly property bool selected: !ghost && root.selectedId === note.noteId
        readonly property bool boxed: !ghost && root.highlightedIds.has(note.noteId)
        readonly property bool hovered: !ghost && (root.hoverNoteId === note.noteId || previewed)
        readonly property bool previewed: !ghost && root.branchPreviewId === note.noteId
        z: ghost ? 0 : previewed ? 4 : root.sustainLayer(note.noteId)
        readonly property string texture: root.sprite("track/slide_track" + (note.slideMine ? "_mine"
            : note.slideBreak ? "_break" : (note.slideEach ?? root.draftTrackEach) ? "_each" : ""))
        Repeater {
            model: path.m.legCount
            delegate: Item {
                id: leg
                required property int index
                objectName: (path.ghost ? "visualGhostSlideLeg_" : "visualSlideLeg_") + path.note.noteId + "_" + index
                readonly property bool wing: path.m.fan && index > 0
                readonly property point from: root.slidePoint(path.m, wing ? 0 : index, !path.ghost)
                readonly property point to: root.slidePoint(path.m, index + 1, !path.ghost)
                readonly property real length: Math.hypot(to.x - from.x, to.y - from.y)
                readonly property bool focusedLeg: path.selected
                    && path.m.route[wing ? 1 : index + 1]?.segment === root.controller?.segmentIndex
                readonly property bool emphasized: focusedLeg || path.hovered || path.boxed
                readonly property color traceColor: focusedLeg
                    ? path.note.segments.length > 1 ? "#ffdc87" : "#8fdcff"
                    : path.boxed || path.previewed ? "#71e1cf" : root.ink
                z: wing ? -1 : focusedLeg ? 1 : 0
                opacity: wing ? (emphasized ? 0.92 : 0.76) : 1
                // Local +Y runs from the end back to the start, so the skin's upward arrow points forward.
                x: to.x
                y: to.y - root.header
                transformOrigin: Item.TopLeft
                rotation: Math.atan2(to.x - from.x, from.y - to.y) * 180 / Math.PI
                Rectangle {
                    // Lay a contrasting rail behind the skin, never over its arrows.
                    visible: leg.emphasized && strip.height > 0
                    x: -width / 2
                    y: strip.y
                    width: strip.width + (leg.wing ? 2 : 4)
                    height: strip.height
                    color: "#dd10202b"
                    border.width: leg.focusedLeg && !leg.wing ? 1.5 : 1
                    border.color: leg.traceColor
                    radius: Math.min(height / 2, 3)
                }
                Item {
                    id: strip
                    width: path.m.bodyWidth * (leg.wing ? 0.65 : 1)
                    x: -width / 2
                    // Limit tiled geometry to the viewport, keeping the texture phase when scrolling.
                    readonly property real rise: leg.from.y - leg.to.y
                    y: rise > 0 ? Math.max(0, (root.header - width - leg.to.y) / rise * leg.length) : 0
                    height: Math.max(0, (rise > 0 ? Math.min(leg.length,
                        (root.height + width - leg.to.y) / rise * leg.length) : leg.length) - y)
                    clip: true
                    Image {
                        objectName: (path.ghost ? "visualGhostSlideTrack_" : "visualSlideTrack_") + path.note.noteId + "_" + leg.index
                        source: path.texture
                        transformOrigin: Item.TopLeft
                        width: Math.max(1, sourceSize.width)
                        scale: strip.width / width
                        y: -(strip.y % Math.max(1, sourceSize.height * scale))
                        height: (strip.height - y) / scale
                        fillMode: Image.TileVertically
                        verticalAlignment: Image.AlignTop
                        smooth: true
                    }
                }
                Rectangle {
                    visible: leg.index + 2 < path.m.route.length
                    width: Math.max(5, path.m.bodyWidth * 0.72)
                    height: width
                    x: -width / 2
                    y: -height / 2
                    radius: width / 2
                    color: root.panelColor
                    border.color: root.controller.selectedNote === path.note.noteId ? root.accent : root.ink
                }
            }
        }
    }
    function displayedX(m) {
        if (m.slide && m.note.groupFirst === tracedHead && previewStart) return laneX(previewStart)
        return m.note.kind === "hold" && controller?.selectedNote === m.note.noteId && controller.dragKey > 0
            ? laneX(controller.dragKey) : m.x
    }
    function marker(row, note, x, size, members = null) {
        const slide = note.kind === "slide" || note.kind === "wifi"
        const route = []
        if (slide) {
            route.push({key: note.key, fraction: 0, node: 0})
            const parts = note.segments
            for (let i = 0; i < parts.length; ++i) {
                if (parts[i].shape.startsWith("V"))
                    route.push({key: Number(parts[i].shape[1]), fraction: (i + 0.5) / parts.length, segment: i})
                route.push({key: parts[i].end, fraction: (i + 1) / parts.length, segment: i, node: i + 1})
            }
            // Read-only slides with custom timing still expose their parsed end lane.
            if (!parts.length) route.push({key: note.endKey, fraction: 1})
        }
        const fan = note.kind === "wifi" && route.length === 2
        return {row, note, x, size, members, slide, route, fan, legCount: fan ? 3 : route.length - 1,
            sustain: note.kind === "hold" || note.kind === "touch_hold" || slide,
            bodyWidth: slide ? Math.max(8, size * 0.28) : note.kind === "hold" ? size : Math.max(note.touchPad ? 8 : 3, size * 0.43)}
    }
    function noteMarkers(noteRows) {
        const result = []
        for (const row of noteRows) {
            const touches = []
            for (const note of row.notes) {
                if (note.touchPad) touches.push(note)
                else if (note.key >= 1 && note.key <= 8) result.push(marker(row, note, laneX(note.key), headSize))
            }
            if (touches.length > 2) {
                const longest = touches.reduce((a, b) => b.kind === "touch_hold"
                    && (a.kind !== "touch_hold" || b.endSecond - b.second > a.endSecond - a.second) ? b : a)
                const group = marker(row, longest, laneX(9), Math.max(20, Math.min(headSize, 22)), touches)
                group.padWidth = 41
                result.push(group)
            } else {
                const cell = touchWidth / Math.max(1, touches.length)
                const size = Math.max(18, Math.min(headSize, cell - 4, 22))
                touches.forEach((n, i) => {
                    const m = marker(row, n, touchLeft + (i + 0.5) * cell, size)
                    m.padWidth = Math.floor(Math.min(cell - 3, cell >= 41 ? 41 : 25))
                    result.push(m)
                })
            }
        }
        return result
    }
    // When dragging beyond its original end, a sustain may leave the buffered
    // rows even though the new tail is still on screen.
    property var resizingMarker: null
    onHoldingChanged: if (!holding) resizingMarker = null
    readonly property var markers: {
        const visibleNotes = noteMarkers(rows)
        const pinned = resizingMarker
        if (pinned && !rows.some(row => row.slotId === pinned.row.slotId)) visibleNotes.push(pinned)
        return visibleNotes
    }
    // Keep every branch available to hit testing, but composite a shared star only once.
    readonly property var heads: markers.filter(m => !m.slide || m.note.branchCount <= 1 || m.note.noteId === m.note.groupFirst)
    readonly property int selectedId: !pastePending && !controller?.playbackReadOnly ? controller?.selectedNote ?? -1 : -1
    readonly property int hoverNoteId: !pastePending && !pointer.boxing && !controller?.playbackReadOnly
        ? hoverMarker?.note.noteId ?? -1 : -1
    readonly property var hoveredBranch: !pointer.pressed && hoverNoteId >= 0 && hoverMarker?.slide
        && hoverMarker.note.branchCount > 1 && !pendingHold && !controller?.timelineSlidePending
        ? hoverMarker.note : null
    // Fade unrelated routes only for a persistent selection, not on every crossing.
    readonly property int tracedHead: selectedId < 0 ? -1
        : markers.find(m => m.slide && m.note.noteId === selectedId)?.note.groupFirst ?? -1
    onTracedHeadChanged: drawing.requestPaint()
    readonly property var pasteMarkers: {
        if (!visible || !pastePending || !pasteInfo.count || !(pixelsPerSecond > 0)) return []
        const margin = Math.max(headSize, 20) / pixelsPerSecond
        return noteMarkers(controller.visiblePasteRows(startSecond - margin, endSecond + margin))
    }
    readonly property var tails: markers.filter(m => m.sustain).map(m => {
        const selected = m.members?.find(n => n.noteId === controller.selectedNote && n.kind === "touch_hold")
        return selected ? marker(m.row, selected, m.x, m.size, m.members) : m
    })
    readonly property real hitSlop: 7
    readonly property real dragThreshold: 5
    function snapDistance(y) {
        // A large sprite or its hit slop can cover the next subdivision.
        // Keep a small center for precise picking and use the same snap
        // target for hover, left click and right click outside that center.
        const target = placementAt(y)
        return target ? Math.max(3, Math.abs(yAt(target.second) - y) + 0.5) : Infinity
    }
    function hitAt(x, y) {
        let nearest = []
        let best = Infinity
        let snap = -1
        for (const m of markers) {
            const dy = Math.abs(yAt(m.note.second) - y)
            const halfWidth = m.members ? touchWidth / 2 : m.size / 2
            const dx = Math.abs(m.x - x)
            if (dx > Math.max(halfWidth + hitSlop, (m.padWidth ?? 0) / 2) || dy > m.size / 2 + hitSlop) continue
            if (dy > 3 && snap < 0) snap = snapDistance(y)
            if (snap >= 0 && dy > snap) continue
            const distance = Math.hypot(dx, dy)
            if (distance < best) {
                nearest = [m]
                best = distance
            } else if (distance === best && nearest[0].row.slotId === m.row.slotId && nearest[0].x === m.x) {
                nearest.push(m)
            }
        }
        if (!nearest.length) return null
        if (nearest.length === 1) return nearest[0]
        // Coincident heads share the lane center; each keeps a slice of the hit area.
        const fraction = (x - nearest[0].x) / nearest[0].size + 0.5
        return nearest[Math.min(nearest.length - 1, Math.max(0, Math.floor(fraction * nearest.length)))]
    }
    function tailAt(x, y) {
        let best = null
        let distance = Infinity
        for (const m of tails) {
            if (!m.note.editable && !m.members) continue
            const dx = Math.abs(x - tailX(m))
            const dy = Math.abs(y - yAt(m.note.endSecond))
            const halfHeight = m.note.kind === "hold" ? Math.max(6, m.size * 0.3) : 6
            if (dx <= Math.max(6, m.bodyWidth / 2) + hitSlop && dy <= halfHeight + hitSlop && dx + dy < distance) {
                if (dy > 3 && y < yAt(m.note.endSecond) && dy > snapDistance(y)) continue
                best = m
                distance = dx + dy
            }
        }
        return best
    }
    // Hit testing, cursor and highlight must agree at a shared endpoint.
    // The central strip belongs to the incoming tap, the edges to the preceding tail.
    function pickAt(x, y) {
        const head = hitAt(x, y)
        const tail = tailAt(x, y)
        const selectedTail = tail?.members && tail.note.editable && tail.note.noteId === controller.selectedNote
        const sameGroup = selectedTail && head?.members && head.row.slotId === tail.row.slotId
        const preferHead = head && !sameGroup && (!tail || head.note.noteId !== tail.note.noteId
            && Math.abs(head.x - x) < Math.min(4, head.size / 4))
        const marker = preferHead ? head : tail || head || bodyAt(x, y)
        if (!marker) return null
        return {marker, resize: marker === tail && (!marker.members || selectedTail),
            sharedHead: !!tail && !tail.members && head?.note.noteId === tail.note.noteId}
    }
    function tailX(m) {
        return m.slide ? laneX(endpointPreview?.keys[m.note.noteId]?.[m.note.segments.length] ?? m.note.endKey)
            : displayedX(m)
    }
    function sustainEnd(m) {
        return holding && pointer.downId === m.note.noteId && Number.isFinite(pointer.draftEnd)
            ? pointer.draftEnd : m.note.endSecond
    }
    function slidePoint(m, index, draggable = true) {
        // A Wi-Fi is one editable segment. Its three simultaneous destinations
        // share a start and duration, including when 8 and 1 straddle the grid.
        const wing = m.fan && index > 1 ? (index === 2 ? -1 : 1) : 0
        const node = m.route[wing ? 1 : index]
        // A shorter chain can retire a leg during the same binding update.
        if (!node) return Qt.point(0, 0)
        const end = draggable && holding && pointer.downId === m.note.noteId && Number.isFinite(pointer.draftEnd)
            ? pointer.draftEnd : m.note.endSecond
        // A V pivot is a shape parameter, never an editable path node.
        const key = draggable && node.node !== undefined
            ? endpointPreview?.keys[m.note.noteId]?.[node.node] ?? node.key : node.key
        const lane = wing ? (key + wing + 7) % 8 + 1 : key
        return Qt.point(laneX(lane), yAt(m.note.traceSecond + node.fraction * (end - m.note.traceSecond)))
    }
    function closestSlideLeg(m, x, y) {
        let best = Infinity, segment = -1
        let a = slidePoint(m, 0)
        for (let i = 1; i <= m.legCount; ++i) {
            const b = slidePoint(m, i)
            const dx = b.x - a.x, dy = b.y - a.y
            const length2 = dx * dx + dy * dy
            const u = length2 ? Math.min(1, Math.max(0, ((x - a.x) * dx + (y - a.y) * dy) / length2)) : 0
            const distance = Math.hypot(x - a.x - u * dx, y - a.y - u * dy)
            if (distance < best) {
                best = distance
                segment = m.route[m.fan ? 1 : i].segment ?? -1
            }
            if (!m.fan) a = b
        }
        return {distance: best, segment}
    }
    function bodyAt(x, y) {
        let nearest = null
        let distance = Infinity
        for (const m of markers) {
            if (!m.sustain || y < yAt(m.note.endSecond) - hitSlop || y > yAt(m.note.second) + hitSlop) continue
            const outside = Math.max(yAt(m.note.endSecond) - y, y - yAt(m.note.second))
            if (outside > 3 && outside > snapDistance(y)) continue
            const leg = m.slide ? closestSlideLeg(m, x, y) : null
            const d = leg ? leg.distance : Math.abs(x - m.x)
            if (d <= m.bodyWidth / 2 + hitSlop && (d < distance
                    || (d === distance && m.note.noteId === selectedId))) {
                nearest = leg ? Object.assign({segment: leg.segment}, m) : m
                distance = d
            }
        }
        return nearest
    }
    readonly property bool pendingHold: controller?.tool === "hold" && controller.placementStartKey > 0
    readonly property var pendingTail: pendingHold && pointer.containsMouse && hoverLane >= 1 && hoverLane <= 8
        ? placementAt(pointer.mouseY) : null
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
    readonly property var hoverPick: pointer.containsMouse && pointer.mouseY >= header && !controller?.playbackReadOnly
        ? pickAt(pointer.mouseX, pointer.mouseY) : null
    readonly property var hoverMarker: hoverPick?.marker ?? null
    readonly property var resizeTarget: !boxTool && !pastePending && !pendingHold
        && !controller?.timelineSlidePending && !pointer.pressed && hoverPick?.resize
        ? hoverPick.marker.note : null
    readonly property var hoverPlacement: {
        if (pendingHold || controller?.timelineSlidePending || pastePending || boxTool
                || controller?.playbackReadOnly || !visible || !hoverLane || pointer.pressed || holding
                || !acceptsLane(hoverLane) || hoverMarker) return null
        return placementAt(pointer.mouseY)
    }
    readonly property bool blockedTarget: hoverPlacement?.editable === false
    readonly property var hoverGuide: blockedTarget ? null : hoverPlacement
    readonly property real touchSeekSecond: hoverLane === 9 && hoverGuide ? hoverGuide.second : NaN
    readonly property real placementSecond: hoverLane > 0 && hoverLane <= 8 && hoverGuide
        ? hoverGuide.second : NaN
    function eachAt(second) {
        return rows.some(r => Math.abs(r.second - second) < 1e-7 && r.notes.length > 0)
    }
    function placementIcon(kind, each = false) {
        if (kind.startsWith("touch")) return kind + (each ? "_each" : "")
        const flags = (controller?.defaultBreak ? "_break" : each ? "_each" : "")
            + (controller?.defaultEx ? "_ex" : "")
        return (kind === "slide" && flags ? "star" : kind) + flags
    }
    // The first beat can leave the viewport while the tail is being dragged.
    // Resolve it once per placement, independently of the virtualized rows.
    readonly property var draftHeads: {
        if (!controller?.timelineSlidePending) return []
        const at = controller.placementStartSecond
        return controller.visibleRows(at - 1e-7, at + 1e-7)
            .find(row => Math.abs(row.second - at) < 1e-7)?.notes ?? []
    }
    readonly property string draftStarIcon: {
        const shared = n => n.slideShape && n.key === controller?.placementStartKey
        const sprite = placementIcon("slide", draftHeads.some(n => !shared(n)))
        return draftHeads.some(shared) ? (sprite === "slide" ? "star" : sprite) + "_double" : sprite
    }
    readonly property var slideDraft: {
        if (!controller?.timelineSlidePending || hoverLane < 1 || hoverLane > 8) return null
        const defaults = controller.slidePreset + controller.defaultSlideBreak
        const target = placementAt(pointer.mouseY)
        const note = target && controller.timelineSlidePreview(target, hoverLane)
        if (!note?.segments) return null
        return marker({notes: [...draftHeads, note]}, note, laneX(note.key), headSize)
    }
    // Mirror only a valid, snapped track draft. A tap at the start can change
    // the head's color without making the slide itself an Each.
    readonly property bool draftTrackEach: draftHeads.some(n => !!n.slideShape)
    readonly property var discDraft: !slideDraft ? null : {
        "start": slideDraft.note.key, "end": slideDraft.note.endKey,
        "icon": draftStarIcon,
        "each": draftTrackEach, "slideBreak": slideDraft.note.slideBreak
    }
    function alignPaste() {
        if (!pastePending) return
        pointer.pasteY = NaN
        controller.alignPasteToPlayhead()
        pannedSecond = NaN
        const target = controller.pasteInfo.second
        const y = yAt(target)
        if (y < header + headSize || y > height - headSize) panTo(target)
        forceActiveFocus()
    }
    function nudgePaste(steps) {
        if (!pastePending || !pasteInfo.count) return
        pointer.pasteY = NaN
        const next = controller.stepSecond(pasteInfo.second, subdivision, steps)
        if (next === pasteInfo.second) return
        const guide = controller.guideAt(next, subdivision)
        if (guide.second === undefined) return
        controller.updatePastePreview(guide)
        const y = yAt(next)
        if (y < header + headSize || y > height - headSize) panTo(next)
    }
    function updatePasteAt(y) {
        if (!pastePending || !Number.isFinite(y) || y < header || y >= height) return false
        const guide = controller.guideAt(anchor + (lockY - y) / pixelsPerSecond, subdivision)
        if (guide.second === undefined) return false
        controller.updatePastePreview(guide)
        return true
    }
    readonly property var waveformRows: {
        const peak = timeline?.waveformPeak ?? 0
        return visible && peak > 0 && height > header
            ? timeline.waveformPeaks(startSecond, endSecond, Math.ceil(height - header)) : []
    }
    function drawWaveform(ctx) {
        const count = waveformRows.length
        if (!count) return
        const center = (gutter + touchLeft) / 2
        const scale = (touchLeft - gutter) * 0.375 / waveformPeak
        const step = (height - header) / count
        ctx.beginPath()
        ctx.moveTo(center, height)
        for (let i = 0; i < count; ++i)
            ctx.lineTo(center + waveformRows[i] * scale, height - (i + 0.5) * step)
        ctx.lineTo(center, header)
        for (let i = count - 1; i >= 0; --i)
            ctx.lineTo(center - waveformRows[i] * scale, height - (i + 0.5) * step)
        ctx.closePath()
        ctx.fillStyle = "#69c2c8"
        ctx.globalAlpha = 0.20
        ctx.fill()
    }
    function paintLanes(ctx) {
        ctx.fillStyle = panelColor
        ctx.fillRect(0, 0, width, height)
        ctx.fillStyle = Qt.lighter(panelColor, 1.16)
        ctx.fillRect(0, 0, gutter, height)
        ctx.fillRect(touchLeft, 0, touchWidth, height)
        ctx.fillStyle = Qt.lighter(panelColor, 1.11)
        for (let i = 0; i < 8; i += 2)
            ctx.fillRect(Math.round(gutter + laneWidth * i), header, laneWidth, height - header)
        ctx.fillStyle = Qt.lighter(panelColor, 1.42)
        ctx.fillRect(0, 0, width, header)
        ctx.fillStyle = lineColor
        ctx.fillRect(0, header - 1, width, 1)
        for (let i = 0; i <= 8; ++i) {
            const x = Math.round(gutter + i * laneWidth)
            ctx.fillStyle = i === 4 ? Qt.lighter(lineColor, 1.5) : lineColor
            ctx.globalAlpha = i === 0 || i === 4 || i === 8 ? 1 : 0.65
            ctx.fillRect(x, 0, 1, height)
        }
        ctx.globalAlpha = 1
        ctx.font = canvasFont(10, true)
        ctx.textAlign = "center"
        ctx.textBaseline = "middle"
        ctx.fillStyle = muted
        ctx.fillText("BPM", (measureWidth + gutter) / 2, header / 2)
        ctx.fillText("#", measureWidth / 2, header / 2)
    }
    function paintGuides(ctx) {
        ctx.fillStyle = "#64738b"
        ctx.globalAlpha = 0.16
        for (const row of rows) {
            if (row.notes.length)
                ctx.fillRect(gutter, drawing.align(yAt(row.second)), width - gutter, drawing.align(1))
        }

        // Keep a bright snap mark on each key above the quieter connecting rules.
        const span = Math.max(3, Math.round(laneWidth * 0.20))
        const thin = drawing.align(1), thick = drawing.align(2)
        for (const guide of guides) {
            const y = drawing.align(yAt(guide.second))
            const bar = guide.level === "bar"
            const beat = guide.level === "quarter"
            switch (guide.level) {
            case "bar": ctx.fillStyle = "#e9eef5"; break
            case "quarter": ctx.fillStyle = "#a3afbf"; break
            case "eighth": ctx.fillStyle = "#537f90"; break
            case "triplet": ctx.fillStyle = "#716483"; break
            default: ctx.fillStyle = "#454e60"
            }
            ctx.globalAlpha = bar ? 0.52 : beat ? 0.38 : 0.32
            ctx.fillRect(gutter, y, width - gutter, thin)
            ctx.globalAlpha = 1
            const size = bar ? span + 2 : beat ? span : Math.max(3, span - 3)
            for (let lane = 1; lane <= 9; ++lane)
                ctx.fillRect(drawing.align(laneX(lane) - size / 2), y, size, bar ? thick : thin)
        }
        for (const guide of guideLabels) {
            const y = drawing.align(yAt(guide.second))
            if (y < header + 7 || y > height - 7) continue
            const bar = guide.level === "bar"
            ctx.fillStyle = bar ? "#e9eef5" : "#a3afbf"
            const size = Math.floor((measureWidth - 3) * 1.48 / guide.label.length)
            ctx.font = canvasFont(Math.max(8, Math.min(bar ? 12 : 10, size)), bar)
            ctx.fillText(guide.label, measureWidth / 2, y)
        }
    }
    function paintChart(ctx) {
        paintLanes(ctx)
        if (!controller?.enabled || height <= header) return
        ctx.save()
        ctx.beginPath()
        ctx.rect(0, header, width, height - header)
        ctx.clip()
        drawWaveform(ctx)
        paintGuides(ctx)
        for (const row of rows) {
            if (row.editable !== false) continue
            const y = drawing.align(yAt(row.second))
            ctx.fillStyle = "#2bffbf66"
            ctx.fillRect(gutter, y - 4, width - gutter, 9)
            ctx.fillStyle = "#ffd58e"
            ctx.fillRect(gutter, y - 4, 3, 9)
        }
        drawSlideWaits(ctx, heads, muted, tracedHead)
        if (pastePaths) drawSlideWaits(ctx, pastePaths, accent)
        if (slideDraft) drawSlideWaits(ctx, [slideDraft], accent)
        ctx.globalAlpha = 1
        ctx.fillStyle = "#ef5364"
        const y = drawing.align(yAt(cursor))
        ctx.fillRect(gutter, y, width - gutter, drawing.align(2))
        ctx.beginPath()
        ctx.moveTo(width, y - 5)
        ctx.lineTo(width - 7, y + 1)
        ctx.lineTo(width, y + 7)
        ctx.fill()
        ctx.restore()
    }
    function drawSlideWaits(ctx, noteMarkers, color, focused = -1) {
        for (const m of noteMarkers) {
            if (!m.slide || m.note.noteId !== m.note.groupFirst) continue
            const emphasis = focused >= 0 && m.note.noteId === focused
            const x = emphasis && previewStart ? laneX(previewStart) : m.x
            ctx.globalAlpha = emphasis ? 0.95 : 0.42
            ctx.fillStyle = emphasis ? "#8fdcff" : color
            const top = yAt(m.note.traceSecond)
            const bottom = Math.min(height, yAt(m.note.second))
            for (let y = top + Math.max(0, Math.floor((header - top) / 7)) * 7; y < bottom; y += 7)
                ctx.fillRect(drawing.align(x - (emphasis ? 1 : 0.5)), y, emphasis ? 2 : 1, Math.min(3, bottom - y))
        }
    }
    VisualChartCanvas {
        id: drawing
        objectName: "visualTrackBackground"
        renderScale: Theme.uiScale
        anchors.fill: parent
        onPaint: root.paintChart(beginFrame())
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
    }
    onRowsChanged: drawing.requestPaint()
    onWaveformRowsChanged: drawing.requestPaint()
    onPixelsPerSecondChanged: {
        drawing.requestPaint()
        updatePasteAt(pointer.pasteY)
    }
    onAnchorChanged: {
        drawing.requestPaint()
        updatePasteAt(pointer.pasteY)
        if (!holding) closeTouches()
    }
    // Moving plain paste ghosts changes scene items only. Repaint the grid
    // and waveform for a change to the dashed wait lines, including removal.
    readonly property var pastePaths: {
        const paths = pasteMarkers.filter(m => m.slide)
        return paths.length ? paths : null
    }
    onPastePathsChanged: drawing.requestPaint()
    // The wait line starts at the fixed head, independently of the moving endpoint.
    readonly property int draftHead: slideDraft?.note.key ?? 0
    onDraftHeadChanged: drawing.requestPaint()
    onCursorChanged: drawing.requestPaint()
    onGuidesChanged: drawing.requestPaint()
    onInkChanged: drawing.requestPaint()
    onLineColorChanged: drawing.requestPaint()
    onPanelColorChanged: drawing.requestPaint()
    onMutedChanged: drawing.requestPaint()
    onFontFamilyChanged: drawing.requestPaint()
    onAccentChanged: drawing.requestPaint()
    // Hover only changes the small header cells. The waveform and grid cache
    // stay intact while the pointer crosses lanes.
    Repeater {
        model: 9
        delegate: Rectangle {
            id: labelCell
            required property int index
            readonly property int lane: index + 1
            readonly property bool hot: root.hoverLane === lane && !root.controller?.playbackReadOnly
            objectName: "visualLaneHeader_" + lane
            x: Math.round(root.laneX(lane) - width / 2)
            width: lane === 9 ? root.touchWidth : root.laneWidth
            height: root.header
            color: hot ? Qt.alpha(root.accent, 0.20) : "transparent"
            Rectangle {
                visible: labelCell.hot
                anchors.bottom: parent.bottom
                width: parent.width
                height: 2
                color: root.accent
            }
            Text {
                anchors.centerIn: parent
                text: labelCell.lane === 9 ? "T" : String(labelCell.lane)
                color: labelCell.hot ? Qt.tint(root.ink, Qt.alpha(root.accent, 0.30))
                    : labelCell.lane === 9 ? "#82d8e6" : root.ink
                font.family: root.fontFamily
                font.pixelSize: 12
                font.bold: true
            }
        }
    }
    Item {
        width: root.gutter
        height: root.header
        HoverHandler { id: tempoHelp }
        Tooltip {
            visible: tempoHelp.hovered && !root.pastePending
            text: qsTrId("visual.drag_tempo")
        }
    }
    Item {
        x: root.touchLeft
        width: root.touchWidth
        height: root.header
        HoverHandler { id: touchHelp }
        Tooltip {
            visible: touchHelp.hovered && !root.pastePending
            text: qsTrId("visual.touch_hint")
        }
    }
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
            objectName: "visualLaneHighlight"
            visible: root.hoverLane > 0 && !root.boxTool && !root.pastePending && !root.controller?.playbackReadOnly
                && (!!root.hoverGuide || !!root.hoverMarker || !!root.pendingTail || !!root.slideDraft)
            x: root.hoverLane === 9 ? root.touchLeft : root.gutter + (root.hoverLane - 1) * root.laneWidth
            width: root.hoverLane === 9 ? root.touchWidth : root.laneWidth
            height: parent.height
            color: root.accent
            opacity: 0.085
        }
        Rectangle {
            visible: !!root.hoverGuide
            x: root.gutter
            y: root.yAt(root.hoverGuide?.second ?? 0) - root.header
            width: root.width - x
            height: 2
            color: root.accent
            opacity: 0.55
        }
        HoldStrip {
            visible: !!root.hoverGuide && root.hoverLane < 9 && root.controller?.tool === "hold"
            icon: root.placementIcon("hold", visible && root.eachAt(root.hoverGuide?.second))
            centerX: root.laneX(root.hoverLane)
            headY: root.yAt(root.hoverGuide?.second ?? 0) - root.header
            tailY: headY
            width: root.headSize
            opacity: 0.4
        }
        Image {
            objectName: "visualHoverGhost"
            visible: !!root.hoverGuide && (root.controller?.tool === "tap" || root.controller?.tool === "slide")
            width: root.headSize
            height: width
            x: root.laneX(root.hoverLane) - width / 2
            y: root.yAt(root.hoverGuide?.second ?? 0) - root.header - height / 2
            source: {
                if (!visible) return ""
                return root.sprite(root.placementIcon(root.controller.tool, root.eachAt(root.hoverGuide.second)))
            }
            fillMode: Image.PreserveAspectFit
            opacity: 0.4
            mipmap: true
        }
        Loader {
            active: !!root.slideDraft
            sourceComponent: SlidePath {
                objectName: "visualTrackSlideDraft"
                m: root.slideDraft
                ghost: true
                opacity: 0.4
            }
        }
        // Keep the active sustain above crossings, but underneath every note head.
        Item {
            anchors.fill: parent
            MarkerLayer {
                id: sustainFocus
                batch: root.tails.filter(m => !m.slide)
                delegate: Rectangle {
                    required property int markerIndex
                    property var modelData: sustainFocus.entries[markerIndex]
                    readonly property var m: modelData
                    readonly property bool selected: root.selectedId === m.note.noteId
                    readonly property bool boxed: m.members ? m.members.some(n => root.highlightedIds.has(n.noteId))
                                                           : root.highlightedIds.has(m.note.noteId)
                    readonly property bool hovered: root.hoverNoteId === m.note.noteId
                    readonly property bool ring: m.note.kind === "hold"
                    readonly property real endY: root.yAt(root.sustainEnd(m)) - root.header
                    readonly property real startY: root.yAt(m.note.second) - root.header
                    objectName: "visualSustainFocus_" + m.note.noteId
                    z: root.sustainLayer(m.note.noteId)
                    visible: (selected || boxed || hovered) && !root.controller?.playbackReadOnly
                    width: m.bodyWidth + 6
                    x: root.tailX(m) - width / 2
                    y: Math.max(-width, endY - (ring ? width / 2 : 3))
                    height: Math.max(0, Math.min(root.height, startY + (ring ? width / 2 : 3)) - y)
                    radius: ring ? width * 0.37 : 5
                    border.color: boxed ? "#71e1cf" : selected ? "#8fdcff" : "#c1e5f6"
                    border.width: selected || boxed ? 1.5 : 1
                    color: ring && (hovered || selected) ? Qt.tint(root.panelColor, Qt.alpha(border.color, 0.14))
                        : Qt.alpha(border.color, selected || boxed ? 0.15 : 0.08)
                }
            }
            MarkerLayer {
                id: holdBodies
                batch: root.markers.filter(m => m.note.kind === "hold")
                delegate: HoldStrip {
                    required property int markerIndex
                    property var modelData: holdBodies.entries[markerIndex]
                    objectName: "visualHoldBody_" + noteId
                    noteId: modelData.note.noteId
                    z: root.sustainLayer(noteId)
                    icon: modelData.note.icon
                    width: modelData.size
                    centerX: root.displayedX(modelData)
                    tailY: root.yAt(root.sustainEnd(modelData)) - root.header
                    headY: root.yAt(modelData.note.second) - root.header
                    opacity: modelData.note.editable ? 1 : 0.62
                }
            }
            MarkerLayer {
                id: slidesLayer
                batch: root.markers.filter(m => m.slide)
                delegate: SlidePath {
                    required property int markerIndex
                    property var modelData: slidesLayer.entries[markerIndex]
                    m: modelData
                    opacity: selected || boxed || hovered ? 1
                        : root.tracedHead >= 0 ? (m.note.groupFirst === root.tracedHead ? 0.70 : 0.52)
                        : !m.note.editable ? 0.62 : root.selectedId >= 0 || root.highlightedIds.size > 0 ? 0.78 : 1
                }
            }
            MarkerLayer {
                id: touchBodies
                batch: root.markers.filter(m => m.note.kind === "touch_hold")
                delegate: Item {
                    id: lengthBar
                    z: root.sustainLayer(m.note.noteId)
                    required property int markerIndex
                    property var modelData: touchBodies.entries[markerIndex]
                    readonly property var m: modelData
                    readonly property color tint: m.note.isBreak ? "#ff7950" : m.row.notes.length > 1
                        ? "#ffe15b" : m.note.touchPad ? "#69dbcf" : "#fa89bf"
                    readonly property real topY: root.yAt(root.sustainEnd(m)) - root.header
                    readonly property real bottomY: root.yAt(m.note.second) - root.header
                    x: m.x - width / 2
                    width: m.bodyWidth
                    Rectangle {
                        objectName: "visualHoldBody_" + lengthBar.m.note.noteId
                        width: lengthBar.width
                        y: Math.max(-width, lengthBar.topY)
                        height: Math.max(0, Math.min(root.height, lengthBar.bottomY) - y)
                        radius: width / 2
                        color: lengthBar.tint
                        opacity: lengthBar.m.note.editable ? 0.82 : 0.42
                        border.color: lengthBar.m.note.isEx ? "#ffffff" : Qt.lighter(color, 1.3)
                        border.width: lengthBar.m.note.isEx ? 2 : 1
                        Rectangle {
                            visible: parent.height > 8
                            width: Math.max(2, Math.round(parent.width * 0.34))
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            anchors.topMargin: 3
                            anchors.bottomMargin: 3
                            radius: width / 2
                            color: "#ffffff"
                            opacity: 0.36
                        }
                    }
                }
            }
        }
        Image {
            objectName: "visualTrackSlideStart"
            visible: !!root.controller?.timelineSlidePending
            x: root.laneX(root.controller?.placementStartKey || 1) - width / 2
            y: root.yAt(root.controller?.placementStartSecond ?? 0) - root.header - height / 2
            width: root.headSize
            height: width
            source: visible ? root.sprite(root.draftStarIcon) : ""
            fillMode: Image.PreserveAspectFit
            opacity: 0.4
            mipmap: true
        }
        HoldStrip {
            id: pendingStrip
            objectName: "visualPendingHold"
            visible: root.pendingHold
            opacity: 0.65
            width: root.headSize
            centerX: root.laneX(root.controller?.placementStartKey ?? 1)
            readonly property real start: root.controller?.placementStartSecond ?? 0
            headY: root.yAt(start) - root.header
            tailY: root.yAt(Math.max(start, root.pendingTail?.second ?? start)) - root.header
            icon: root.placementIcon("hold", visible && root.eachAt(start))
        }
        Rectangle {
            objectName: "visualHoldStartAnchor"
            visible: root.pendingHold
            x: pendingStrip.centerX - width / 2
            y: pendingStrip.headY - height / 2
            width: root.headSize + 6
            height: width
            radius: width / 2
            color: "transparent"
            border.color: root.accent
            border.width: 2
        }
        HoldStrip {
            visible: root.holding && pointer.drawLength && pointer.ringHold && Number.isFinite(pointer.draftEnd)
            icon: root.placementIcon("hold", pointer.draftEach)
            width: root.headSize
            headY: root.yAt(pointer.headTime) - root.header
            tailY: root.yAt(Number.isFinite(pointer.draftEnd) ? pointer.draftEnd : pointer.headTime) - root.header
            centerX: pointer.draftX
            opacity: 0.65
        }
        Rectangle {
            visible: root.holding && !pointer.ringHold && !pointer.slideTail && Number.isFinite(pointer.draftEnd)
            x: pointer.draftX - width / 2
            y: root.yAt(Number.isFinite(pointer.draftEnd) ? pointer.draftEnd : pointer.headTime) - root.header
            width: Math.max(5, root.headSize * 0.45)
            height: Math.max(3, root.yAt(pointer.headTime) - root.header - y)
            color: "#748ae2e1"
            border.color: "white"
            radius: 3
        }
        MarkerLayer {
            id: headsLayer
            batch: root.heads
            delegate: Item {
                id: head
                required property int markerIndex
                property var modelData: headsLayer.entries[markerIndex]
                readonly property var note: modelData.note
                readonly property string sprite: root.sprite(note.icon)
                readonly property var notes: modelData.members ?? (modelData.slide && note.branchCount > 1
                    ? modelData.row.notes.filter(n => n.groupFirst === note.groupFirst) : [note])
                readonly property bool selected: root.selectedId >= 0 && notes.some(n => n.noteId === root.selectedId)
                readonly property bool hovered: !pointer.pressed && root.hoverNoteId >= 0 && !root.pendingHold
                    && !root.controller?.timelineSlidePending && notes.some(n => n.noteId === root.hoverNoteId)
                x: root.displayedX(modelData) - width / 2
                y: root.yAt(note.second) - root.header - height / 2
                width: modelData.padWidth ?? modelData.size
                height: modelData.size
                Image {
                    objectName: "visualNote_" + head.note.noteId
                    anchors.fill: parent
                    visible: head.note.kind !== "hold"
                    source: visible && !head.modelData.padWidth && head.note.icon ? head.sprite : ""
                    fillMode: Image.PreserveAspectFit
                    opacity: head.note.editable ? 1 : 0.62
                    mipmap: true
                }
                Loader {
                    anchors.fill: parent
                    active: !!head.modelData.padWidth
                    sourceComponent: PadLabel { marker: head.modelData }
                }
                Text {
                    anchors.centerIn: parent
                    visible: !head.modelData.members && !head.note.touchPad && !head.note.icon
                    text: "?"
                    font.pixelSize: Math.max(8, Math.min(12, head.width * 0.6))
                    font.bold: true
                    style: Text.Outline
                    styleColor: "#17202a"
                    color: root.muted
                }
                Rectangle {
                    readonly property int outset: head.modelData.padWidth ? 1 : 3
                    x: -outset
                    y: -outset
                    width: parent.width + 2 * outset
                    height: parent.height + 2 * outset
                    objectName: "visualHeadFocus_" + head.note.noteId
                    readonly property bool boxed: root.highlightedIds.size > 0 && head.notes.some(n => root.highlightedIds.has(n.noteId))
                    visible: head.selected || boxed || head.hovered
                    color: head.selected || boxed ? "#2271e1cf" : "transparent"
                    border.color: boxed ? "#71e1cf" : head.selected ? "#8fdcff" : "#f4fcff"
                    border.width: head.selected || boxed ? 2 : 1
                    radius: head.modelData.padWidth ? 5 : width / 2
                }
                Image {
                    visible: head.note.kind !== "hold" && head.selected && root.controller.dragKey > 0
                        && !root.endpointPreview && !root.invalidHeadDrop && !root.controller.slideStrokeStart
                    x: root.gutter + (root.controller.dragKey - 0.5) * root.laneWidth - head.modelData.x
                    width: head.width
                    height: width
                    source: visible ? head.sprite : ""
                    fillMode: Image.PreserveAspectFit
                    opacity: 0.55
                }
            }
        }
        Rectangle {
            objectName: "visualInvalidHeadDrop"
            z: 1
            readonly property var target: root.invalidHeadDrop
                ? root.markers.find(m => m.note.noteId === root.selectedId) : null
            visible: !!target
            x: visible ? root.laneX(root.controller.dragKey) - width / 2 : 0
            y: visible ? root.yAt(target.note.second) - root.header - height / 2 : 0
            width: Math.max(15, root.headSize + 2)
            height: width
            radius: width / 2
            color: "#e3411425"
            border.color: "#ff95a1"
            border.width: 2
            Rectangle {
                anchors.centerIn: parent
                width: parent.width - 3
                height: 2
                rotation: 45
                color: parent.border.color
            }
        }
        MarkerLayer {
            id: tailCaps
            batch: root.tails
            delegate: Rectangle {
                required property int markerIndex
                property var modelData: tailCaps.entries[markerIndex]
                objectName: "visualHoldTail_" + modelData.note.noteId
                readonly property bool highlighted: modelData.note.editable
                    && (root.selectedId === modelData.note.noteId || root.hoverNoteId === modelData.note.noteId)
                readonly property bool drawCap: highlighted && grip.marker?.note.noteId !== modelData.note.noteId
                x: root.tailX(modelData) - width / 2
                readonly property bool ring: modelData.note.kind === "hold"
                y: root.yAt(root.sustainEnd(modelData)) - root.header - (ring || modelData.slide ? height / 2 : 0)
                width: modelData.bodyWidth
                height: ring ? Math.max(8, width * 0.6) : Math.min(6, width / 2)
                radius: height / 2
                color: drawCap && !ring ? root.accent : "transparent"
                border.color: root.ink
                border.width: drawCap ? 1 : 0
            }
        }
        // Use one grip for the entire viewport. A coincident head owns the
        // center of the hit area, so show only the two draggable edges there.
        Item {
            id: grip
            objectName: "visualTailGrip"
            readonly property var marker: {
                if (root.boxTool || root.pastePending || root.pendingHold || root.controller?.timelineSlidePending
                        || root.controller?.playbackReadOnly || root.endpointPreview) return null
                const id = root.resizeTarget?.noteId ?? root.selectedId
                if (id < 0) return null
                return root.tails.find(m => m.note.noteId === id && m.note.editable) ?? null
            }
            readonly property bool hot: !!root.resizeTarget || (root.holding && pointer.tailHandle)
            readonly property real at: marker ? root.sustainEnd(marker) : 0
            readonly property bool split: !!marker && root.heads.some(h =>
                Math.abs(h.note.second - at) * root.pixelsPerSecond < h.size / 2 + 4
                && Math.abs(h.x - x) <= (h.padWidth ?? h.size) / 2 + 3)
            readonly property color edge: hot ? "#71e1cf" : "#8fdcff"
            visible: !!marker
            x: marker ? root.tailX(marker) : 0
            y: marker ? root.yAt(at) - root.header : 0
            Rectangle {
                visible: !grip.split
                width: Math.min(18, Math.max(12, root.laneWidth * 0.72))
                height: 9
                x: -width / 2
                y: -height / 2
                radius: 3
                color: grip.hot ? grip.edge : "#10202b"
                border.color: grip.hot ? "#173441" : grip.edge
                Column {
                    anchors.centerIn: parent
                    spacing: 2
                    Repeater {
                        model: 2
                        Rectangle {
                            width: 8
                            height: 1
                            color: grip.hot ? "#10202b" : grip.edge
                        }
                    }
                }
            }
            Repeater {
                model: grip.split ? 2 : 0
                Rectangle {
                    required property int index
                    width: 5
                    height: 9
                    x: (index ? 1 : -1) * Math.min(10, root.laneWidth * 0.40) - width / 2
                    y: -height / 2
                    radius: 2
                    color: grip.edge
                    border.color: "#10202b"
                }
            }
        }
        Rectangle {
            objectName: "visualBlockedCell"
            visible: root.blockedTarget
            x: root.laneX(root.hoverLane) - width / 2
            y: visible ? root.yAt(root.hoverPlacement.second) - root.header - height / 2 : 0
            width: Math.max(12, Math.min(22, root.laneWidth - 1))
            height: width
            radius: 4
            color: "#362917"
            border.color: "#ffcf80"
            ControlsImpl.IconImage {
                anchors.centerIn: parent
                width: parent.width - 3
                height: width
                color: parent.border.color
                source: Theme.iconUrl("lock.svg")
                sourceSize: Theme.iconSourceSize(width, height)
            }
        }
        // The T lane sets the time. Only a sensor tap on the disc places a Touch.
        Rectangle {
            objectName: "visualTouchSeek"
            visible: Number.isFinite(root.touchSeekSecond)
            x: root.laneX(9) - width / 2
            y: visible ? root.yAt(root.touchSeekSecond) - root.header - height / 2 : 0
            width: 23
            height: 19
            radius: 4
            color: "#112b34"
            border.color: "#71e1cf"
            ControlsImpl.IconImage {
                anchors.centerIn: parent
                width: 15
                height: width
                source: Theme.iconUrl("locate-note.svg")
                sourceSize: Theme.iconSourceSize(width, height)
                color: parent.border.color
            }
        }
        // Short notches above the skins keep the exact snap visible, even if
        // a dense chord partly covers the translucent note.
        Item {
            id: snapNotches
            objectName: "visualSnapCursor"
            visible: Number.isFinite(root.placementSecond)
            width: root.laneWidth - 2
            height: 4
            x: root.laneX(root.hoverLane) - width / 2
            y: visible ? root.yAt(root.placementSecond) - root.header - height / 2 : 0
            Repeater {
                model: 2
                delegate: Rectangle {
                    required property int index
                    width: Math.max(3, Math.min(10, (snapNotches.width - root.headSize) / 2))
                    height: 4
                    radius: 1.5
                    x: index ? snapNotches.width - width : 0
                    color: "#b5fff0"
                    border.color: "#162933"
                }
            }
        }
        Item {
            id: pasteLayer
            objectName: "visualPastePreview"
            visible: root.pastePending
            opacity: 0.68
            anchors.fill: parent
            readonly property color tint: root.pasteBlocked ? "#ffbd63" : "#7bf4d3"
            readonly property real firstY: root.yAt(root.pasteInfo.second ?? 0) - root.header
            readonly property real lastY: root.yAt(root.pasteInfo.endSecond ?? 0) - root.header
            Rectangle {
                visible: !!root.pasteInfo.count
                x: root.gutter
                width: root.width - x
                y: Math.max(-2, pasteLayer.lastY - root.headSize * 0.65)
                height: Math.max(0, Math.min(parent.height, pasteLayer.firstY + root.headSize * 0.65) - y)
                color: Qt.alpha(pasteLayer.tint, 0.15)
                border.color: Qt.alpha(pasteLayer.tint, 0.70)
            }
            Rectangle {
                visible: !!root.pasteInfo.count
                x: root.gutter
                width: root.width - x
                height: 2
                y: Math.round(pasteLayer.firstY)
                color: pasteLayer.tint
            }
            MarkerLayer {
                id: pasteSlides
                batch: root.pastePaths ?? []
                delegate: SlidePath {
                    required property int markerIndex
                    property var modelData: pasteSlides.entries[markerIndex]
                    m: modelData
                    ghost: true
                }
            }
            MarkerLayer {
                id: pasteHeads
                batch: root.pasteMarkers
                delegate: Item {
                    id: pastedNote
                    required property int markerIndex
                    property var modelData: pasteHeads.entries[markerIndex]
                    readonly property var note: modelData.note
                    readonly property real head: root.yAt(note.second) - root.header
                    readonly property real tail: root.yAt(note.endSecond) - root.header
                    readonly property bool showHead: !modelData.slide || note.noteId === note.groupFirst
                    readonly property bool overlap: showHead && (!!note.overlap || !!modelData.members?.some(n => n.overlap))
                    Rectangle {
                        visible: pastedNote.showHead
                        x: pastedNote.modelData.x - width / 2
                        y: pastedNote.head - height / 2
                        width: pastedNote.modelData.size + 6
                        height: width
                        radius: width / 2
                        border.width: 2
                        border.color: pastedNote.overlap ? "#ffbd63" : pasteLayer.tint
                        color: Qt.alpha(border.color, 0.14)
                    }
                    HoldStrip {
                        visible: pastedNote.note.kind === "hold"
                        icon: visible ? pastedNote.note.icon : ""
                        centerX: pastedNote.modelData.x
                        width: pastedNote.modelData.size
                        headY: pastedNote.head
                        tailY: pastedNote.tail
                    }
                    Rectangle {
                        visible: pastedNote.note.kind === "touch_hold"
                        x: pastedNote.modelData.x - width / 2
                        y: Math.max(-width, pastedNote.tail)
                        width: pastedNote.modelData.bodyWidth
                        height: Math.max(0, Math.min(root.height, pastedNote.head) - y)
                        radius: width / 2
                        color: "#69dbcf"
                    }
                    Image {
                        objectName: "visualPasteGhost_" + pastedNote.note.noteId
                        visible: pastedNote.note.kind !== "hold"
                            && (!pastedNote.modelData.slide || pastedNote.note.noteId === pastedNote.note.groupFirst)
                        width: pastedNote.modelData.padWidth ?? pastedNote.modelData.size
                        height: pastedNote.modelData.size
                        x: pastedNote.modelData.x - width / 2
                        y: pastedNote.head - height / 2
                        source: visible && !pastedNote.modelData.padWidth ? root.sprite(pastedNote.note.icon) : ""
                        fillMode: Image.PreserveAspectFit
                        mipmap: true
                        Loader {
                            anchors.fill: parent
                            active: !!pastedNote.modelData.padWidth
                            sourceComponent: PadLabel { marker: pastedNote.modelData; ghost: true }
                        }
                    }
                    Loader {
                        active: pastedNote.overlap
                        x: Math.min(root.width - 14, pastedNote.modelData.x + pastedNote.modelData.size * 0.28)
                        y: pastedNote.head - pastedNote.modelData.size * 0.46 - 7
                        sourceComponent: Rectangle {
                            objectName: "visualPasteOverlap_" + pastedNote.note.noteId
                            width: 14
                            height: 14
                            radius: 4
                            color: "#ffcb78"
                            border.color: "#482d01"
                            Text {
                                anchors.centerIn: parent
                                text: "!"
                                font.bold: true
                                font.pixelSize: 11
                                color: "#302006"
                            }
                        }
                    }
                }
            }
        }
        Item {
            objectName: "visualPasteBlockedRow"
            visible: root.pasteBlocked
            y: visible ? root.yAt(root.pasteInfo.blockedSecond) - root.header : 0
            width: root.width
            Rectangle {
                x: root.gutter
                width: root.width - x
                y: -1
                height: 2
                color: "#ccffbd63"
            }
            Rectangle {
                x: root.gutter - 21
                y: -height / 2
                width: 20
                height: 19
                radius: 4
                color: "#362917"
                border.color: "#ffcf80"
                ControlsImpl.IconImage {
                    anchors.centerIn: parent
                    width: 15
                    height: width
                    color: parent.border.color
                    source: Theme.iconUrl("lock.svg")
                    sourceSize: Theme.iconSourceSize(width, height)
                }
            }
        }
    }
    readonly property bool boxGesture: pointer.boxing
    readonly property bool draggingBox: pointer.boxing && pointer.boxMoved
    readonly property real boxTargetSecond: pointer.secondAt(pointer.boxEnd.y)
    function notesInBox(p) {
        if (!controller?.mapReady || controller.mapEpoch !== pointer.boxEpoch) return []
        const start = pointer.boxStartSecond
        const end = pointer.secondAt(p.y)
        const left = Math.min(pointer.down.x, p.x)
        const right = Math.max(pointer.down.x, p.x)
        const inside = x => x >= left && x <= right
        const lanes = []
        for (let i = 1; i <= 9; ++i)
            if (inside(laneX(i))) lanes.push(i)
        return controller.noteHeadsBetween(Math.min(start, end) - 1e-7, Math.max(start, end) + 1e-7, lanes,
            inside(touchLeft + touchWidth * 0.25), inside(touchLeft + touchWidth * 0.75))
    }
    readonly property var highlightedIds: new Set(pointer.boxing ? notesInBox(pointer.boxEnd)
        : pastePending ? [] : (controller?.boxNotes ?? []))
    readonly property int dragSelectionCount: draggingBox ? highlightedIds.size : -1
    Rectangle {
        id: marquee
        objectName: "visualBoxRectangle"
        visible: root.draggingBox
        readonly property real startY: root.yAt(pointer.boxStartSecond)
        x: Math.max(root.gutter, Math.min(pointer.down.x, pointer.boxEnd.x))
        y: Math.max(root.header, Math.min(startY, pointer.boxEnd.y))
        width: Math.max(0, Math.min(root.width, Math.max(pointer.down.x, pointer.boxEnd.x)) - x)
        height: Math.max(0, Math.min(root.height, Math.max(startY, pointer.boxEnd.y)) - y)
        border.color: "#81ead5"
        border.width: 1
        color: "#295fe1c4"
        radius: 3
        Rectangle {
            visible: marquee.width > 2 && marquee.height > 2
            width: 7
            height: 7
            radius: 2
            x: (pointer.boxEnd.x > pointer.down.x ? parent.width : 0) - width / 2
            y: (pointer.boxEnd.y > marquee.startY ? parent.height : 0) - height / 2
            color: "#cbfff3"
            border.color: "#28584c"
        }
    }
    readonly property real draftSecond: {
        if (controller?.timelineSlidePending) return slideDraft?.note.endSecond ?? NaN
        if (pendingHold) return pendingTail?.second > controller.placementStartSecond ? pendingTail.second : NaN
        return holding && pointer.draftEnd > pointer.headTime ? pointer.draftEnd : NaN
    }
    Item {
        id: endGuide
        visible: Number.isFinite(root.draftSecond)
        readonly property real lineY: visible ? root.yAt(root.draftSecond) : 0
        anchors.fill: parent
        z: 3
        Rectangle {
            visible: endGuide.lineY >= root.header && endGuide.lineY < root.height
            x: root.gutter
            y: Math.round(endGuide.lineY)
            width: root.width - x
            height: 1
            color: "#9971e1cf"
        }
        Rectangle {
            objectName: "visualDraftStamp"
            x: 2
            y: Math.max(root.header + 1, Math.min(root.height - height - 1, endGuide.lineY - height / 2))
            width: root.gutter - 4
            height: 20
            radius: 4
            color: "#133638"
            border.color: "#71e1cf"
            Text {
                anchors.fill: parent
                anchors.margins: 2
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                text: endGuide.visible ? root.timeStamp(root.draftSecond) : ""
                font.family: root.fontFamily
                font.pixelSize: 11
                font.bold: true
                fontSizeMode: Text.HorizontalFit
                minimumPixelSize: 8
                color: "#defff9"
            }
        }
    }
    MouseArea {
        id: pointer
        hoverEnabled: true
        cursorShape: mouseY < root.header || root.controller?.playbackReadOnly ? Qt.ArrowCursor
            : root.blockedTarget || root.invalidHeadDrop || root.pasteBlocked ? Qt.ForbiddenCursor
            : root.pastePending || root.boxTool || boxing || root.pendingHold || root.controller?.timelineSlidePending ? Qt.CrossCursor
            : root.hoverPick?.resize || stretching ? Qt.SizeVerCursor
            : root.hoverMarker && !root.hoverMarker.note.editable ? Qt.PointingHandCursor
            : root.hoverMarker ? (pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor)
            : root.acceptsLane(root.hoverLane) ? Qt.CrossCursor : Qt.ArrowCursor
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        preventStealing: true
        property bool boxing: false
        property int boxEpoch: -1
        property point boxEnd
        property bool boxMoved: false
        property real boxStartSecond: 0
        property real boxPan: NaN
        readonly property real boxLimit: Math.max(root.controller?.contentEndSecond ?? 0, root.cursor,
            Number.isFinite(boxPan) ? boxPan : 0)
        function secondAt(y) {
            return root.anchor + (root.lockY - Math.max(root.header, Math.min(root.height, y))) / root.pixelsPerSecond
        }
        function panDrag(distance) {
            if (!distance || (!boxing && !stretching)) return
            const next = Math.max(panMin, Math.min(panMax, root.anchor + distance / root.pixelsPerSecond))
            if (boxing) {
                boxMoved = true
                if (root.anchor !== next) root.pannedSecond = next
            } else if (root.heldSecond !== next) {
                root.heldSecond = next
                if (!startingSlide) snapDraft(secondAt(mouseY))
            }
        }
        function cancelBox() {
            if (!boxing) return
            boxing = false
            if (boxEpoch === root.controller?.mapEpoch && !root.controller?.playbackReadOnly)
                root.pannedSecond = boxPan
        }
        readonly property bool stretching: root.holding && pressed && (startingSlide ? dragged
            && root.hoverLane >= 1 && root.hoverLane <= 8 : (drawLength || tailHandle) && Number.isFinite(draftEnd))
        readonly property real initialAnchor: Number.isFinite(root.pannedSecond) ? root.pannedSecond : root.cursor
        readonly property real panMin: stretching ? Math.min(initialAnchor, headTime) : Math.min(0, root.controller?.firstSeconds ?? 0)
        readonly property real panMax: !stretching ? boxLimit : root.transportEnd > 0
            ? Math.max(root.transportEnd, initialAnchor, root.controller?.contentEndSecond ?? 0) : Infinity
        readonly property real edgeSpeed: {
            if ((!root.draggingBox && !stretching) || !pressed || !root.visible || !root.activeFocus
                    || !root.controller?.mapReady || root.controller.playbackReadOnly
                    || (boxing && boxEpoch !== root.controller.mapEpoch)) return 0
            const margin = Math.max(20, Math.min(42, (height - root.header) * 0.08))
            const y = boxing ? boxEnd.y : mouseY
            const top = (root.header + margin - y) / margin
            const bottom = (y - height + margin) / margin
            if (top > 0 && root.anchor < panMax) return Math.min(1, top)
            if (bottom > 0 && root.anchor > panMin) return -Math.min(1, bottom)
            return 0
        }
        FrameAnimation {
            running: pointer.edgeSpeed !== 0
            property real elapsedAtEdge: 0
            onRunningChanged: elapsedAtEdge = 0
            onTriggered: {
                elapsedAtEdge += frameTime
                // Give a short drag near the boundary time to settle before moving the view.
                if (pointer.stretching && elapsedAtEdge < 0.18) return
                pointer.panDrag(pointer.edgeSpeed * (pointer.height - root.header) * Math.min(frameTime, 0.05))
            }
        }
        function pressExisting(hit) {
            const note = hit.note
            root.controller.pressSlot(hit.row.slotId, note.noteId, note.touchPad ? 9 : note.key)
            if (hit.segment >= 0 && root.controller.selectedNote === note.noteId)
                root.controller.selectSegment(hit.segment)
        }
        function finishBox(p) {
            boxing = false
            if (boxEpoch !== root.controller.mapEpoch || root.controller.playbackReadOnly) return
            if (!boxMoved && Math.hypot(down.x - p.x, down.y - p.y) <= root.dragThreshold) {
                const hit = root.pickAt(p.x, p.y)?.marker
                if (hit) {
                    if (hit.members) root.showTouches(hit, p.y, true)
                    else {
                        pressExisting(hit)
                        root.controller.release(0)
                    }
                    return
                }
                const target = root.placementAt(p.y)
                if (target) root.controller.seekGrid(target.second)
                return
            }
            root.controller.selectBox(boxEpoch, root.notesInBox(p))
        }
        property int downId: -1
        property point down
        property bool startingSlide: false
        property var secondPoint: null
        property int endLane: 0
        property int endpointEpoch: -1
        property bool dragged: false
        property bool tailHandle: false
        property bool sharedHead: false
        property bool drawLength: false
        property bool slideTail: false
        property bool ringHold: false
        property bool draftEach: false
        property real headTime: 0
        property real draftX: 0
        property real draftEnd: NaN
        property real pasteY: NaN
        property bool pasteClick: false
        function updateDraft(y) {
            if (!(tailHandle || drawLength) || Math.abs(y - down.y) <= root.dragThreshold && !Number.isFinite(draftEnd)) return
            snapDraft(secondAt(y))
        }
        function snapDraft(second) {
            const target = root.controller.guideAt(second, root.subdivision)
            if (target.second !== undefined) draftEnd = Math.max(headTime, target.second)
        }
        property real wheelRemainder: 0
        property bool zoomWheel: false
        onWheel: event => {
            // Scrolling over a popup must never seek or zoom the chart.
            const popup = root.touchGroup ? touchMenu : root.expandedGroup ? groupList : null
            if (popup?.visible && popup.contains(popup.mapFromItem(pointer, event.x, event.y))) {
                event.accepted = true
                return
            }
            if (pressed && !boxing && !stretching) {
                wheelRemainder = 0
                event.accepted = true
                return
            }
            if (root.pastePending) {
                pasteY = event.y
                root.updatePasteAt(pasteY)
            }
            const zoom = (event.modifiers & Qt.ControlModifier) !== 0
            if (boxing || stretching || (!zoom && (event.modifiers & Qt.ShiftModifier))) {
                wheelRemainder = 0
                // Shift-wheel can arrive on the horizontal axis. Trackpads supply pixels directly.
                const pixels = event.pixelDelta.y || event.pixelDelta.x
                const angle = event.angleDelta.y || event.angleDelta.x
                const distance = pixels || angle / 120 * (root.height - root.header) / 4
                if (boxing || stretching) panDrag(distance)
                else if (!pressed && distance) root.panTo(root.anchor + distance / root.pixelsPerSecond)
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
            wheelRemainder = 0
            // A second button cancels the active stroke. It must not retarget and delete the note underneath it.
            if ((mouse.buttons & Qt.LeftButton) && (mouse.buttons & Qt.RightButton)) {
                cancelPointer()
                root.controller.cancelPlacement()
                return
            }
            downId = -1
            startingSlide = false
            secondPoint = null
            dragged = false
            draftEnd = NaN
            tailHandle = false
            sharedHead = false
            drawLength = false
            ringHold = false
            slideTail = false
            draftEach = false
            down = Qt.point(mouse.x, mouse.y)
            pasteClick = false
            if (root.pastePending) {
                if (mouse.button === Qt.RightButton) root.controller.cancelPlacement()
                else if (mouse.button === Qt.LeftButton) {
                    pasteY = mouse.y
                    pasteClick = root.updatePasteAt(pasteY)
                }
                return
            }
            if (mouse.button === Qt.RightButton && root.controller.placementStartKey > 0) {
                root.controller.cancelPlacement()
                return
            }
            if (mouse.y < root.header) return
            if (root.controller.playbackReadOnly) {
                if (mouse.button === Qt.LeftButton && !root.laneAt(mouse.x)) {
                    const target = root.placementAt(mouse.y)
                    if (target) root.controller.seekGrid(target.second)
                }
                return
            }
            if (mouse.button === Qt.LeftButton && (root.boxTool || (mouse.modifiers & Qt.ShiftModifier))) {
                boxEpoch = root.controller.mapEpoch
                boxStartSecond = secondAt(down.y)
                boxPan = root.pannedSecond
                boxMoved = false
                boxEnd = down
                boxing = true
                root.closeTouches()
                return
            }
            const lane = root.laneAt(mouse.x)
            if ((root.pendingHold || root.controller.timelineSlidePending) && mouse.button === Qt.LeftButton && lane >= 1 && lane <= 8) {
                endpointEpoch = root.controller.mapEpoch
                endLane = lane
                secondPoint = root.placementAt(mouse.y)
                return
            }
            const pick = root.pickAt(mouse.x, mouse.y)
            const hit = pick?.marker
            if (hit?.members && !(pick.resize && mouse.button === Qt.LeftButton)) {
                root.showTouches(hit, mouse.y, true)
                return
            }
            root.closeTouches()
            tailHandle = !!pick?.resize && mouse.button === Qt.LeftButton
            sharedHead = tailHandle && pick.sharedHead
            if (!hit) {
                if (mouse.button === Qt.RightButton) { root.controller.cancelPlacement(); return }
                const key = lane
                const target = root.placementAt(mouse.y)
                if (!target) return
                if (root.controller.tool === "slide" && key >= 1 && key <= 8) {
                    root.controller.beginTimelineSlide(target, key)
                    startingSlide = root.controller.timelineSlidePending
                    if (startingSlide) {
                        headTime = target.second
                        root.heldSecond = root.anchor
                        root.holding = true
                    }
                    return
                }
                if (!key || root.controller.tool === "slide" || (key === 9 && root.controller.tool.startsWith("touch")))
                    root.controller.seekGrid(target.second)
                else if (root.acceptsLane(key)) {
                    ringHold = key < 9 && root.controller.tool === "hold"
                    draftEach = root.eachAt(target.second)
                    headTime = target.second
                    draftX = root.laneX(key)
                    drawLength = ringHold
                    root.heldSecond = root.anchor
                    root.holding = true
                    if (target.slotId !== undefined) root.controller.pressSlot(target.slotId, -1, key)
                    else root.controller.pressGuide(target, key)
                }
                return
            }
            if (tailHandle) root.resizingMarker = hit
            slideTail = hit.slide && tailHandle
            ringHold = hit.note.kind === "hold"
            headTime = hit.slide ? hit.note.traceSecond : hit.note.second
            draftX = hit.x
            downId = hit.note.noteId
            root.heldSecond = root.anchor
            root.holding = true
            pressExisting(hit)
        }
        onPositionChanged: mouse => {
            if (root.pastePending) {
                pasteY = mouse.y
                root.updatePasteAt(pasteY)
                return
            }
            if (boxing) {
                boxEnd = Qt.point(mouse.x, mouse.y)
                if (Math.hypot(mouse.x - down.x, mouse.y - down.y) > root.dragThreshold) boxMoved = true
                return
            }
            if (startingSlide) {
                dragged = dragged || Math.hypot(mouse.x - down.x, mouse.y - down.y) > root.dragThreshold
                return
            }
            if (!pressedButtons && !root.holding && !root.boxTool && !(mouse.modifiers & Qt.ShiftModifier) && !root.controller.playbackReadOnly) {
                const group = root.hoverMarker
                if (group?.members && !root.hoverPick.resize) root.showTouches(group, mouse.y, false)
                else if (root.touchGroup && !root.touchPinned) closeTouchMenu.restart()
            }
            if (!root.holding) return
            if (pressedButtons & Qt.RightButton) {
                dragged = dragged || Math.hypot(mouse.x - down.x, mouse.y - down.y) >= Qt.styleHints.startDragDistance
                return
            }
            if (!(pressedButtons & Qt.LeftButton)) return
            if (!dragged && Math.hypot(mouse.x - down.x, mouse.y - down.y) <= root.dragThreshold) return
            dragged = true
            if (sharedHead && Math.abs(mouse.x - down.x) > root.dragThreshold
                    && Math.abs(mouse.x - down.x) > Math.abs(mouse.y - down.y) && !Number.isFinite(draftEnd))
                tailHandle = false
            if (tailHandle || drawLength) updateDraft(mouse.y)
            else if (downId >= 0)
                root.controller.move(root.laneAt(mouse.x))
        }
        onReleased: mouse => {
            if (boxing) {
                if (mouse.button === Qt.LeftButton) finishBox(Qt.point(mouse.x, mouse.y))
                else cancelBox()
                return
            }
            const distance = Math.hypot(mouse.x - down.x, mouse.y - down.y)
            if (pasteClick) {
                pasteClick = false
                if (mouse.button === Qt.LeftButton && distance <= root.dragThreshold && root.updatePasteAt(mouse.y))
                    root.commitPaste()
                return
            }
            if (startingSlide) {
                if (root.controller.timelineSlidePending && (dragged || distance > root.dragThreshold)) {
                    const target = root.placementAt(mouse.y)
                    const key = root.laneAt(mouse.x)
                    if (target && key >= 1 && key <= 8) root.controller.finishTimelineSlide(target, key)
                    else root.controller.cancelPlacement()
                }
                startingSlide = false
                root.holding = false
                return
            }
            if (secondPoint) {
                if (endpointEpoch === root.controller.mapEpoch && mouse.button === Qt.LeftButton && distance <= root.dragThreshold) {
                    if (root.controller.timelineSlidePending) root.controller.finishTimelineSlide(secondPoint, endLane)
                    else if (root.pendingHold) root.controller.finishHoldPlacement(secondPoint)
                }
                secondPoint = null
                return
            }
            if (!root.holding) return
            if (mouse.button === Qt.RightButton) {
                if (!dragged && distance < Qt.styleHints.startDragDistance)
                    root.controller.releaseDelete()
                else root.controller.cancelGesture()
            } else {
                dragged = dragged || Math.hypot(mouse.x - down.x, mouse.y - down.y) > root.dragThreshold
                updateDraft(mouse.y)
                if (Number.isFinite(draftEnd)) root.controller.releaseTail(draftEnd)
                else if (drawLength) {
                    if (!dragged) root.controller.parkHoldStart()
                    else if (root.laneAt(mouse.x) >= 1 && root.laneAt(mouse.x) <= 8) root.controller.releaseTail(headTime)
                    else root.controller.cancelGesture()
                }
                else root.controller.release(tailHandle || (downId >= 0 && !dragged) ? 0 : root.laneAt(mouse.x))
            }
            root.holding = false
        }
        onExited: if (root.touchGroup && !root.touchPinned) closeTouchMenu.restart()
        onCanceled: cancelPointer()
        function cancelPointer() {
            pasteClick = false
            if (startingSlide) root.controller?.cancelPlacement()
            startingSlide = false
            secondPoint = null
            cancelBox()
            root.controller?.cancelGesture()
            root.holding = false
        }
    }
    function timeStamp(second) {
        const ms = Math.round(Math.abs(second) * 1000)
        return (second < 0 ? "−" : "") + Math.floor(ms / 60000) + ":"
            + String(Math.floor(ms / 1000) % 60).padStart(2, "0") + "." + String(ms % 1000).padStart(3, "0")
    }

    component TrackPopup: Rectangle {
        id: flyout
        required property string title
        required property int count
        required property color tint
        required property real targetY
        signal dismissed()
        readonly property int rowHeight: 28
        readonly property int headerHeight: 28
        readonly property int capacity: Math.max(4, Math.min(10, Math.floor((root.height * 0.6 - 32) / rowHeight)))
        width: Math.min(180, root.width - root.gutter - 8)
        height: Math.max(0, Math.min(root.height - root.header - 8,
            headerHeight + 5 + rowHeight * Math.min(capacity, count)))
        y: Math.max(root.header + 4, Math.min(root.height - height - 4, targetY - headerHeight - rowHeight / 2))
        radius: 6
        color: Qt.tint(root.panelColor, "#dc1e2933")
        border.color: Qt.alpha(tint, 0.65)
        // Do not let a click on the header or in the padding reach the chart.
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton
        }
        Text {
            x: 9
            height: flyout.headerHeight
            text: flyout.title + "  ×" + flyout.count
            font.family: root.fontFamily || "sans-serif"
            font.weight: Font.DemiBold
            font.pixelSize: 12
            color: flyout.tint
            verticalAlignment: Text.AlignVCenter
        }
        Controls.AbstractButton {
            id: closeButton
            objectName: "visualCloseGroup_" + flyout.title
            anchors.right: parent.right
            anchors.rightMargin: 2
            y: 2
            width: 24
            height: 24
            hoverEnabled: true
            focusPolicy: Qt.NoFocus
            Accessible.name: qsTrId("action.close")
            onClicked: flyout.dismissed()
            contentItem: Item {
                ControlsImpl.IconImage {
                    anchors.centerIn: parent
                    width: 14
                    height: width
                    source: Theme.iconUrl("close.svg")
                    sourceSize: Theme.iconSourceSize(14, 14)
                    color: closeButton.hovered ? "#ffffff" : "#b6c6d4"
                }
            }
            background: Rectangle { radius: 4; color: closeButton.hovered ? "#18ffffff" : "transparent" }
        }
        Rectangle {
            x: 6
            y: flyout.headerHeight - 1
            width: flyout.width - 12
            height: 1
            color: "#24ffffff"
        }
    }
    component TrackList: ListView {
        id: entries
        required property TrackPopup popup
        anchors.fill: parent
        anchors.margins: 4
        anchors.topMargin: popup.headerHeight
        anchors.bottomMargin: 5
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        readonly property bool overflows: contentHeight > height + 0.5
        readonly property real entryWidth: width - (overflows ? 9 : 0)
        Controls.ScrollBar.vertical: Controls.ScrollBar {
            objectName: "visualGroupScroll_" + entries.popup.title
            id: scrollRail
            width: 8
            padding: 2
            policy: entries.overflows ? Controls.ScrollBar.AlwaysOn : Controls.ScrollBar.AlwaysOff
            contentItem: Rectangle {
                implicitWidth: 4
                radius: 2
                color: scrollRail.pressed ? entries.popup.tint : scrollRail.hovered ? "#c6d6e4" : "#7b909f"
            }
        }
    }
    readonly property var tempoPoints: controller?.tempos ?? []
    readonly property var tempoGroups: {
        const groups = []
        if (!visible || !controller?.mapReady) return groups
        let lo = 0, hi = tempoPoints.length
        while (lo < hi) {
            const mid = Math.floor((lo + hi) / 2)
            if (tempoPoints[mid].second < startSecond) lo = mid + 1
            else hi = mid
        }
        for (let i = lo; i < tempoPoints.length; ++i) {
            const point = tempoPoints[i]
            if (point.second > endSecond) break
            const y = Math.max(header + 10, Math.min(height - 10, yAt(point.second)))
            const last = groups[groups.length - 1]
            if (last && last.centerY - y < 22) last.members.push(point)
            else groups.push(Object.assign({centerY: y, members: [point]}, point))
        }
        return groups
    }
    property var expandedGroup: null
    onTempoGroupsChanged: expandedGroup = null
    Timer {
        id: closeGroup
        interval: 220
        onTriggered: if (!groupHover.hovered) root.expandedGroup = null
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
        if (apply && !controller.playbackReadOnly && bpmInput.validValue)
            controller.setBadgeBpm(point.index, point.epoch, value)
    }
    Connections {
        target: root.controller
        function onPlacementBlocked() { pointer.cancelPointer() }
        function onPlaybackReadOnlyChanged() {
            if (root.controller.playbackReadOnly) {
                root.closeTouches()
                root.expandedGroup = null
                singleClick.stop()
                root.holding = false
                pointer.cancelBox()
                if (railPointer.pressedButtons & Qt.RightButton) railPointer.pressEpoch = -1
                root.finishTempo(false)
            }
        }
        function onMapChanged() {
            pointer.cancelBox()
            root.closeTouches()
            root.holding = false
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
            MarkerLayer {
                id: tempoBadges
                batch: root.tempoGroups
                delegate: Rectangle {
                    id: tempoBadge
                    required property int markerIndex
                    property var modelData: tempoBadges.entries[markerIndex]
                    objectName: "visualTempoBadge_" + modelData.index
                    visible: modelData.second >= root.startSecond && modelData.second <= root.endSecond
                    width: root.gutter - root.measureWidth - 3
                    height: 19
                    x: root.measureWidth
                    y: Math.max(0, Math.min(parent.height - height, root.yAt(modelData.second) - root.header - height / 2))
                    readonly property bool hovered: railPointer.containsMouse
                        && contains(mapFromItem(railPointer, railPointer.mouseX, railPointer.mouseY))
                    readonly property color tint: modelData.initial ? "#83deeb" : "#d1afff"
                    radius: 4
                    color: Qt.tint("#18202a", Qt.alpha(tint, hovered ? 0.26 : 0.11))
                    border.color: Qt.alpha(tint, hovered ? 1 : 0.40)
                    Accessible.name: modelData.bpm + " BPM"
                    Text {
                        anchors.fill: parent
                        anchors.margins: 2
                        text: String(tempoBadge.modelData.bpm) + (tempoBadge.modelData.members.length > 1
                            ? " +" + (tempoBadge.modelData.members.length - 1) : "")
                        font.pixelSize: 11
                        minimumPixelSize: 8
                        fontSizeMode: Text.Fit
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: tempoBadge.tint
                    }
                }
            }
        }
        MouseArea {
            id: railPointer
            enabled: !root.pastePending
            anchors.fill: parent
            hoverEnabled: true
            preventStealing: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            cursorShape: pressed && draggingView ? Qt.ClosedHandCursor
                : badges.childAt(mouseX, mouseY) ? Qt.PointingHandCursor : Qt.OpenHandCursor
            property real pressY: 0
            property real pressAnchor: 0
            property int pressEpoch: -1
            property var point: null
            property bool draggingView: false
            property bool cancelledPlacement: false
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
                cancelledPlacement = mouse.button === Qt.RightButton && root.controller.placementStartKey > 0
                if (cancelledPlacement) { root.controller.cancelPlacement(); return }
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
            onPositionChanged: mouse => {
                if (pressedButtons & Qt.LeftButton) {
                    root.expandedGroup = null
                    panDrag(mouse.y)
                } else {
                    const group = badges.childAt(mouse.x, mouse.y)?.modelData
                    if (group && group.members.length > 1) {
                        closeGroup.stop()
                        root.expandedGroup = group
                    } else closeGroup.restart()
                }
            }
            onExited: closeGroup.restart()
            onReleased: mouse => { if (mouse.button === Qt.LeftButton) panDrag(mouse.y) }
            onClicked: event => {
                if (cancelledPlacement || draggingView || pressEpoch !== root.controller.mapEpoch) return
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
            height: 23
            x: root.gutter - width - 2
            y: Math.max(0, Math.min(parent.height - height,
                root.yAt(root.editingTempo?.second ?? 0) - root.header - height / 2))
            radius: 4
            color: Qt.tint(root.panelColor, "#df233344")
            border.color: !bpmInput.validValue ? "#ff8b99" : root.editingTempo?.initial ? "#83deeb" : "#d1afff"
            TextInput {
                id: bpmInput
                objectName: "visualInlineBpm"
                readonly property bool validValue: acceptableInput && Number.isFinite(Number(text)) && Number(text) > 0
                anchors.fill: parent
                anchors.leftMargin: 4
                anchors.rightMargin: 4
                horizontalAlignment: TextInput.AlignHCenter
                verticalAlignment: TextInput.AlignVCenter
                color: "white"
                font.pixelSize: 12
                selectByMouse: true
                clip: true
                validator: DoubleValidator { bottom: 0; locale: "C"; notation: DoubleValidator.StandardNotation }
                selectionColor: "#436485"
                selectedTextColor: "#ffffff"
                Accessible.name: "BPM"
                Keys.onEscapePressed: event => {
                    root.finishTempo(false)
                    root.forceActiveFocus()
                    event.accepted = true
                }
                onAccepted: {
                    if (!validValue) { selectAll(); return }
                    root.finishTempo(true)
                    root.forceActiveFocus()
                }
                onActiveFocusChanged: if (!activeFocus && root.editingTempo) root.finishTempo(true)
            }
        }
    }
    TrackPopup {
        id: groupList
        visible: !!root.expandedGroup
        title: "BPM"
        tint: "#d1afff"
        count: root.expandedGroup?.members.length ?? 0
        targetY: root.expandedGroup?.centerY ?? 0
        x: root.gutter - 3
        onDismissed: root.expandedGroup = null
        HoverHandler {
            id: groupHover
            onHoveredChanged: if (hovered) closeGroup.stop(); else closeGroup.restart()
        }
        TrackList {
            id: tempi
            popup: groupList
            objectName: "visualTempoGroupList"
            model: root.expandedGroup?.members ?? []
            delegate: Rectangle {
                id: entry
                required property var modelData
                width: tempi.entryWidth
                height: groupList.rowHeight
                radius: 4
                color: Qt.alpha(groupList.tint, menuAction.pressed ? 0.25 : menuAction.containsMouse ? 0.16 : 0)
                Rectangle {
                    x: 6
                    anchors.verticalCenter: parent.verticalCenter
                    width: 3
                    height: 13
                    radius: 1
                    color: entry.modelData.initial ? "#83deeb" : groupList.tint
                }
                Text {
                    x: 15
                    anchors.verticalCenter: parent.verticalCenter
                    width: tempoTime.x - x - 4
                    text: String(entry.modelData.bpm)
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                    fontSizeMode: Text.HorizontalFit
                    minimumPixelSize: 10
                    color: "#f2f7fc"
                    elide: Text.ElideRight
                }
                Text {
                    id: tempoTime
                    objectName: "visualTempoTime_" + entry.modelData.index
                    anchors.right: parent.right
                    anchors.rightMargin: 7
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.timeStamp(entry.modelData.second)
                    font.family: Theme.codeFont.family
                    font.pixelSize: 11
                    color: "#bfccda"
                }
                MouseArea {
                    id: menuAction
                    objectName: "visualTempoMember_" + entry.modelData.index
                    cursorShape: Qt.PointingHandCursor
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: mouse => {
                        const point = entry.modelData
                        if (mouse.button === Qt.RightButton) {
                            if (root.controller.placementStartKey > 0 || root.pastePending) root.controller.cancelPlacement()
                            else if (!point.initial) root.controller.activateTempo(point.index, point.epoch, true)
                        } else {
                            singleClick.point = point
                            singleClick.restart()
                        }
                    }
                    onDoubleClicked: mouse => {
                        if (mouse.button === Qt.LeftButton) {
                            root.editTempo(entry.modelData)
                            root.expandedGroup = null
                        }
                    }
                }
            }
        }
    }
    property var touchGroup: null
    property bool touchPinned: false
    property int touchEpoch: -1
    property real touchMenuY: 0
    function showTouches(marker, y, pin) {
        if (controller.placementStartKey > 0 || pastePending) return
        closeTouchMenu.stop()
        if (touchGroup?.row.slotId !== marker.row.slotId || pin) {
            touchGroup = marker
            touchEpoch = controller.mapEpoch
            touchMenuY = y
            touchPinned = pin
        }
    }
    function closeTouches() {
        touchGroup = null
        touchPinned = false
    }
    function chooseTouch(note, remove) {
        if (!touchGroup || touchEpoch !== controller.mapEpoch || controller.playbackReadOnly) return
        forceActiveFocus()
        controller.pressSlot(touchGroup.row.slotId, note.noteId, 9)
        if (remove) controller.releaseDelete()
        else controller.release(0)
        closeTouches()
    }
    Timer {
        id: closeTouchMenu
        interval: 250
        onTriggered: if (!touchMenuHover.hovered && !root.touchPinned && !root.holding) root.closeTouches()
    }
    TrackPopup {
        id: touchMenu
        visible: !!root.touchGroup
        title: "Touch"
        count: root.touchGroup?.members.length ?? 0
        targetY: root.touchMenuY
        tint: "#83e5d5"
        x: Math.max(0, root.touchLeft - width + 1)
        onDismissed: root.closeTouches()
        HoverHandler {
            id: touchMenuHover
            onHoveredChanged: if (hovered) closeTouchMenu.stop(); else if (!root.touchPinned) closeTouchMenu.restart()
        }
        TrackList {
            id: touchEntries
            objectName: "visualTouchGroupList"
            popup: touchMenu
            model: root.touchGroup?.members ?? []
            delegate: Rectangle {
                id: member
                required property var modelData
                readonly property var note: modelData
                width: touchEntries.entryWidth
                height: touchMenu.rowHeight
                radius: 4
                color: Qt.alpha(touchMenu.tint, root.controller?.selectedNote === note.noteId ? 0.22
                    : rowAction.containsMouse || lengthGrip.containsMouse || removeAction.containsMouse ? 0.11 : 0)
                Image {
                    x: 3
                    anchors.verticalCenter: parent.verticalCenter
                    width: 19
                    height: width
                    source: root.sprite(member.note.icon)
                    fillMode: Image.PreserveAspectFit
                    mipmap: true
                }
                Text {
                    x: 29
                    anchors.verticalCenter: parent.verticalCenter
                    text: member.note.sensorId
                    color: "#f2f7fc"
                    font.bold: true
                    font.pixelSize: 12
                }
                MouseArea {
                    id: rowAction
                    cursorShape: Qt.PointingHandCursor
                    objectName: "visualTouchMember_" + member.note.noteId
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: mouse => root.chooseTouch(member.note, mouse.button === Qt.RightButton)
                }
                MouseArea {
                    id: lengthGrip
                    objectName: "visualTouchResize_" + member.note.noteId
                    visible: member.note.kind === "touch_hold"
                    enabled: member.note.editable
                    anchors.right: removeAction.left
                    width: Math.min(76, parent.width - 83)
                    hoverEnabled: true
                    height: parent.height
                    cursorShape: Qt.SizeVerCursor
                    preventStealing: true
                    property real pressY
                    property real tailTime
                    function previewLength(y) {
                        if (Math.abs(y - pressY) > root.dragThreshold || Number.isFinite(pointer.draftEnd))
                            pointer.snapDraft(tailTime - (y - pressY) / root.pixelsPerSecond)
                    }
                    onPressed: mouse => {
                        root.forceActiveFocus()
                        pressY = mapToItem(root, mouse.x, mouse.y).y
                        tailTime = member.note.endSecond
                        root.heldSecond = root.anchor
                        root.holding = true
                        root.touchPinned = true
                        pointer.ringHold = false
                        pointer.downId = member.note.noteId
                        pointer.draftEnd = NaN
                        pointer.headTime = member.note.second
                        pointer.draftX = root.laneX(9)
                        root.controller.pressSlot(root.touchGroup.row.slotId, member.note.noteId, 9)
                    }
                    onPositionChanged: mouse => {
                        if (pressed && root.holding) previewLength(mapToItem(root, mouse.x, mouse.y).y)
                    }
                    onReleased: mouse => {
                        if (!root.holding) return
                        previewLength(mapToItem(root, mouse.x, mouse.y).y)
                        if (Number.isFinite(pointer.draftEnd)) root.controller.releaseTail(pointer.draftEnd)
                        else root.controller.release(0)
                        root.holding = false
                    }
                    onCanceled: { root.controller.cancelGesture(); root.holding = false }
                    Text {
                        anchors.centerIn: parent
                        width: parent.width - 4
                        horizontalAlignment: Text.AlignHCenter
                        text: "↕ " + member.note.durationLabel
                        color: lengthGrip.containsMouse ? "#ffffff" : touchMenu.tint
                        font.pixelSize: 11
                        minimumPixelSize: 9
                        fontSizeMode: Text.HorizontalFit
                        elide: Text.ElideRight
                    }
                    Tooltip {
                        visible: lengthGrip.containsMouse && !lengthGrip.pressed
                        text: qsTrId("visual.drag_duration")
                    }
                }
                MouseArea {
                    id: removeAction
                    objectName: "visualTouchRemove_" + member.note.noteId
                    anchors.right: parent.right
                    width: 26
                    height: parent.height
                    visible: member.note.editable
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.chooseTouch(member.note, true)
                    Accessible.name: qsTrId("visual.delete") + " " + member.note.sensorId
                    Rectangle {
                        anchors.centerIn: parent
                        width: 23
                        height: 23
                        radius: 4
                        color: removeAction.containsMouse ? "#55df4553" : "transparent"
                        ControlsImpl.IconImage {
                            anchors.centerIn: parent
                            width: 14
                            height: width
                            source: Theme.iconUrl("trash.svg")
                            sourceSize: Theme.iconSourceSize(14, 14)
                            color: removeAction.containsMouse ? "#ffbac3" : "#b4c0ce"
                        }
                    }
                    Tooltip { visible: removeAction.containsMouse; text: removeAction.Accessible.name }
                }
            }
        }
    }
    readonly property bool pannedOffscreen: Number.isFinite(root.pannedSecond)
        && (root.yAt(root.cursor) < root.header + 4 || root.yAt(root.cursor) > root.height - 4)
    readonly property bool playheadBelow: root.cursor < root.anchor
    Rectangle {
        id: returnPill
        objectName: "visualReturnToPlayhead"
        visible: root.pannedOffscreen && !root.pastePending && !pointer.boxing && !root.touchGroup
            && !root.expandedGroup && root.height > root.header + 64
        z: 8
        width: returnText.implicitWidth + 20
        height: 24
        radius: height / 2
        x: Math.round(root.gutter + Math.max(4, (root.touchLeft - root.gutter - width) / 2))
        y: root.playheadBelow ? root.height - height - 10 : root.header + 8
        color: returnArea.containsMouse ? "#f228313e" : "#e61b222c"
        border.width: 1.5
        border.color: "#ef5364"
        Text {
            id: returnText
            anchors.centerIn: parent
            text: (root.playheadBelow ? "↓ " : "↑ ") + qsTrId("visual.return_playhead")
            color: "#ffffff"
            font.family: root.fontFamily || "sans-serif"
            font.pixelSize: 11
            font.weight: Font.DemiBold
        }
        MouseArea {
            id: returnArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                root.pannedSecond = NaN
                root.forceActiveFocus()
            }
        }
    }
    Keys.onEscapePressed: event => {
        event.accepted = pointer.pressed || holding || !!touchGroup || !!expandedGroup
            || !!controller?.placementStartKey || pastePending
        if (pointer.pressed || holding) pointer.cancelPointer()
        expandedGroup = null
        singleClick.stop()
        controller?.cancelPlacement()
        closeTouches()
    }
    onActiveFocusChanged: if (!activeFocus) pointer?.cancelPointer()
}
