pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

Item {
    id: root
    objectName: "visualChartOverlay"
    readonly property bool visualChartCanvas: true
    readonly property bool pointerEditing: pointer.pressed
    required property var controller
    required property real layoutScale
    property real renderScale: 1
    // The standalone overlay also runs without the application's skin provider.
    property var iconSkinRevision: null
    visible: !controller?.playbackReadOnly
    property bool outlineHasSensorLabels: false
    property url labelMaskSource: ""
    property string slideShapePreview: ""
    property var endpointPreview: null
    property int branchPreviewId: -1
    readonly property int previewEndKey: branchPreviewId < 0 ? 0
        : slotNotes.find(n => n.noteId === branchPreviewId)?.endKey ?? 0
    readonly property rect field: controller?.playfield(Qt.size(width, height), layoutScale) ?? Qt.rect(0, 0, 0, 0)
    readonly property var slotNotes: visible ? controller?.notes ?? [] : []
    readonly property real badgeSize: Math.max(14, Math.min(34, field.width * 0.066))
    readonly property color ink: "#f5fbff"
    readonly property color accent: "#71e1cf"
    readonly property color muted: "#b6bdc6"
    readonly property color endpointColor: "#ffdc87"
    readonly property bool boxTool: controller?.boxSelectionMode ?? false
    readonly property bool pasting: controller?.pastePending ?? false
    readonly property bool pointing: visible && pointer.enabled && pointer.containsMouse && !pasting && !pointer.boxing
    readonly property bool lockedPlacement: pointing && !boxTool && !controller?.placementStartKey
        && !!controller?.playheadBlocked
    readonly property int hoverKey: !touchTool && pointing
        ? controller.ringKey(field, Qt.point(pointer.mouseX, pointer.mouseY)) : 0

    // Match the click priority: a handle or a note owns the point before
    // a slide path, and only unclaimed space can promise a new placement.
    readonly property bool inspecting: pointing && !boxTool && !pointer.pressed
        && !controller?.placementStartKey && !slidePreview.drawing
    readonly property bool overHandle: inspecting && ((headAnchor.visible && headAnchor.draggable && headAnchor.hovered)
        || (tailAnchor.visible && tailAnchor.draggable && tailAnchor.hovered))
    readonly property var pointedMarker: inspecting && !overHandle && markers.count
        ? pointer.markerAt(Qt.point(pointer.mouseX, pointer.mouseY)) : null
    readonly property var pointedLeg: inspecting && !overHandle && !pointedMarker && selectedSlide?.editable
        ? slidePreview.hitSegment(Qt.point(pointer.mouseX, pointer.mouseY)) : null
    readonly property int pointedNoteId: overHandle ? selectedSlide?.noteId ?? -1
        : pointedMarker?.noteId ?? pointedLeg?.id ?? -1

    function center(key, pad) {
        return controller?.targetCenter(field, key, pad) ?? Qt.point(0, 0)
    }

    // Crisp vector 5-pointed star icon (zero font glyph dependency)
    component StarIcon: VisualChartCanvas {
        id: starCanvas
        renderScale: root.renderScale
        property color fillColor: root.accent
        property color strokeColor: "#142a30"
        property real strokeWidth: 1.5
        onFillColorChanged: requestPaint()
        onStrokeColorChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onPaint: {
            const ctx = beginFrame()
            const cx = width / 2, cy = height / 2
            const outerR = Math.min(width, height) * 0.44
            const innerR = outerR * 0.42
            if (outerR <= 1) return
            ctx.beginPath()
            for (let i = 0; i < 10; ++i) {
                const angle = -Math.PI / 2 + i * Math.PI / 5
                const r = (i % 2 === 0) ? outerR : innerR
                const px = cx + r * Math.cos(angle)
                const py = cy + r * Math.sin(angle)
                if (i === 0) ctx.moveTo(px, py)
                else ctx.lineTo(px, py)
            }
            ctx.closePath()
            ctx.fillStyle = starCanvas.fillColor
            ctx.fill()
            if (starCanvas.strokeWidth > 0) {
                ctx.lineJoin = "round"
                ctx.lineWidth = starCanvas.strokeWidth
                ctx.strokeStyle = starCanvas.strokeColor
                ctx.stroke()
            }
        }
    }

    // While dragging, use the grabbed note's domain and artwork. The tool
    // and its placement defaults are for the *next* note only.
    readonly property var movingHead: {
        if (pointer.pressed && pointer.moved && !pointer.cancelled && pointer.sensorGesture
                && (pointer.pressedButtons & Qt.LeftButton) && pointer.downNote >= 0)
            return slotNotes.find(n => n.noteId === pointer.downNote && n.editable && n.touchPad)
        if (controller?.dragKey > 0 && !controller.slideStrokeStart)
            return slotNotes.find(n => n.noteId === controller.selectedNote && !n.slideShape && !n.touchPad)
        return null
    }
    readonly property bool touchTool: movingHead ? !!movingHead.touchPad : (controller?.tool.startsWith("touch") ?? false)
    readonly property string hoverPad: touchTool && pointing && !boxTool && !lockedPlacement
        && (pointedNoteId < 0 || !!pointedMarker?.touchPad)
        && (!pointer.pressed || (pointer.sensorGesture && !pointer.segmentHit && !pointer.slideGesture))
        ? controller.sensorAt(field, Qt.point(pointer.mouseX, pointer.mouseY)) : ""
    readonly property string moveSensor: movingHead?.touchPad && hoverPad !== movingHead.touchPad ? hoverPad : ""
    function occupiedPad(pad) {
        return slotNotes.some(n => {
            const id = n.sensorId || n.touchPad || ""
            return id === pad || (pad === "C" && id.startsWith("C"))
        })
    }
    readonly property var sensors: {
        const pads = ["C"]
        for (const ring of ["A", "B", "D", "E"])
            for (let lane = 1; lane <= 8; ++lane) pads.push(ring + lane)
        return pads
    }

    // Match the exact glyphs and texture rect used by the paused judge area.
    // This lightens the existing labels without drawing a second set of names.
    Image {
        objectName: "visualSensorLabelMask"
        source: root.outlineHasSensorLabels ? root.labelMaskSource : ""
        visible: status === Image.Ready
        x: root.field.x
        y: root.field.y
        width: root.field.width
        height: root.field.height
        smooth: true
        opacity: root.touchTool && !root.boxTool ? 0.55 : 0.18
        Behavior on opacity { NumberAnimation { duration: 100 } }
    }

    // Cache normalized profiles by ring. The eight sensors in a ring use the
    // same native hit region, rotated in 45-degree steps.
    readonly property var contours: ({})
    function sensorContour(pad) {
        if (!pad || !controller) return []
        if (contours[pad]) return contours[pad]
        const reference = pad === "C" ? pad : pad[0] + "1"
        if (reference !== pad) {
            const angle = (Number(pad[1]) - 1) * Math.PI / 4
            const c = Math.cos(angle), s = Math.sin(angle)
            contours[pad] = sensorContour(reference).map(p => Qt.point(c * p.x - s * p.y, s * p.x + c * p.y))
            return contours[pad]
        }
        const unit = Qt.rect(0, 0, 1, 1)
        const origin = controller.targetCenter(unit, 9, pad)
        const radius = controller.sensorRadius(unit, pad)
        const path = []
        for (let i = 0; i < 48; ++i) {
            const angle = i * Math.PI / 24
            const dx = Math.cos(angle), dy = Math.sin(angle)
            let lo = 0, hi = 1
            for (let j = 0; j < 7; ++j) {
                const r = (lo + hi) / 2
                const p = Qt.point(origin.x + r * dx * radius, origin.y + r * dy * radius)
                if (controller.sensorAt(unit, p) === pad) lo = r
                else hi = r
            }
            path.push(Qt.point(lo * dx, lo * dy))
        }
        contours[pad] = path
        return path
    }
    function traceSensor(ctx, pad, x, y, radius) {
        const path = sensorContour(pad)
        ctx.beginPath()
        for (let i = 0; i < path.length; ++i) {
            const p = path[i]
            if (i) ctx.lineTo(x + p.x * radius, y + p.y * radius)
            else ctx.moveTo(x + p.x * radius, y + p.y * radius)
        }
        ctx.closePath()
    }

    // Skins with their own judge-area artwork keep their original outlines.
    VisualChartCanvas {
        id: touchRadarGuides
        objectName: "visualSensorMap"
        renderScale: root.renderScale
        anchors.fill: parent
        visible: root.touchTool && !root.outlineHasSensorLabels && root.field.width > 0
        readonly property rect field: root.field
        onFieldChanged: if (visible) requestPaint()
        onVisibleChanged: if (visible) requestPaint()
        onPaint: {
            if (!visible || !root.controller || field.width <= 0) return
            const ctx = beginFrame()
            ctx.lineWidth = 1
            for (const pad of root.sensors) {
                const at = root.center(9, pad)
                const radius = root.controller.sensorRadius(field, pad)
                const color = pad === "C" ? root.endpointColor : pad[0] === "A" ? "#a1dfff"
                    : pad[0] === "B" ? root.accent : "#a5bbd5"
                root.traceSensor(ctx, pad, at.x, at.y, Math.max(1, radius - 1.5))
                ctx.fillStyle = Qt.alpha(color, pad === "C" ? 0.12 : 0.05)
                ctx.strokeStyle = Qt.alpha(color, pad === "C" ? 0.5 : 0.26)
                ctx.fill()
                ctx.stroke()
            }
        }
    }

    Repeater {
        model: root.touchTool && !root.outlineHasSensorLabels ? root.sensors : []
        delegate: Text {
            required property string modelData
            readonly property point at: root.center(9, modelData)
            objectName: "visualPadLabel_" + modelData
            readonly property bool hovered: root.hoverPad === modelData
            readonly property string zone: modelData[0]
            x: at.x - width / 2
            y: at.y - height / 2
            visible: !hovered && !root.occupiedPad(modelData)
            text: modelData
            color: zone === "C" ? "#ffe49e"
                : zone === "A" ? "#dcf4ff"
                : zone === "B" ? "#a6ece0"
                : "#b4c2cf"
            opacity: 0.82
            font.bold: zone === "C"
            style: Text.Outline
            styleColor: "#16262c"
            font.pixelSize: Math.max(9, root.badgeSize * 0.40)
        }
    }

    VisualChartCanvas {
        id: sensorHighlight
        objectName: "visualSensorHighlight"
        renderScale: root.renderScale
        readonly property string pad: root.hoverPad
        readonly property point at: pad ? root.center(9, pad) : Qt.point(0, 0)
        readonly property real radius: pad && root.controller ? root.controller.sensorRadius(root.field, pad) : 0
        visible: radius > 0
        width: Math.ceil(2 * radius) + 6
        height: width
        x: at.x - width / 2
        y: at.y - height / 2
        onPadChanged: requestPaint()
        onRadiusChanged: requestPaint()
        onPaint: {
            if (!pad || radius <= 0) return
            const ctx = beginFrame()
            root.traceSensor(ctx, pad, width / 2, height / 2, radius)
            ctx.fillStyle = "#4871e1cf"
            ctx.strokeStyle = root.accent
            ctx.lineWidth = 2
            ctx.fill()
            ctx.stroke()
        }
    }

    component FireworkTag: Rectangle {
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.rightMargin: -Math.round(width * 0.4)
        anchors.topMargin: -Math.round(height * 0.8)
        width: Math.max(11, Math.round(root.badgeSize * 0.44))
        height: width
        radius: 3
        color: root.endpointColor
        border.color: "#432c14"
        Text {
            anchors.centerIn: parent
            text: "F"
            color: "#302316"
            font.pixelSize: parent.height - 3
            font.bold: true
        }
    }

    Rectangle {
        id: sensorName
        objectName: "visualHoveredSensor"
        readonly property point at: root.hoverPad ? root.center(9, root.hoverPad) : Qt.point(0, 0)
        readonly property bool withIcon: root.iconSkinRevision !== null && root.badgeSize >= 19
        visible: !!root.hoverPad && !root.occupiedPad(root.hoverPad)
        x: at.x - width / 2
        y: at.y - height / 2
        height: Math.max(16, Math.round(root.badgeSize * 0.88))
        width: Math.max(height, sensorLabel.implicitWidth + 9)
        radius: height * 0.26
        color: "#103435"
        border.color: root.accent
        Row {
            id: sensorLabel
            anchors.centerIn: parent
            spacing: 3
            Image {
                objectName: "visualSensorGhost"
                visible: sensorName.withIcon
                anchors.verticalCenter: parent.verticalCenter
                width: sensorName.height - 6
                height: width
                source: sensorName.visible && visible ? "image://noteicon/"
                    + (root.movingHead?.icon || (root.controller.tool + (root.slotNotes.length ? "_each" : "")))
                    + "?skin=" + root.iconSkinRevision : ""
                fillMode: Image.PreserveAspectFit
                mipmap: true
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                objectName: "visualSensorCode"
                text: root.hoverPad
                color: root.ink
                font.bold: true
                font.pixelSize: Math.max(10, Math.round(root.badgeSize * 0.46))
            }
        }
        FireworkTag {
            objectName: "visualSensorFirework"
            visible: root.movingHead?.firework ?? !!root.controller?.defaultFirework
        }
    }

    readonly property bool pendingSlide: controller?.tool === "slide" && controller.placementStartKey > 0 && !controller.timelineSlidePending
    readonly property var selectedSlide: slotNotes.find(n => n.noteId === controller?.selectedNote && n.slideShape)
    // A hover may change just one foreground leg among many overlapping
    // curves. Keep the other branches intact until their geometry changes.
    Loader {
        id: branchLayer
        anchors.fill: parent
        active: !slidePreview.endpoint && slidePreview.siblings.length > 0
        sourceComponent: VisualChartCanvas {
            objectName: "visualDiscBranchBackdrop"
            renderScale: root.renderScale
            readonly property var routes: slidePreview.siblings
            onRoutesChanged: requestPaint()
            onPaint: {
                const ctx = beginFrame()
                ctx.save()
                ctx.lineJoin = "round"
                ctx.lineCap = "round"
                for (const path of routes)
                    slidePreview.drawPath(ctx, path, "#a2cbe1", slidePreview.strokeWidth * 0.6, 0.55, false)
                ctx.restore()
            }
        }
    }
    VisualChartCanvas {
        id: slidePreview
        readonly property real strokeWidth: Math.max(3, root.badgeSize * 0.15)
        renderScale: root.renderScale
        objectName: "visualSlidePreview"
        anchors.fill: parent
        readonly property bool drawing: root.pendingSlide || ((root.controller?.slideStrokeStart ?? 0) > 0 && pointer.moved)
        readonly property var endpoint: !drawing && root.selectedSlide?.editable
            && root.endpointPreview?.noteId === root.selectedSlide.noteId ? root.endpointPreview : null
        function shownKey(note, node, original) {
            return endpoint?.keys[note.noteId]?.[node] ?? original
        }
        readonly property int start: root.pendingSlide ? root.controller.placementStartKey
            : drawing ? root.controller.slideStrokeStart
            : root.selectedSlide ? shownKey(root.selectedSlide, 0, root.selectedSlide.key) : 0
        readonly property int end: root.pendingSlide ? (pointer.containsMouse
            ? root.controller.ringKey(root.field, Qt.point(pointer.mouseX, pointer.mouseY)) : 0)
            : drawing ? root.controller.dragKey
            : root.selectedSlide ? shownKey(root.selectedSlide, root.selectedSlide.segments.length, root.selectedSlide.endKey) : 0
        readonly property string shape: drawing ? root.controller.inferredSlideShape(start, end)
            : (root.selectedSlide?.slideShape ?? "")
        readonly property var segments: {
            const result = []
            if (root.selectedSlide) {
                for (const note of root.slotNotes) {
                    if (note.groupFirst !== root.selectedSlide.groupFirst) continue
                    note.segments.forEach((s, index) => {
                        const startKey = shownKey(note, index, s.start)
                        const endKey = shownKey(note, index + 1, s.end)
                        result.push({id: note.noteId, index, startKey, endKey,
                            changed: startKey !== s.start || endKey !== s.end,
                            // Read the QVariantList of QPointF values once per geometry
                            // change. Painting and picking share plain numeric points.
                            paths: root.controller.slidePaths(root.field, startKey, s.shape, endKey)
                                .map(line => line.map(p => ({x: p.x, y: p.y})))})
                    })
                }
            }
            return result
        }
        function pathsFor(active) {
            const result = []
            for (const s of segments)
                if ((s.id === root.selectedSlide?.noteId) === active) result.push(...s.paths)
            return result
        }
        readonly property var paths: drawing ? (shape ? root.controller.slidePaths(root.field, start, shape, end) : []) : pathsFor(true)
        readonly property var siblings: drawing ? pathsFor(false).concat(pathsFor(true)) : pathsFor(false)
        readonly property var focusPaths: !drawing && ((root.selectedSlide?.segments.length ?? 0) > 1 || candidate.length)
            ? segments.find(s => s.id === root.selectedSlide.noteId && s.index === root.controller.segmentIndex)?.paths ?? [] : []
        // Preview only the selected leg. Pointer hit testing still uses the chart.
        readonly property var candidate: {
            const shape = root.slideShapePreview
            if (!shape || drawing || endpoint || !root.selectedSlide?.editable) return []
            const leg = root.selectedSlide.segments[root.controller.segmentIndex]
            return leg && shape !== leg.shape && root.controller.slideShapeAllowed(leg.start, shape, leg.end)
                ? root.controller.slidePaths(root.field, leg.start, shape, leg.end) : []
        }
        readonly property var branchPaths: {
            if (drawing || root.branchPreviewId < 0 || root.branchPreviewId === root.selectedSlide?.noteId) return []
            const result = []
            for (const segment of segments)
                if (segment.id === root.branchPreviewId) result.push(...segment.paths)
            return result
        }
        readonly property int pointedId: root.pointedLeg?.id ?? -1
        readonly property int pointedIndex: root.pointedLeg?.index ?? -1
        onPointedIdChanged: requestPaint()
        onPointedIndexChanged: requestPaint()
        onBranchPathsChanged: requestPaint()
        onCandidateChanged: requestPaint()
        function hitSegment(p) {
            if (endpoint) return null
            let hit = null
            const radius = Math.max(7, root.badgeSize * 0.35)
            const x = p.x, y = p.y
            let best = radius * radius
            for (const segment of segments) {
                for (const line of segment.paths) {
                    for (let i = 1; i < line.length; ++i) {
                        const a = line[i - 1], b = line[i]
                        if ((a.x < x - radius && b.x < x - radius) || (a.x > x + radius && b.x > x + radius)
                                || (a.y < y - radius && b.y < y - radius) || (a.y > y + radius && b.y > y + radius)) continue
                        const dx = b.x - a.x, dy = b.y - a.y
                        const u = Math.max(0, Math.min(1, ((x - a.x) * dx + (y - a.y) * dy) / (dx * dx + dy * dy || 1)))
                        const distance = (x - a.x - u * dx) ** 2 + (y - a.y - u * dy) ** 2
                        if (distance < best || (distance === best && segment.id === root.selectedSlide.noteId)) {
                            best = distance
                            hit = segment
                        }
                    }
                }
            }
            return hit
        }
        onFocusPathsChanged: requestPaint()
        onPathsChanged: requestPaint()
        onDrawingChanged: requestPaint()
        // Use the same polylines for painting, direction marks and hit testing.
        function drawPath(ctx, path, stroke, weight, alpha, arrow) {
            if (path.length < 2) return
            let length = 0
            ctx.beginPath()
            ctx.moveTo(path[0].x, path[0].y)
            for (let i = 1; i < path.length; ++i) {
                ctx.lineTo(path[i].x, path[i].y)
                if (arrow) length += Math.hypot(path[i].x - path[i-1].x, path[i].y - path[i-1].y)
            }
            ctx.globalAlpha = alpha
            ctx.lineWidth = weight + 2.5
            ctx.strokeStyle = "#17222e"
            ctx.stroke()
            ctx.lineWidth = weight
            ctx.strokeStyle = stroke
            ctx.stroke()
            if (!arrow || length < 3 * root.badgeSize) return
            let left = length * 0.58
            for (let i = 1; i < path.length; ++i) {
                const a = path[i-1], b = path[i]
                const dx = b.x - a.x, dy = b.y - a.y
                const distance = Math.hypot(dx, dy)
                if (!distance) continue
                if (left > distance) {
                    left -= distance
                    continue
                }
                const size = Math.max(4, weight * 1.45)
                ctx.save()
                ctx.translate(a.x + left * dx / distance, a.y + left * dy / distance)
                ctx.rotate(Math.atan2(dy, dx))
                ctx.beginPath()
                ctx.moveTo(-size * 0.5, -size)
                ctx.lineTo(size * 0.5, 0)
                ctx.lineTo(-size * 0.5, size)
                ctx.lineWidth = weight
                ctx.strokeStyle = "#17222e"
                ctx.stroke()
                ctx.lineWidth = weight * 0.58
                ctx.strokeStyle = stroke
                ctx.stroke()
                ctx.restore()
                break
            }
        }
        onPaint: {
            const ctx = beginFrame()
            ctx.save()
            ctx.lineJoin = "round"
            ctx.lineCap = "round"
            const weight = strokeWidth
            if (endpoint) {
                for (const active of [false, true]) {
                    for (const leg of segments) {
                        if ((leg.id === endpoint.noteId) !== active) continue
                        const stroke = leg.changed ? root.accent : "#8fdcff"
                        for (const path of leg.paths)
                            drawPath(ctx, path, stroke, active ? weight * 1.15 : weight * 0.7,
                                     active ? 1 : 0.65, active && leg.changed)
                    }
                }
                ctx.restore()
                return
            }
            if (branchPaths.length) {
                for (const path of paths) drawPath(ctx, path, "#8fdcff", weight, 0.6, false)
                for (const path of branchPaths) drawPath(ctx, path, root.accent, weight * 1.15, 1, true)
            } else if (!focusPaths.length) {
                for (const path of paths)
                    drawPath(ctx, path, drawing ? root.accent : "#8fdcff", weight, 1, true)
            } else {
                // Identify segments by chart indices. Paths may be rewrapped by QML.
                for (const leg of segments) {
                    if (leg.id !== root.selectedSlide?.noteId || leg.index === root.controller.segmentIndex) continue
                    for (const path of leg.paths) drawPath(ctx, path, "#8fdcff", weight, 0.76, true)
                }
                if (!candidate.length) {
                    for (const path of focusPaths)
                        drawPath(ctx, path, root.endpointColor, weight * 1.15, 1, true)
                }
            }
            for (const path of candidate)
                drawPath(ctx, path, root.accent, weight * 1.15, 1, true)
            if (root.pointedLeg && !candidate.length) {
                for (const path of root.pointedLeg.paths) drawPath(ctx, path, root.accent, weight * 1.15, 1, true)
            }
            ctx.restore()
        }
    }

    // Each musical head gets one target. Unrelated stacked notes keep
    // separate targets, and the branches of one Slide share a position.
    readonly property var heads: slotNotes.filter(n => (n.touchPad || (n.key >= 1 && n.key <= 8))
        && (n.branchCount <= 1 || n.groupFirst === n.noteId))
    function noteCenter(n) {
        if (!n) return Qt.point(0, 0)
        const p = center(n.key, n.touchPad)
        const siblings = heads.filter(s => s.key === n.key && s.touchPad === n.touchPad)
        const id = n.branchCount > 1 ? n.groupFirst : n.noteId
        const offset = (siblings.findIndex(s => s.noteId === id) - (siblings.length - 1) / 2) * badgeSize
        const dx = p.x - field.x - field.width / 2
        const dy = p.y - field.y - field.height / 2
        const radius = Math.hypot(dx, dy)
        return radius > 0 ? Qt.point(p.x - offset * dy / radius, p.y + offset * dx / radius)
                          : Qt.point(p.x + offset, p.y)
    }

    function boxedNotes(from, to) {
        const ids = []
        const left = Math.min(from.x, to.x), right = Math.max(from.x, to.x)
        const top = Math.min(from.y, to.y), bottom = Math.max(from.y, to.y)
        for (let i = 0; i < slotNotes.length; ++i) {
            const note = slotNotes[i]
            if (!note.editable) continue
            const p = selectedSlide && note.groupFirst === selectedSlide.groupFirst
                ? center(note.key, "") : noteCenter(note)
            if (p.x >= left && p.x <= right && p.y >= top && p.y <= bottom)
                ids.push(note.noteId)
        }
        return ids
    }
    readonly property var highlighted: new Set(pointer.boxing && pointer.moved
        ? boxedNotes(pointer.down, pointer.end) : pasting ? [] : (controller?.boxNotes ?? []))
    readonly property int dragSelectionCount: pointer.boxing && pointer.moved ? highlighted.size : -1

    // Match the timeline's ghost to the active skin and default modifiers.
    readonly property string hoverIcon: {
        if (!hoverKey || iconSkinRevision === null || !controller?.mapReady || boxTool || lockedPlacement
                || pointer.pressed || controller.placementStartKey > 0 || controller.dragKey > 0) return ""
        if (slotNotes.some(n => !n.touchPad && n.key === hoverKey)) return ""
        if (pointedNoteId >= 0) return ""
        const flags = (controller.defaultBreak ? "_break" : slotNotes.length ? "_each" : "")
            + (controller.defaultEx ? "_ex" : "")
        const sprite = controller.tool === "slide" ? (flags ? "star" : "slide") : controller.tool
        return "image://noteicon/" + sprite + flags + "?skin=" + iconSkinRevision
    }

    // A dotted guide stops short of the badges and cannot be confused with a slide.
    Item {
        id: moveGuide
        objectName: "visualMoveGuide"
        readonly property point start: root.noteCenter(root.movingHead)
        readonly property point end: !root.movingHead ? start : root.moveSensor
            ? root.center(9, root.moveSensor) : !root.touchTool ? root.center(root.controller.dragKey, "") : start
        readonly property real inset: root.badgeSize * 0.76
        readonly property real span: Math.hypot(end.x - start.x, end.y - start.y) - 2 * inset
        visible: span > 9
        x: start.x
        y: start.y
        transformOrigin: Item.TopLeft
        rotation: Math.atan2(end.y - start.y, end.x - start.x) * 180 / Math.PI
        Repeater {
            id: dashes
            model: moveGuide.visible ? Math.min(44, Math.ceil(moveGuide.span / 10)) : 0
            delegate: Rectangle {
                required property int index
                readonly property real step: moveGuide.span / Math.max(1, dashes.count)
                x: moveGuide.inset + (index + 0.5) * step - width / 2
                y: -height / 2
                width: Math.max(3, 0.55 * step)
                height: 3
                radius: 1.5
                color: root.accent
                opacity: 0.52 + 0.48 * (index + 1) / Math.max(1, dashes.count)
            }
        }
    }

    // Passive 1..8 ring key indicators: hide cleanly when an active slide anchor or note badge sits on that key
    Repeater {
        model: root.controller?.mapReady && !root.touchTool ? 8 : 0
        delegate: Rectangle {
            required property int index
            readonly property int keyNumber: index + 1
            readonly property point at: root.center(keyNumber, "")
            readonly property bool coveredByAnchor: (root.pendingSlide && root.controller?.placementStartKey === keyNumber)
                || (!!root.selectedSlide && !slidePreview.drawing
                    && (slidePreview.start === keyNumber || slidePreview.end === keyNumber))
            readonly property bool coveredByNote: root.slotNotes.some(n => !n.touchPad && n.key === keyNumber
                && !(root.selectedSlide && !slidePreview.drawing && n.groupFirst === root.selectedSlide.groupFirst))
            x: at.x - width / 2
            y: at.y - height / 2
            readonly property bool targeted: (!root.lockedPlacement && root.pointedNoteId < 0 && root.hoverKey === keyNumber)
                || root.previewEndKey === keyNumber
            width: root.badgeSize * (targeted ? 1.04 : 0.81)
            height: width
            radius: width / 2
            visible: !coveredByAnchor && !coveredByNote
            color: targeted ? "#ee133f47" : "#dc1c2732"
            border.width: targeted ? 2 : 1
            border.color: targeted ? root.accent : "#839fb6c6"
            Image {
                id: ghost
                objectName: "visualDiscGhost_" + parent.keyNumber
                anchors.centerIn: parent
                width: parent.width * 1.36
                height: width
                visible: root.hoverKey === parent.keyNumber && !!root.hoverIcon
                source: visible ? root.hoverIcon : ""
                fillMode: Image.PreserveAspectFit
                opacity: 0.72
                mipmap: true
            }
            Text {
                anchors.centerIn: parent
                text: String(parent.keyNumber)
                style: ghost.visible ? Text.Outline : Text.Normal
                styleColor: "#102226"
                color: parent.targeted && !ghost.visible ? root.accent : root.ink
                font.weight: Font.DemiBold
                font.pixelSize: Math.max(10, root.badgeSize * 0.42)
            }
        }
    }

    // Active slot note halo badges: translucent center lets native preview sprites show through
    Repeater {
        id: markers
        model: root.heads
        delegate: Rectangle {
            id: badge
            required property var modelData
            objectName: "visualDiscBadge_" + modelData.noteId
            readonly property point at: root.noteCenter(modelData)
            readonly property bool selected: root.controller?.selectedNote === modelData.noteId
                || root.highlighted.has(modelData.noteId)
            readonly property bool representedBySlideAnchor: !!root.selectedSlide && !slidePreview.drawing
                && modelData.groupFirst === root.selectedSlide.groupFirst
            x: at.x - width / 2
            y: at.y - height / 2
            width: root.badgeSize
            height: width
            visible: !representedBySlideAnchor
            readonly property bool hovered: visible && pointer.enabled && pointer.containsMouse
                && contains(mapFromItem(pointer, pointer.mouseX, pointer.mouseY))
            readonly property color rim: !modelData.editable ? root.muted
                : modelData.isBreak || modelData.headBreak ? root.endpointColor
                : modelData.touchPad ? root.accent : modelData.slideShape ? "#8fdcff" : "#ff9cbf"
            radius: modelData.editable ? width / 2 : width * 0.22
            color: Qt.tint("#cf12202b", Qt.alpha(rim, selected || hovered ? 0.32 : 0.12))
            border.width: selected || hovered ? 2.5 : 1.5
            border.color: selected ? root.ink : rim

            Rectangle {
                visible: badge.selected
                anchors.fill: parent
                anchors.margins: -3
                radius: badge.modelData.editable ? width / 2 : width * 0.24
                color: "transparent"
                border.width: 1.5
                border.color: badge.rim
                opacity: 0.95
            }

            Text {
                anchors.centerIn: parent
                text: badge.modelData.sensorId || (badge.modelData.key || "?")
                color: "#ffffff"
                style: Text.Outline
                styleColor: "#102226"
                font.bold: true
                font.pixelSize: Math.max(9, root.badgeSize * 0.42)
            }
            FireworkTag {
                objectName: "visualFirework_" + badge.modelData.noteId
                visible: !!badge.modelData.firework
            }
            Rectangle {
                objectName: "visualDiscBranchCount_" + badge.modelData.noteId
                visible: badge.modelData.branchCount > 1
                // Keep the count on the inside of the rim even in a compact pane.
                x: badge.at.x > root.field.x + root.field.width / 2 ? badge.width * 0.28 - width : badge.width * 0.72
                y: badge.at.y > root.field.y + root.field.height / 2 ? badge.height * 0.32 - height : badge.height * 0.68
                width: countLabel.implicitWidth + 7
                height: countLabel.implicitHeight + 3
                color: "#152935"
                border.color: badge.rim
                radius: 4
                Text {
                    id: countLabel
                    anchors.centerIn: parent
                    text: "×" + badge.modelData.branchCount
                    font.pixelSize: Math.max(9, Math.round(root.badgeSize * 0.33))
                    font.weight: Font.DemiBold
                    color: root.ink
                }
            }
        }
    }

    Rectangle {
        objectName: "visualDiscDragTarget"
        visible: root.controller?.dragKey > 0
        readonly property bool blocked: visible && !!root.selectedSlide
            && !root.controller.slideStrokeStart && !root.endpointPreview
        z: blocked ? 1 : 0
        readonly property point at: root.center(root.controller?.dragKey ?? 0, "")
        x: at.x - width / 2
        y: at.y - height / 2
        width: root.badgeSize * 1.2
        height: width
        radius: width / 2
        color: blocked ? "#a7411425" : "#4d71e1cf"
        border.width: 2
        border.color: blocked ? "#ff95a1" : root.accent
        Rectangle {
            visible: parent.blocked
            anchors.centerIn: parent
            width: parent.width - 3
            height: 2
            rotation: 45
            color: parent.border.color
        }
    }

    Item {
        objectName: "visualSlideStartAnchor"
        visible: root.pendingSlide
        readonly property point at: root.center(root.controller?.placementStartKey || 1, "")
        width: root.badgeSize * 1.32
        height: width
        x: at.x - width / 2
        y: at.y - height / 2
        StarIcon {
            anchors.fill: parent
            fillColor: root.accent
            strokeColor: "#14333b"
            strokeWidth: 2
        }
    }

    component SlideAnchor: Rectangle {
        id: anchor
        required property bool tail
        readonly property point at: {
            const note = root.selectedSlide
            if (!note) return Qt.point(0, 0)
            const p = root.center(tail ? slidePreview.end : slidePreview.start, "")
            if (!tail || slidePreview.start !== slidePreview.end) return p
            // Separate the two handles on a loop that returns to its head.
            const dx = root.field.x + root.field.width / 2 - p.x, dy = root.field.y + root.field.height / 2 - p.y
            const offset = width * 1.15 / (Math.hypot(dx, dy) || 1)
            return Qt.point(p.x + dx * offset, p.y + dy * offset)
        }
        readonly property bool draggable: !root.boxTool && !slidePreview.endpoint && !!root.selectedSlide?.editable
            && (!tail || root.selectedSlide.kind !== "wifi")
        readonly property bool hovered: pointer.containsMouse && contains(mapFromItem(pointer, pointer.mouseX, pointer.mouseY))
        visible: !!root.selectedSlide && !slidePreview.drawing
        x: at.x - width / 2
        y: at.y - height / 2
        width: root.badgeSize * 1.12
        height: width
        radius: width / 2
        color: tail ? "#f42c2c2a" : "#f41a393b"
        border.width: hovered && draggable ? 3 : 2
        border.color: tail ? root.endpointColor : root.accent
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            radius: width / 2
            color: "transparent"
            border.color: "#b5182631"
            border.width: 2
        }

        StarIcon {
            visible: !anchor.tail
            anchors.centerIn: parent
            width: parent.width * 0.72
            height: width
            fillColor: root.accent
            strokeColor: "#102826"
            strokeWidth: 1.2
        }

        Text {
            visible: anchor.tail
            anchors.centerIn: parent
            text: String(slidePreview.end)
            color: root.endpointColor
            font.bold: true
            font.pixelSize: root.badgeSize * 0.52
        }
        ToolTip.visible: visible && draggable && hovered && pointer.enabled && !pointer.pressed
        ToolTip.delay: 500
        ToolTip.text: qsTrId(tail ? "visual.drag_extend" : "visual.drag_branch")
    }
    SlideAnchor { id: headAnchor; objectName: "visualDiscHeadAnchor"; tail: false }
    SlideAnchor { id: tailAnchor; objectName: "visualDiscTailAnchor"; tail: true }

    Rectangle {
        objectName: "visualDiscSelection"
        visible: pointer.boxing && pointer.moved
        x: Math.min(pointer.down.x, pointer.end.x)
        y: Math.min(pointer.down.y, pointer.end.y)
        width: Math.abs(pointer.down.x - pointer.end.x)
        height: Math.abs(pointer.down.y - pointer.end.y)
        color: Qt.alpha(root.accent, 0.15)
        border.color: root.accent
    }

    MouseArea {
        id: pointer
        enabled: !root.controller?.playbackReadOnly
        anchors.fill: parent
        acceptedButtons: root.pasting ? Qt.RightButton : Qt.LeftButton | Qt.RightButton
        hoverEnabled: true
        preventStealing: true
        cursorShape: root.pasting ? Qt.ArrowCursor : root.boxTool || boxing ? Qt.CrossCursor
            : (headAnchor.visible && headAnchor.draggable && headAnchor.hovered)
                     || (tailAnchor.visible && tailAnchor.draggable && tailAnchor.hovered)
            ? (pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor)
            : root.pointedMarker ? (root.pointedMarker.editable ? Qt.OpenHandCursor : Qt.PointingHandCursor)
            : root.pointedLeg || (pressed && segmentHit) ? Qt.PointingHandCursor
            : root.lockedPlacement && !markerAt(Qt.point(mouseX, mouseY))
                && (root.hoverKey || (root.touchTool && root.controller.sensorAt(root.field, Qt.point(mouseX, mouseY))))
            ? Qt.ForbiddenCursor
            : root.hoverKey || root.hoverPad ? Qt.CrossCursor : Qt.ArrowCursor
        property point down
        property point end
        property bool moved: false
        property bool boxing: false
        property int boxEpoch: -1
        property bool cancelled: false
        function cancelPointer() {
            cancelled = true
            boxing = false
            slideGesture = false
            completingSlide = false
            segmentHit = false
            root.controller?.cancelGesture()
        }
        function markerAt(p) {
            if (headAnchor.visible && headAnchor.contains(headAnchor.mapFromItem(root, p)))
                return root.selectedSlide
            for (let i = markers.count - 1; i >= 0; --i) {
                const badge = markers.itemAt(i)
                if (badge?.visible && badge.contains(badge.mapFromItem(root, p))) return badge.modelData
            }
            return null
        }
        function finishBox(p) {
            boxing = false
            if (boxEpoch !== root.controller.mapEpoch || !root.controller.mapReady) return
            if (moved || Math.hypot(p.x - down.x, p.y - down.y) >= Qt.styleHints.startDragDistance) {
                root.controller.selectBox(boxEpoch, root.boxedNotes(down, p))
                return
            }
            const note = markerAt(p)
            if (note) {
                root.controller.press(note.noteId, 0)
                root.controller.release(0)
            } else root.controller.selectBox(boxEpoch, [])
        }
        property int downNote: -1
        property bool sensorGesture: false
        property bool slideGesture: false
        property bool segmentHit: false
        property bool completingSlide: false
        property int endKeyPressed: 0
        onPressed: mouse => {
            root.forceActiveFocus()
            cancelled = false
            // A second button cancels the active stroke. It must not retarget and delete the note underneath it.
            if ((mouse.buttons & Qt.LeftButton) && (mouse.buttons & Qt.RightButton)) {
                cancelPointer()
                root.controller.cancelPlacement()
                return
            }
            if (root.pasting || (mouse.button === Qt.RightButton && root.controller.placementStartKey > 0)) {
                cancelPointer()
                root.controller.cancelPlacement()
                return
            }
            down = Qt.point(mouse.x, mouse.y)
            end = down
            moved = false
            downNote = -1
            slideGesture = false
            segmentHit = false
            completingSlide = root.pendingSlide
            if (completingSlide) {
                endKeyPressed = root.controller.ringKey(root.field, down)
                return
            }
            if (mouse.button === Qt.LeftButton && (root.boxTool || (mouse.modifiers & Qt.ShiftModifier))) {
                boxEpoch = root.controller.mapEpoch
                boxing = true
                return
            }
            sensorGesture = root.touchTool
            if (mouse.button === Qt.LeftButton && root.selectedSlide) {
                for (const anchor of [headAnchor, tailAnchor]) {
                    if (anchor.draggable && anchor.contains(anchor.mapFromItem(root, down))) {
                        slideGesture = true
                        sensorGesture = false
                        root.controller.beginSlideAnchor(anchor.tail)
                        return
                    }
                }
            }
            const marker = markerAt(down)
            if (marker) {
                downNote = marker.noteId
                sensorGesture = !!marker.touchPad
            }
            if (mouse.button === Qt.LeftButton && downNote < 0 && root.selectedSlide?.editable) {
                const segment = slidePreview.hitSegment(down)
                if (segment) {
                    if (segment.id !== root.selectedSlide.noteId) root.controller.selectBranch(segment.id)
                    root.controller.selectSegment(segment.index)
                    segmentHit = true
                    return
                }
            }
            if (mouse.button === Qt.RightButton && downNote < 0) root.controller.cancelPlacement()
            if (mouse.button === Qt.LeftButton || downNote >= 0) {
                const pad = sensorGesture ? root.controller.sensorAt(root.field, down) : ""
                const key = root.controller.ringKey(root.field, down)
                slideGesture = mouse.button === Qt.LeftButton && !sensorGesture && root.controller.tool === "slide" && key > 0
                if (slideGesture) root.controller.beginSlideStroke(key, downNote)
                else root.controller.press(downNote, sensorGesture ? (pad ? 9 : 0) : key, pad)
            }
        }
        onPositionChanged: mouse => {
            if (cancelled || segmentHit || completingSlide || !pressedButtons) return
            const p = Qt.point(mouse.x, mouse.y)
            moved = moved || Math.hypot(p.x - down.x, p.y - down.y) >= Qt.styleHints.startDragDistance
            if (boxing) { end = p; return }
            if ((!sensorGesture || slideGesture) && moved && (pressedButtons & Qt.LeftButton)) root.controller?.move(root.controller.ringKey(root.field, p))
        }
        onReleased: mouse => {
            if (cancelled) return
            if (boxing) {
                if (mouse.button === Qt.LeftButton) finishBox(Qt.point(mouse.x, mouse.y))
                else cancelPointer()
                return
            }
            if (segmentHit) { segmentHit = false; return }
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
        onCanceled: cancelPointer()
    }
    onBoxToolChanged: if (pointer?.pressed) pointer.cancelPointer()
    onVisibleChanged: if (!visible && pointer?.pressed) pointer.cancelPointer()
    Connections {
        target: root.controller
        function onMapChanged() {
            if (pointer.boxing) pointer.cancelPointer()
        }
    }

    function editKey(event) {
        if (controller?.playbackReadOnly) return ""
        if ((event.key === Qt.Key_Escape || event.matches(StandardKey.Undo))
                && (pointer.pressed || controller?.placementStartKey || root.pasting)) return "cancel"
        if (pointer.pressed && (event.matches(StandardKey.Copy) || event.matches(StandardKey.Cut)
                || event.matches(StandardKey.Paste) || event.matches(StandardKey.SelectAll))) return "ignore"
        if (controller?.pastePending) return ""
        if (event.matches(StandardKey.Undo)) return "undo"
        if (event.matches(StandardKey.Redo)) return "redo"
        if (event.modifiers !== Qt.NoModifier) return ""
        switch (event.key) {
        case Qt.Key_Delete: case Qt.Key_Backspace: return "delete"
        case Qt.Key_1: return "tool_1"
        case Qt.Key_2: return "tool_2"
        case Qt.Key_3: return "tool_3"
        case Qt.Key_4: return "tool_4"
        case Qt.Key_V: return "toggle_box"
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
        if (event.isAutoRepeat || (pointer.pressed && op !== "cancel")) return
        if (op === "cancel") {
            pointer.cancelPointer()
            controller.cancelPlacement()
        }
        else if (op === "undo" || op === "redo") controller.requestHistory(op === "redo")
        else if (op === "delete") controller.removeSelected()
        else if (op === "tool_1") { controller.boxSelectionMode = false; controller.tool = "tap" }
        else if (op === "tool_2") { controller.boxSelectionMode = false; controller.tool = "hold" }
        else if (op === "tool_3") { controller.boxSelectionMode = false; controller.tool = "slide" }
        else if (op === "tool_4") { controller.boxSelectionMode = false; controller.tool = controller.tool === "touch" ? "touch_hold" : "touch" }
        else if (op === "toggle_box") controller.boxSelectionMode = !controller.boxSelectionMode
        else controller.toggleModifier(op)
    }
    onActiveFocusChanged: if (!activeFocus) pointer?.cancelPointer()
    Component.onDestruction: controller?.cancelGesture()
}
