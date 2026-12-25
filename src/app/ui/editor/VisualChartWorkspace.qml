pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl as ControlsImpl
import QtQuick.Layouts
import QtQuick.Window
import MiaCode.UI
import "VisualChartCommands.js" as Commands

FocusScope {
    id: root
    objectName: "visualChartWorkspace"
    required property var controller
    required property var timeline
    signal navigationGesture()
    signal sourceRequested(int start, int end)
    readonly property bool editingCode: codeOpen && (code.activeFocus || code.focus)
    readonly property bool shortcutsVisible: !!shortcutSheet.dialog?.visible
    // The preview can load its overlay from a different QML module instance.
    // Use the canvas interface, independent of the component URL.
    readonly property var focusedDisc: {
        const item = root.Window.window?.activeFocusItem
        return item?.visualChartCanvas && item !== root && item !== tracks ? item : null
    }
    function showShortcuts() {
        if (visible && !shortcutSheet.active) shortcutSheet.active = true
    }
    Loader {
        id: shortcutSheet
        readonly property VisualChartShortcuts dialog: item as VisualChartShortcuts
        active: false
        sourceComponent: VisualChartShortcuts {
            iconSkinRevision: root.iconSkinRevision
            onClosed: shortcutSheet.active = false
        }
        onLoaded: dialog.open()
    }
    onCodeOpenChanged: if (visible && !codeOpen) tracks.forceActiveFocus()
    readonly property alias previewHost: preview
    readonly property alias codeHost: code
    readonly property bool canEdit: !!controller?.mapReady && !controller.playbackReadOnly
    property bool codeOpen: false
    property real codeControlsHeight: 0
    property real zoom: 1
    property string iconSkinRevision: ""
    property real transportEnd: 0
    property int subdivision: 4
    property Item backgroundSource
    readonly property var panelColors: {
        const palette = Theme.colors
        const surface = palette.background.elevated
        const text = Object.assign({}, palette.text, {
            primary: inkAgainst(palette.text.primary, surface, 4.52),
            secondary: inkAgainst(palette.text.secondary, surface, 4.52)
        })
        return Object.assign({}, palette, {text})
    }
    readonly property var stageColors: Theme.darkTheme ? Theme.colors : Theme.themeCatalog.dark.colors
    readonly property int panelInset: Theme.panelPadding + 3
    readonly property bool compactPanel: toolsPane.height < 756
    readonly property int sectionInset: Math.round(Math.max(5, Math.min(10, 5 + (toolsPane.height - 688) / 17)))
    readonly property color selectionInk: inkAgainst(panelColors.accent.focus, selectionFill, 3.05)
    readonly property color selectionFill: Qt.tint(panelColors.background.elevated,
        Qt.alpha(panelColors.accent.primary, Theme.darkTheme ? 0.27 : 0.10))
    // Keep small labels readable without changing the palette outside this inspector.
    function luminance(color) {
        const linear = x => x <= 0.04045 ? x / 12.92 : ((x + 0.055) / 1.055) ** 2.4
        return 0.2126 * linear(color.r) + 0.7152 * linear(color.g) + 0.0722 * linear(color.b)
    }
    function inkAgainst(preferred, surface, minimum) {
        const base = Qt.alpha(preferred, 1)
        const background = luminance(Qt.color(surface))
        const direction = background < 0.18 ? 1 : -1
        for (let i = 0; i <= 16; ++i) {
            const ink = i ? Theme.shiftLightness(base, direction * i * 0.015) : base
            const value = luminance(ink)
            if ((Math.max(background, value) + 0.05) / (Math.min(background, value) + 0.05) >= minimum)
                return ink
        }
        return base
    }
    readonly property color actionFill: inkAgainst(panelColors.accent.primary, panelColors.text.onAccent, 4.52)
    readonly property var selected: controller?.notes.find(n => n.noteId === controller.selectedNote)
    readonly property string selectedNoteTime: visible && canEdit && selected && !pasting && !choosingEnd
        && !tracks.boxGesture && Math.abs(selected.second - controller.playheadSecond) > 0.0005
        ? tracks.timeStamp(selected.second) : ""
    function locateSelectedNote() {
        if (!selectedNoteTime) return
        tracks.pannedSecond = NaN
        controller.seekSlot(controller.slotId)
        tracks.forceActiveFocus()
    }
    readonly property var segment: selected?.segments[controller?.segmentIndex ?? 0]
    property LaneNode activeLanePicker: null
    // A first key belongs to every branch. An intermediate key belongs
    // to both adjacent segments. Project those keys once for both views.
    function projectEndpoints(index, start, end) {
        const keys = {}
        for (const note of controller.notes) {
            if (note.groupFirst !== selected.groupFirst || !note.segments.length) continue
            const lanes = [note.key, ...note.segments.map(s => s.end)]
            if (index === 0) lanes[0] = start
            if (note.noteId === selected.noteId) {
                lanes[index] = start
                lanes[index + 1] = end
            }
            keys[note.noteId] = lanes
        }
        return {noteId: selected.noteId, keys, start, end}
    }
    readonly property int movingSlideHead: canEdit && selected?.editable && selected.slideShape
        && !controller.slideStrokeStart ? controller.dragKey : 0
    readonly property var endpointPreview: {
        if (movingSlideHead) {
            const end = selected.segments[0]?.end
            return end && controller.slideEndpointsAllowed(movingSlideHead, end, 0)
                ? projectEndpoints(0, movingSlideHead, end) : null
        }
        const node = activeLanePicker
        if (!canEdit || !node?.popup.visible || !selected?.editable || node.noteId !== selected.noteId) return null
        const key = node.choices[node.highlightedIndex]
        if (!key || key === node.lane) return null
        const ends = node.pair(key)
        return projectEndpoints(node.segmentIndex, ends[0], ends[1])
    }
    readonly property string slideShapePreview: shapePicker.preview
    readonly property var timelineSlidePreview: tracks.discDraft
    readonly property int branchPreviewId: {
        const button = branchList.hoveredButton
        if (!(selected?.branchCount > 1)) return -1
        if (button?.visible && button.hovered && !button.selected) return selected.groupFirst + button.index
        const branch = tracks.hoveredBranch ?? discNote
        return branch && branch.groupFirst === selected.groupFirst && branch.noteId !== selected.noteId
            ? branch.noteId : -1
    }
    readonly property bool pasting: controller?.pastePending ?? false
    readonly property bool choosingEnd: (controller?.placementStartKey ?? 0) > 0
    readonly property bool undoCancelsGesture: canEdit && (pasting || choosingEnd
        || tracks.pointerEditing || !!focusedDisc?.pointerEditing)
    function undo() {
        if (tracks.pointerEditing) tracks.cancelPointerEdit()
        else if (focusedDisc?.pointerEditing) focusedDisc.cancelPointerEdit()
        else controller.requestHistory(false)
    }
    readonly property bool hasBox: (controller?.boxNotes.length ?? 0) > 0
    readonly property int activeDragCount: {
        if (tracks.draggingBox) return tracks.dragSelectionCount
        return focusedDisc?.dragSelectionCount ?? -1
    }
    readonly property bool showingBoxMode: tracks.boxTool || activeDragCount >= 0
    readonly property bool canCopyNotes: canEdit && activeDragCount < 0 && !pasting && !choosingEnd && (hasBox || !!selected?.editable)
    readonly property bool canPasteNotes: canEdit && activeDragCount < 0 && !pasting && !choosingEnd && !!controller?.canPaste
    readonly property var selectedSource: {
        const epoch = controller?.mapEpoch
        return selected && controller.mapReady ? controller.selectedSource() : null
    }
    property var blockedSource: null
    Connections {
        target: root.controller
        function onPlacementBlocked(start, end) {
            root.blockedSource = {start, end, epoch: root.controller.mapEpoch}
        }
        function onMapChanged() { root.blockedSource = null }
        function onToolChanged() { root.blockedSource = null }
        function onPlayheadChanged() { root.blockedSource = null }
        function onBoxSelectionModeChanged() { root.blockedSource = null }
    }
    onCanEditChanged: if (!canEdit) blockedSource = null
    onSelectedChanged: if (selected) blockedSource = null
    onHasBoxChanged: if (hasBox) blockedSource = null
    onPastingChanged: if (pasting) {
        blockedSource = null
        tools.rhythmOrigin = NaN
    }
    onChoosingEndChanged: if (choosingEnd) blockedSource = null
    function openBlockedSource() {
        const span = blockedSource
        blockedSource = null
        if (!span) return
        codeOpen = true
        Qt.callLater(() => {
            if (visible && codeOpen && controller?.mapEpoch === span.epoch)
                sourceRequested(span.start, span.end)
        })
    }
    function openSource() {
        const source = selectedSource
        if (!source?.text) return
        codeOpen = true
        Qt.callLater(revealSource, controller.mapEpoch, controller.selectedNote)
    }
    function revealSource(epoch, noteId) {
        if (visible && codeOpen && controller?.mapEpoch === epoch
                && controller.selectedNote === noteId && selectedSource?.text)
            sourceRequested(selectedSource.start, selectedSource.end)
    }
    readonly property bool touchTool: controller?.tool.startsWith("touch") ?? false
    function noteName(kind) {
        switch (kind) {
        case "tap": return "Tap"
        case "hold": return "Hold"
        case "slide": return "Slide"
        case "wifi": return "Wi-Fi"
        case "touch": return "Touch"
        case "touch_hold": return "Touch Hold"
        default: return kind ?? ""
        }
    }
    // Hover can refer to any visible beat. Keep the pinned inspector and
    // its clipboard target independent of this temporary status readout.
    property int discPointedNoteId: -1
    readonly property var discNote: discPointedNoteId >= 0
        ? controller?.notes.find(n => n.noteId === discPointedNoteId) : null
    readonly property var pointedNote: {
        if (!canEdit || pasting || choosingEnd || hasBox || tracks.boxTool || tracks.pointerEditing) return null
        if (discNote) return discNote
        return tracks.hoverNoteId >= 0 && !tracks.hoverMarker?.members ? tracks.hoverMarker?.note : null
    }
    readonly property string pointedToken: {
        if (!pointedNote) return ""
        const epoch = discNote ? controller.mapEpoch : tracks.hoverMarker?.row.epoch ?? -1
        const raw = (controller.noteSource(epoch, pointedNote.noteId).text ?? "")
            .replace(/\s+/g, " ").trim()
        return raw.length > 24 ? raw.slice(0, 13) + "…" + raw.slice(-10) : raw
    }
    readonly property var inspectedNote: branchPreviewId >= 0
        ? controller?.notes.find(n => n.noteId === branchPreviewId) : tracks.resizeTarget ?? pointedNote ?? tracks.hoveredBranch ?? selected
    readonly property bool adjustingZoom: {
        const focus = root.Window.window?.activeFocusItem
        return focus instanceof Slider && focus.parent === zoomControl
    }
    readonly property string statusName: {
        if (adjustingZoom) return qsTrId("visual.zoom") + " " + Math.round(zoom * 100) + "%"
        if (activeDragCount >= 0) return tr1("visual.selection_count", activeDragCount)
        if (pasting) return qsTrId("visual.paste_preview")
        if (tracks.blockedTarget) return qsTrId("visual.locked_beat")
        if (Number.isFinite(tracks.touchSeekSecond))
            return tr1("visual.locate_note", tracks.timeStamp(tracks.touchSeekSecond))
        if (Number.isFinite(tracks.placementSecond))
            return noteName(controller.tool) + " " + tracks.hoverLane
        if (hasBox) return tr1("visual.selection_count", controller.boxNotes.length)
        if (endpointPreview) {
            const path = endpointPreview.keys[endpointPreview.noteId]
            const label = path.length <= 5 ? path.join(" → ") : endpointPreview.start + " → " + endpointPreview.end
            return noteName(selected.kind) + " " + label
        }
        if (selected && !controller.slideStrokeStart) {
            const to = selected.touchPad ? focusedDisc?.moveSensor
                : !selected.slideShape ? controller.dragKey : 0
            if (to) return noteName(selected.kind) + " " + (selected.sensorId || selected.key) + " → " + to
        }
        const note = inspectedNote
        if (note) {
            const address = pointedToken || note.sensorId || (note.slideShape
                ? note.key + " → " + note.endKey : String(note.key || ""))
            const branch = note.branchCount > 1
                ? "  " + (note.noteId - note.groupFirst + 1) + "/" + note.branchCount : ""
            return (note.editable ? "" : qsTrId("editor.visual_chart.readonly") + "  ")
                + noteName(note.kind) + " " + address + branch
        }
        if (controller?.playbackReadOnly) return qsTrId("editor.visual_chart.readonly")
        return tracks.boxTool ? qsTrId("visual.box_tool") : noteName(controller?.tool)
    }
    readonly property string statusDetail: {
        if (!controller?.mapReady) return ""
        if (adjustingZoom) return qsTrId("visual.zoom_keys")
        if (tracks.blockedTarget) return qsTrId("visual.show_source")
        if (activeLanePicker?.popup.visible) return qsTrId("visual.confirm_lane")
        if (tracks.resizeTarget) return tr1("visual.resize_tail", tracks.timeStamp(tracks.resizeTarget.endSecond))
        if (Number.isFinite(tracks.touchSeekSecond))
            return formatPosition(controller.positionAt(tracks.touchSeekSecond))
        if (tracks.draggingBox) return tracks.timeStamp(tracks.boxTargetSecond)
        if (pasting || activeDragCount >= 0) return ""
        if (Number.isFinite(tracks.draftSecond)) return tracks.timeStamp(tracks.draftSecond)
        if (movingSlideHead && !endpointPreview) return qsTrId("visual.invalid_slide_head")
        if (choosingEnd) return ""
        const second = Number.isFinite(tracks.placementSecond) ? tracks.placementSecond : pointedNote?.second
        if (Number.isFinite(second))
            return formatBeat(controller.positionAt(second)) + "  " + tracks.timeStamp(second)
        return ""
    }
    readonly property bool slideProperties: selected ? ["slide", "wifi"].includes(selected.kind) : controller?.tool === "slide"
    readonly property bool touchProperties: selected ? !!selected.touchPad : touchTool
    readonly property bool visualChartCanvas: true
    readonly property var playheadPosition: {
        const epoch = controller?.mapEpoch
        return controller?.mapReady ? controller.positionAt(controller.playheadSecond) : null
    }
    readonly property var position: {
        if (!playheadPosition) return null
        if (tracks.draggingBox) return controller.positionAt(Math.max(controller.firstSeconds, tracks.boxTargetSecond))
        if (Number.isFinite(tracks.draftSecond)) return controller.positionAt(tracks.draftSecond)
        return playheadPosition
    }
    function formatMetric(value, decimals = 2) {
        if (typeof value !== "number" || !Number.isFinite(value)) return ""
        return String(Number(value.toFixed(decimals)))
    }
    function tr1(id, arg) {
        const tpl = qsTrId(id)
        return tpl.includes("%1") ? tpl.arg(arg) : `${tpl} ${arg}`
    }
    readonly property string positionText: formatPosition(position)
    readonly property string pastePositionText: pasting && tracks.pasteInfo.count
        ? formatPosition(controller.positionAt(tracks.pasteInfo.second)) : ""
    function formatBeat(p) {
        if (!p || p.measure === undefined) return ""
        return `${p.measure}:${formatMetric(p.beat, 4)}`
    }
    function formatPosition(p) {
        return !p || p.measure === undefined ? "" : formatBeat(p) + "   " + formatMetric(p.bpm) + " BPM"
    }
    function describePosition(p) {
        if (!p || p.measure === undefined) return ""
        const tpl = qsTrId("visual.position")
        const m = String(p.measure)
        const b = formatMetric(p.beat, 4)
        const bpm = formatMetric(p.bpm, 2)
        return tpl.includes("%1") ? tpl.arg(m).arg(b).arg(bpm) : formatPosition(p)
    }
    onVisibleChanged: {
        blockedSource = null
        codeOpen = false
        if (visible) tracks.forceActiveFocus()
        else shortcutSheet.dialog?.close()
    }
    function clearSelection() {
        controller.selectBox(controller.mapEpoch, [])
        tracks.forceActiveFocus()
    }
    function beginPaste() {
        if (!canPasteNotes) return
        controller.pasteBox()
        if (controller.pastePending) tracks.forceActiveFocus()
    }
    readonly property var subdivisionLadder: [1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 384]
    function stepSubdivision(delta) {
        const cur = root.subdivision
        if (delta > 0) {
            for (const v of subdivisionLadder) {
                if (v > cur) { root.subdivision = v; return }
            }
        } else if (delta < 0) {
            for (let i = subdivisionLadder.length - 1; i >= 0; --i) {
                if (subdivisionLadder[i] < cur) { root.subdivision = subdivisionLadder[i]; return }
            }
        }
    }
    function shortcut(event) {
        const focusItem = root.Window.window?.activeFocusItem
        if (code.activeFocus || !visible || shortcutsVisible || focusItem instanceof TextInput) return ""
        if (focusItem instanceof ComboBox || focusItem instanceof Slider) {
            if (event.key === Qt.Key_Escape && !(focusItem instanceof ComboBox && focusItem.popup.visible))
                return "focus_tracks"
            if (event.matches(StandardKey.Cut) || event.matches(StandardKey.Copy)
                    || event.matches(StandardKey.Paste) || event.matches(StandardKey.SelectAll)) return "ignore"
            if (!event.matches(StandardKey.Undo) && !event.matches(StandardKey.Redo)) return ""
        }
        if ((event.key === Qt.Key_Question && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)))
                || (event.key === Qt.Key_Slash && event.modifiers === Qt.ShiftModifier)) return "shortcuts"
        if (!canEdit) return ""
        if (event.key === Qt.Key_Escape) {
            if (Number.isFinite(tools.rhythmOrigin)) return "leave_rhythm"
            if (blockedSource) return "close_blocked"
            if (choosingEnd || pasting) return "cancel"
            if (hasBox || selected) return "deselect"
        }
        if (pasting) {
            if (event.matches(StandardKey.Paste) || event.matches(StandardKey.Cut)
                || event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace
                || (event.modifiers === Qt.NoModifier && [Qt.Key_B, Qt.Key_X, Qt.Key_F].includes(event.key)))
                return "ignore"
            if (event.modifiers === Qt.NoModifier && (event.key === Qt.Key_Enter || event.key === Qt.Key_Return))
                return "confirm_paste"
        }
        if (event.matches(StandardKey.Copy)) return canCopyNotes ? "copy" : "ignore"
        if (event.matches(StandardKey.Cut)) return canCopyNotes ? "cut" : "ignore"
        if (event.matches(StandardKey.Paste)) return canPasteNotes ? "paste" : "ignore"
        if (event.matches(StandardKey.SelectAll)) return pasting || choosingEnd ? "ignore" : "select_all"
        if (event.matches(StandardKey.Undo)) return "undo"
        if (event.matches(StandardKey.Redo)) return "redo"
        if (event.modifiers !== Qt.NoModifier) return ""
        switch (event.key) {
        case Qt.Key_Up: return "step_up"
        case Qt.Key_Down: return "step_down"
        case Qt.Key_BracketLeft: return "div_down"
        case Qt.Key_BracketRight: return "div_up"
        case Qt.Key_Home: return Number.isFinite(tracks.pannedSecond) ? "return_playhead" : ""
        }
        return Commands.editKey(event.key)
    }
    Keys.onShortcutOverride: e => { if (shortcut(e)) e.accepted = true }
    Keys.onPressed: e => {
        const action = shortcut(e)
        if (!action) return
        e.accepted = true
        const repeatable = action === "step_up" || action === "step_down"
        if (e.isAutoRepeat && !repeatable) return
        if (action === "ignore") return
        if (action === "undo") {
            root.undo()
            return
        }
        if (tracks.pointerEditing) {
            if (action === "cancel") tracks.cancelPointerEdit()
            return
        }
        if (focusedDisc?.pointerEditing) return
        if (action === "focus_tracks") tracks.forceActiveFocus()
        else if (action === "leave_rhythm") tools.leaveRhythm()
        else if (action === "shortcuts") showShortcuts()
        else if (action === "close_blocked") blockedSource = null
        else if (action === "cancel") controller.cancelPlacement()
        else if (action === "deselect") clearSelection()
        else if (action === "confirm_paste") tracks.commitPaste()
        else if (action === "redo") controller.requestHistory(true)
        else if (action === "copy" || action === "cut") controller.copyBox(action === "cut")
        else if (action === "paste") beginPaste()
        else if (action === "select_all") controller.selectAllNotes()
        else if (action === "delete") controller.removeSelected()
        else if (action.startsWith("tool_")) Commands.selectTool(controller, Number(action.slice(5)))
        else if (action === "toggle_box") controller.boxSelectionMode = !controller.boxSelectionMode
        else if (action === "step_up" || action === "step_down") {
            const direction = action === "step_up" ? 1 : -1
            if (pasting) tracks.nudgePaste(direction)
            else tracks.stepGrid(direction)
        }
        else if (action === "div_down") stepSubdivision(-1)
        else if (action === "div_up") stepSubdivision(1)
        else if (action === "return_playhead") tracks.pannedSecond = NaN
        else controller.toggleModifier(action)
    }

    component Caption: Text {
        font.family: Theme.uiFont
        font.pixelSize: Theme.compactFontSize
        font.weight: Font.DemiBold
        color: Theme.colors.text.section
        wrapMode: Text.WordWrap
        Layout.fillWidth: true
    }
    component PanelCaption: Caption {
        font.pixelSize: Theme.secondaryFontSize
        color: root.panelColors.text.heading
    }
    component HintText: Caption {
        color: root.panelColors.text.secondary
        font.weight: Font.Normal
        wrapMode: Text.Wrap
    }
    component PanelSection: Item {
        id: section
        default property alias content: contents.data
        property int rowSpacing: root.compactPanel ? (toolsPane.height < 700 ? 3 : 4) : 6
        property bool divider: true
        Layout.fillWidth: true
        implicitHeight: contents.implicitHeight + 2 * root.sectionInset
        Rectangle {
            width: parent.width
            height: 1 / section.Screen.devicePixelRatio
            color: Theme.separatorColor
            visible: section.divider
        }
        ColumnLayout {
            id: contents
            width: parent.width
            y: root.sectionInset
            spacing: section.rowSpacing
        }
    }
    component PanelButton: AppButton {
        id: command
        colorScheme: root.panelColors
        minimumButtonWidth: 0
        implicitHeight: 27
        font.pixelSize: Theme.secondaryFontSize
        leftPadding: 6
        rightPadding: 6
        focusPolicy: Qt.StrongFocus
        background: HoverChrome {
            fillBounds: true
            cornerRadius: Theme.compactControlRadius
            readonly property bool chosen: command.enabled && (command.selected || command.checked)
            emphasizedFill: command.enabled && command.filled
            baseColor: !command.enabled ? root.panelColors.background.controlDisabled
                     : command.destructive ? root.panelColors.danger.primary
                     : command.emphasized ? root.actionFill
                     : chosen ? root.selectionFill : root.panelColors.background.elevated
            borderColor: chosen ? root.selectionInk : command.filled ? "transparent" : root.panelColors.border.normal
            borderWidth: chosen ? 1 : 1 / command.Screen.devicePixelRatio
            stateColors: command.destructive ? root.panelColors.dangerState
                       : command.emphasized ? root.panelColors.accentState : root.panelColors.buttonState
            hovered: command.hovered
            pressed: command.down
            focused: command.visualFocus
        }
    }
    component GlyphCommand: PanelButton {
        id: command
        required property string symbol
        property bool iconOnly: false
        property int turn: 0
        property bool reverse: false
        contentItem: Item {
            id: box
            implicitWidth: glyph.width + (command.iconOnly ? 0 : 4 + label.implicitWidth)
            implicitHeight: Math.max(glyph.height, label.implicitHeight)
            Row {
                anchors.centerIn: parent
                spacing: 4
                ControlsImpl.IconImage {
                    id: glyph
                    objectName: command.objectName + "_icon"
                    anchors.verticalCenter: parent.verticalCenter
                    width: 15
                    height: width
                    rotation: command.turn
                    mirror: command.reverse
                    source: Theme.iconUrl(command.symbol + ".svg")
                    sourceSize: Theme.iconSourceSize(15, 15)
                    color: command.foregroundColor
                }
                Text {
                    id: label
                    visible: !command.iconOnly
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(0, Math.min(implicitWidth, box.width - glyph.width - 4))
                    horizontalAlignment: Text.AlignHCenter
                    font: command.font
                    color: command.foregroundColor
                    text: command.text
                    fontSizeMode: Text.HorizontalFit
                    minimumPixelSize: 10
                    elide: Text.ElideRight
                }
            }
        }
    }
    component CompactButton: PanelButton {
        Layout.minimumWidth: 36
        Layout.preferredWidth: Math.min(68, Math.max(44, contentItem.implicitWidth + leftPadding + rightPadding))
        Layout.maximumWidth: 68
        Layout.alignment: Qt.AlignVCenter
    }
    component PathButton: PanelButton {
        implicitHeight: 25
        implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
    }
    component ShapeButton: PathButton {
        id: shapeButton
        required property string modelData
        readonly property int fromLane: root.segment?.start ?? 0
        readonly property int toLane: root.segment?.end ?? 0
        objectName: "visualSlideShape_" + modelData
        implicitHeight: root.compactPanel ? 29 : 31
        text: modelData
        Layout.fillWidth: true
        Layout.preferredWidth: 1
        Layout.minimumWidth: 0
        padding: 0
        selected: root.segment?.shape === modelData
        Accessible.name: qsTrId("visual.slide_shape") + " " + modelData
        Accessible.checkable: true
        Accessible.checked: selected
        tooltip: Accessible.name + "    " + fromLane + " → " + toLane
        onClicked: root.controller.setSlideShape(modelData)
        onHoveredChanged: if (hovered) shapePicker.activeButton = shapeButton
        onVisualFocusChanged: if (visualFocus) shapePicker.activeButton = shapeButton

        contentItem: Row {
            spacing: 2
            leftPadding: Math.max(0, (width - glyph.width - symbol.implicitWidth - spacing) / 2)
            VisualChartCanvas {
                id: glyph
                renderScale: Theme.uiScale
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(13, Math.min(23, shapeButton.availableWidth - symbol.implicitWidth - 6))
                height: width
                // The endpoints and arcs must match the actual disc, including V and Wi-Fi.
                readonly property var paths: shapeButton.modelData.length > 0 && shapeButton.fromLane && shapeButton.toLane
                    ? root.controller.slidePaths(Qt.rect(0, 0, 100, 100), shapeButton.fromLane,
                                                 shapeButton.modelData, shapeButton.toLane) : []
                readonly property color ink: shapeButton.selected || shapeButton.hovered
                    ? root.panelColors.text.active : root.panelColors.text.secondary
                onPathsChanged: requestPaint()
                onInkChanged: requestPaint()
                onPaint: {
                    const ctx = beginFrame()
                    // Fit the actual path, not the whole circle. A one-key arc should
                    // occupy as much of its thumbnail as a diametric stroke.
                    let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity
                    for (const path of paths) {
                        for (const point of path) {
                            x0 = Math.min(x0, point.x)
                            y0 = Math.min(y0, point.y)
                            x1 = Math.max(x1, point.x)
                            y1 = Math.max(y1, point.y)
                        }
                    }
                    const span = Math.max(x1 - x0, y1 - y0)
                    if (!(span > 0) || width <= 5 || height <= 5) return
                    const fit = (Math.min(width, height) - 5) / span
                    ctx.translate((width - (x0 + x1) * fit) / 2, (height - (y0 + y1) * fit) / 2)
                    ctx.scale(fit, fit)
                    ctx.lineJoin = "round"
                    ctx.lineCap = "round"
                    ctx.strokeStyle = ink
                    ctx.lineWidth = 1.45 / fit
                    ctx.fillStyle = ink
                    for (const path of paths) {
                        if (path.length < 2) continue
                        ctx.beginPath()
                        ctx.moveTo(path[0].x, path[0].y)
                        for (let j = 1; j < path.length; ++j)
                            ctx.lineTo(path[j].x, path[j].y)
                        ctx.stroke()
                        ctx.beginPath()
                        ctx.arc(path[0].x, path[0].y, 1.9 / fit, 0, Math.PI * 2)
                        ctx.fill()
                    }
                }
            }
            Text {
                id: symbol
                anchors.verticalCenter: parent.verticalCenter
                text: shapeButton.text
                font.family: Theme.uiFont
                font.pixelSize: Theme.secondaryFontSize
                font.weight: shapeButton.selected ? Font.Bold : Font.Medium
                color: shapeButton.foregroundColor
            }
        }
    }

    component LaneNode: AppComboBox {
        id: node
        required property int nodeIndex
        readonly property var parts: root.selected?.segments ?? []
        readonly property int segmentIndex: Math.max(0, nodeIndex === root.controller?.segmentIndex
            && nodeIndex < parts.length ? nodeIndex : nodeIndex - 1)
        readonly property var part: parts[segmentIndex]
        readonly property bool startKey: nodeIndex === segmentIndex
        readonly property int lane: part ? (startKey ? part.start : part.end) : 0
        readonly property bool oppositePair: ["s", "z", "w"].includes(part?.shape)
        function pair(key) {
            const other = oppositePair ? (key + 3) % 8 + 1 : (startKey ? part.end : part.start)
            return startKey ? [key, other] : [other, key]
        }
        readonly property var choices: part ? [1, 2, 3, 4, 5, 6, 7, 8].filter(key => {
            const ends = pair(key)
            return key === lane || root.controller.slideEndpointsAllowed(ends[0], ends[1], segmentIndex)
        }) : []
        readonly property int epoch: root.controller?.mapEpoch ?? -1
        readonly property int noteId: root.selected?.noteId ?? -1
        onEpochChanged: if (popup.visible) popup.close()
        onNoteIdChanged: if (popup.visible) popup.close()
        onSegmentIndexChanged: if (popup.visible) popup.close()
        objectName: "visualLaneNode_" + nodeIndex
        Accessible.name: qsTrId(startKey ? "visual.slide_start" : "visual.slide_end") + " " + lane
        compact: true
        implicitWidth: 24
        implicitHeight: 24
        leftPadding: 0
        rightPadding: 0
        indicator: null
        background: Rectangle {
            radius: Theme.compactControlRadius
            color: node.hovered || node.popup.visible ? root.panelColors.buttonState.hover : root.panelColors.background.elevated
            border.width: node.visualFocus || node.popup.visible ? 1.5 : 1 / node.Screen.devicePixelRatio
            border.color: node.visualFocus || node.popup.visible ? root.panelColors.accent.primary : root.panelColors.border.control
        }
        contentItem: Text {
            text: node.displayText
            color: root.panelColors.text.active
            font.family: Theme.uiFont
            font.pixelSize: Theme.compactFontSize
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        model: oppositePair ? choices.map(key => pair(key).join(" → ")) : choices
        currentIndex: choices.indexOf(lane)
        displayText: lane ? String(lane) : ""
        function applyLane(key) {
            if (part && key && key !== lane) {
                const ends = pair(key)
                root.controller.selectSegment(segmentIndex)
                root.controller.setSlideEndpoints(ends[0], ends[1])
            }
        }
        Connections {
            target: node.popup
            function onAboutToShow() { root.activeLanePicker = node }
            function onAboutToHide() { if (root.activeLanePicker === node) root.activeLanePicker = null }
        }
        delegate: ChromeRow {
            id: choice
            required property int index
            readonly property int key: node.choices[index] ?? 0
            readonly property var pair: node.part ? node.pair(key) : [0, 0]
            objectName: "visualLaneOption_" + node.nodeIndex + "_" + key
            width: ListView.view ? ListView.view.width : node.width
            height: 28
            highlighted: node.highlightedIndex === index
            stateColors: Theme.colors.popupState
            text: node.textAt(index)
            Accessible.name: text
            contentItem: RowLayout {
                spacing: 2
                Repeater {
                    model: node.oppositePair ? 3 : 1
                    delegate: Rectangle {
                        required property int index
                        readonly property bool activeKey: !node.oppositePair || index === (node.startKey ? 0 : 2)
                        implicitWidth: index === 1 ? 14 : 20
                        implicitHeight: 20
                        radius: Theme.compactControlRadius
                        color: activeKey && choice.highlighted ? root.actionFill : "transparent"
                        Text {
                            anchors.centerIn: parent
                            text: !node.oppositePair ? String(choice.key) : parent.index === 1 ? "→"
                                : String(choice.pair[parent.index / 2])
                            font.family: Theme.uiFont
                            font.pixelSize: parent.activeKey ? Theme.uiFontSize : Theme.secondaryFontSize
                            font.weight: parent.activeKey ? Font.DemiBold : Font.Normal
                            color: parent.activeKey ? choice.highlighted ? root.panelColors.text.onAccent : root.panelColors.text.active
                                : root.panelColors.text.secondary
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                ControlsImpl.IconImage {
                    Layout.preferredWidth: 13
                    Layout.preferredHeight: 13
                    visible: choice.index === node.currentIndex
                    source: Theme.iconUrl("check.svg")
                    sourceSize: Theme.iconSourceSize(13, 13)
                    color: root.panelColors.text.active
                }
            }
        }
        onActivated: i => applyLane(choices[i])
        // A paired entry like “7 → 3” must be picked by its end digit when
        // editing the last node. ComboBox's prefix search looks at the start.
        function laneDigit(event) {
            return !(event.modifiers & ~Qt.KeypadModifier)
                && event.key >= Qt.Key_1 && event.key <= Qt.Key_8 ? event.key - Qt.Key_0 : 0
        }
        Keys.onShortcutOverride: event => { if (laneDigit(event)) event.accepted = true }
        Keys.onPressed: event => {
            const key = laneDigit(event)
            if (!key) return
            event.accepted = true
            if (event.isAutoRepeat || !choices.includes(key)) return
            if (popup.visible) popup.close()
            applyLane(key)
        }
    }
    component NumberField: AppTextField {
        id: numberField
        required property string errorHint
        property bool validValue: acceptableInput && Number.isFinite(Number(text))
        property bool showError: false
        function explain() {
            forceActiveFocus()
            selectAll()
            showError = true
            explanation.open()
        }
        function checkEnter(event) {
            event.accepted = !validValue
            if (!validValue) explain()
        }
        Keys.onReturnPressed: event => checkEnter(event)
        Keys.onEnterPressed: event => checkEnter(event)
        onTextChanged: showError = false
        onActiveFocusChanged: if (!activeFocus) showError = false
        onShowErrorChanged: if (!showError) explanation.close()
        Accessible.description: showError ? errorHint : ""
        Tooltip {
            id: explanation
            text: numberField.errorHint
            delay: 0
        }
        Rectangle {
            anchors.fill: parent
            visible: numberField.showError
            radius: Theme.controlRadius
            color: "transparent"
            border.width: 2
            border.color: root.panelColors.danger.primary
        }
        topPadding: 2
        bottomPadding: 2
        font.pixelSize: Theme.secondaryFontSize
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        color: root.panelColors.text.active
        backgroundColor: root.panelColors.background.control
        outlined: true
    }
    component IntegerField: NumberField {
        id: integer
        required property string modelText
        property int maximum: 2147483647
        errorHint: maximum < 2147483647 ? root.tr1("visual.input_integer", maximum)
            : qsTrId("visual.input_positive")
        signal canceled()
        Keys.onEscapePressed: {
            resetValue()
            canceled()
            tracks.forceActiveFocus()
        }
        implicitHeight: 25
        leftPadding: 6
        rightPadding: 6
        Layout.preferredWidth: 56
        inputMethodHints: Qt.ImhDigitsOnly
        validator: IntValidator { bottom: 1; top: integer.maximum; locale: "C" }
        horizontalAlignment: TextInput.AlignHCenter
        text: modelText
        function resetValue() { text = Qt.binding(() => modelText) }
        onModelTextChanged: resetValue()
    }
    component RhythmField: NumberField {
        id: field
        property real modelValue
        property bool allowNegative: false
        property bool applyOnFinish: true
        property int draftEpoch: -1
        signal committed(real value)
        signal submitted()
        validValue: acceptableInput && Number.isFinite(Number(text)) && (allowNegative || Number(text) > 0)
        errorHint: allowNegative ? qsTrId("visual.input_offset") : qsTrId("visual.input_bpm")
        Keys.onEscapePressed: {
            resetValue()
            tools.leaveRhythm()
        }
        implicitHeight: 26
        leftPadding: 8
        rightPadding: 8
        Layout.preferredWidth: 72
        Layout.alignment: Qt.AlignVCenter
        enabled: root.canEdit
        onEnabledChanged: if (!enabled) resetValue()
        validator: DoubleValidator {
            locale: "C"
            bottom: field.allowNegative ? -Infinity : 0
            notation: DoubleValidator.StandardNotation
        }
        text: String(modelValue)
        function resetValue() {
            draftEpoch = -1
            text = Qt.binding(() => String(modelValue))
        }
        onAccepted: {
            if (applyOnFinish) tracks.forceActiveFocus()
            else if (validValue) submitted()
        }
        onActiveFocusChanged: if (!activeFocus && !validValue) resetValue()
        onTextEdited: draftEpoch = root.controller.mapEpoch
        onModelValueChanged: resetValue()
        onEditingFinished: {
            if (!applyOnFinish) return
            if (root.canEdit && draftEpoch === root.controller.mapEpoch && validValue)
                committed(Number(text))
            resetValue()
        }
    }

    SplitView {
        id: mainVerticalSplit
        objectName: "visualMainSplit"
        // When zoom leaves less room than the split allows, fit all three
        // panes and their hit targets instead of clipping the right edge.
        readonly property real requiredWidth: tracksPane.SplitView.minimumWidth
            + toolsPane.SplitView.minimumWidth + preview.SplitView.minimumWidth + 2 * Theme.splitDividerThickness
        readonly property real requiredHeight: columnsSplit.SplitView.minimumHeight
            + (root.codeOpen ? code.SplitView.minimumHeight + Theme.splitDividerThickness : 0)
        transformOrigin: Item.TopLeft
        scale: root.width > 0 && root.height > 0
            ? Math.min(1, root.width / requiredWidth, root.height / requiredHeight) : 1
        width: root.width / scale
        height: root.height / scale
        orientation: Qt.Vertical

        handle: SplitHandle {
            verticalDivider: false
        }

        SplitView {
            id: columnsSplit
            objectName: "visualColumnsSplit"
            orientation: Qt.Horizontal
            SplitView.fillWidth: true
            SplitView.fillHeight: true
            SplitView.minimumHeight: 240

            handle: SplitHandle {
                verticalDivider: true
            }

            // Left Column: Key Tracks Stage + Aligned PanelHeader with Live Musical Position
            Rectangle {
                id: tracksPane
                objectName: "visualTracksPane"
                SplitView.minimumWidth: 240
                SplitView.preferredWidth: Math.round(Math.max(280, Math.min(460, root.width * 0.34)))
                color: Theme.surfaceColor(Theme.colors.background.panel)
                clip: true

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0

                    PanelHeader {
                        id: tracksHeader
                        Layout.fillWidth: true
                        title: width < 284 ? qsTrId("visual.guide_grid") : qsTrId("visual.tracks")
                        sidebarTitle: true

                        Rectangle {
                            id: positionBadge
                            objectName: "visualPositionBadge"
                            visible: root.positionText.length > 0
                            readonly property real maxBadgeWidth: Math.max(68,
                                tracksHeader.width - tracksHeader.titleNaturalWidth - shortcutHelp.width - 32)
                            readonly property string fullLabel: root.controller?.playbackReadOnly
                                ? qsTrId("visual.playback_readonly") : root.describePosition(root.position)
                            readonly property string label: root.controller?.playbackReadOnly ? fullLabel : root.positionText
                            readonly property bool canJump: root.canEdit && !root.pasting && !root.choosingEnd
                            readonly property int arrowWidth: canJump ? 14 : 0
                            readonly property bool abbreviated: labelMetrics.advanceWidth + 14 + arrowWidth > maxBadgeWidth
                            width: Math.min(maxBadgeWidth, positionLabel.implicitWidth + 14 + arrowWidth)
                            activeFocusOnTab: canJump
                            Accessible.role: canJump ? Accessible.Button : Accessible.StaticText
                            Accessible.name: canJump ? fullLabel + " · " + qsTrId("visual.jump_rhythm") : fullLabel
                            Accessible.onPressAction: if (canJump) tools.showRhythm()
                            Keys.onPressed: event => {
                                if (canJump && [Qt.Key_Return, Qt.Key_Enter, Qt.Key_Space].includes(event.key)) {
                                    tools.showRhythm()
                                    event.accepted = true
                                }
                            }
                            TapHandler {
                                enabled: positionBadge.canJump
                                onTapped: tools.showRhythm()
                            }
                            TextMetrics {
                                id: labelMetrics
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.compactFontSize
                                text: positionBadge.label
                            }
                            HoverHandler {
                                id: positionHover
                                cursorShape: positionBadge.canJump ? Qt.PointingHandCursor : Qt.ArrowCursor
                            }
                            Tooltip {
                                visible: positionHover.hovered && (positionBadge.canJump || positionLabel.text !== positionBadge.fullLabel)
                                text: positionBadge.Accessible.name
                            }
                            height: 22
                            radius: Theme.compactControlRadius
                            color: Theme.overlayColor(Theme.colors.background.control, Theme.darkTheme ? 0.72 : 0.85)
                            border.width: 1 / positionBadge.Screen.devicePixelRatio
                            border.color: root.controller?.playbackReadOnly
                                ? Theme.colors.syntax.warning : canJump && (positionHover.hovered || activeFocus)
                                    ? root.selectionInk : Theme.colors.border.normal
                            ControlsImpl.IconImage {
                                visible: positionBadge.canJump
                                anchors.right: parent.right
                                anchors.rightMargin: 5
                                anchors.verticalCenter: parent.verticalCenter
                                width: 12
                                height: 12
                                color: positionLabel.color
                                source: Theme.iconUrl("chevron-down.svg")
                                sourceSize: Theme.iconSourceSize(width, height)
                            }
                            Text {
                                id: positionLabel
                                anchors.fill: parent
                                anchors.leftMargin: 7
                                anchors.rightMargin: 7 + positionBadge.arrowWidth
                                text: !positionBadge.abbreviated || !root.position ? positionBadge.label
                                    : root.controller?.playbackReadOnly ? qsTrId("editor.visual_chart.readonly")
                                    : root.formatBeat(root.position)
                                fontSizeMode: Text.HorizontalFit
                                minimumPixelSize: 9
                                color: root.controller?.playbackReadOnly
                                    ? Theme.colors.syntax.warning : Theme.colors.text.secondary
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.compactFontSize
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                        }
                        IconButton {
                            id: shortcutHelp
                            objectName: "visualShortcutHelp"
                            compact: true
                            implicitWidth: 22
                            implicitHeight: 22
                            glyph: "?"
                            tooltip: qsTrId("visual.guide_title") + " (?)"
                            active: root.shortcutsVisible
                            onClicked: root.showShortcuts()
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 1
                        color: Theme.separatorColor
                    }

                    VisualChartTracks {
                        id: tracks
                        branchPreviewId: root.branchPreviewId
                        endpointPreview: root.endpointPreview
                        invalidHeadDrop: root.movingSlideHead > 0 && !root.endpointPreview
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        controller: root.controller
                        timeline: root.timeline
                        pixelsPerSecond: 120 * root.zoom
                        iconSkinRevision: root.iconSkinRevision
                        transportEnd: root.transportEnd
                        fontFamily: Theme.uiFont
                        onZoomSteps: steps => root.zoom = Math.max(0.5, Math.min(5, (Math.round(root.zoom * 100) + 10 * steps) / 100))
                        subdivision: root.subdivision
                        ink: root.stageColors.text.primary
                        muted: root.stageColors.text.secondary
                        lineColor: root.stageColors.border.control
                        panelColor: root.stageColors.background.surface
                        accent: root.stageColors.accent.focus
                        ChartNavigationGesture { onNavigated: root.navigationGesture() }
                    }
                }
            }

            // Middle Column: Themed Inspector & Tool Panel
            Item {
                id: toolsPane
                objectName: "visualToolsPane"
                SplitView.minimumWidth: 264
                SplitView.preferredWidth: Math.round(Math.max(272, Math.min(320, root.width * 0.242)))
                SplitView.maximumWidth: 360
                clip: true

                Loader {
                    anchors.fill: parent
                    active: root.visible && !!root.backgroundSource && Theme.backgroundActive && Theme.blurMaterialsEnabled
                    sourceComponent: BackdropBlur {
                        sourceItem: root.backgroundSource
                        popup: null
                        cornerRadius: 0
                    }
                }
                Rectangle {
                    anchors.fill: parent
                    color: Theme.surfaceColor(Theme.colors.background.panel)
                }

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0

                    PanelHeader {
                        id: inspectorHeader
                        objectName: "visualInspectorTitle"
                        Layout.fillWidth: true
                        title: root.activeDragCount >= 0 ? root.tr1("visual.selection_count", root.activeDragCount)
                            : root.canEdit && root.selected && !root.showingBoxMode && !root.pasting
                                ? root.tr1("visual.next_note", root.noteName(root.controller.tool))
                                : qsTrId("visual.inspector")
                        sidebarTitle: true

                        AppSegmentedControl {
                            objectName: "visualInteractionMode"
                            fontPixelSize: Theme.secondaryFontSize
                            horizontalTextPadding: 7
                            width: Math.min(
                                Math.max(118, implicitWidth),
                                Math.max(96, inspectorHeader.width - Math.min(inspectorHeader.titleNaturalWidth, 108) - 24))
                            implicitHeight: 26
                            radius: Theme.compactControlRadius
                            tabs: [
                                {id: "place", label: qsTrId("visual.place_mode"), tooltip: qsTrId("visual.place_mode") + " (V)", objectName: "visualPlaceMode"},
                                {id: "box", label: qsTrId("visual.box_tool"), tooltip: qsTrId("visual.box_tool") + " (V)", objectName: "visualBoxMode"}
                            ]
                            selectedId: root.showingBoxMode ? "box" : "place"
                            activeBackground: root.actionFill
                            activeForeground: Theme.colors.text.onAccent
                            enabled: root.canEdit
                            onTabSelected: mode => root.controller.boxSelectionMode = mode === "box"
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 1
                        color: Theme.separatorColor
                    }

                    // Keep the tool choice within reach while inspecting a long slide.
                    RowLayout {
                        id: toolRow
                        Layout.fillWidth: true
                        Layout.leftMargin: root.panelInset
                        Layout.rightMargin: root.panelInset
                        Layout.topMargin: root.compactPanel ? 6 : 10
                        Layout.bottomMargin: root.compactPanel ? 6 : 10
                        spacing: 5
                        Repeater {
                            model: ["Tap", "Hold", "Slide", "Touch"]
                            delegate: PanelButton {
                                id: tool
                                required property int index
                                required property string modelData
                                objectName: "visualTool_" + modelData
                                enabled: root.canEdit
                                Layout.fillWidth: true
                                // Reserve the same space for Touch and Touch Hold to keep all hit targets fixed.
                                Layout.preferredWidth: index === 3 ? 74 : 56
                                Layout.minimumWidth: index === 3 ? 74 : 0
                                implicitHeight: root.compactPanel ? 50 : 56
                                padding: 0
                                selected: !root.showingBoxMode && (index === 3 ? root.touchTool
                                    : modelData.toLowerCase() === root.controller?.tool)
                                readonly property string kind: index === 3 && root.controller?.tool === "touch_hold"
                                    ? "touch_hold" : modelData.toLowerCase()
                                readonly property string label: root.noteName(kind)
                                readonly property bool placing: selected && enabled && !root.selected && !root.hasBox && !root.pasting
                                readonly property bool firework: placing && index === 3 && root.controller.defaultFirework
                                readonly property bool breakTrack: placing && index === 2 && root.controller.defaultSlideBreak
                                readonly property string modifiers: {
                                    if (!placing) return ""
                                    if (index === 3) return firework ? qsTrId("visual.firework") : ""
                                    const active = []
                                    if (root.controller.defaultBreak)
                                        active.push(index === 2 ? qsTrId("visual.slide_head_break") : qsTrId("visual.break"))
                                    if (root.controller.defaultEx)
                                        active.push(index === 2 ? qsTrId("visual.slide_head_ex") : qsTrId("visual.ex"))
                                    if (breakTrack) active.push(qsTrId("visual.slide_break"))
                                    return active.join("\n")
                                }
                                tooltip: (index === 3 ? qsTrId("visual.guide_toolkeys") : label) + " (" + (index + 1) + ")"
                                    + (modifiers ? "\n" + modifiers : "")
                                Accessible.name: label
                                Accessible.description: modifiers
                                Accessible.checkable: true
                                Accessible.checked: selected
                                onClicked: {
                                    Commands.selectTool(root.controller, index + 1)
                                    tracks.forceActiveFocus()
                                }
                                contentItem: Item {
                                    Image {
                                        objectName: "visualToolIcon_" + tool.modelData
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        y: root.compactPanel ? 5 : 8
                                        width: tool.modelData === "Hold" ? 16 : 22
                                        height: 22
                                        source: tracks.sprite(tool.placing ? tracks.placementIcon(tool.kind) : tool.kind)
                                        sourceSize: Theme.iconSourceSize(width, height)
                                        fillMode: tool.modelData === "Hold" ? Image.Stretch : Image.PreserveAspectFit
                                        opacity: !tool.enabled ? 0.5 : tool.selected || tool.hovered ? 1 : 0.9
                                    }
                                    Rectangle {
                                        objectName: "visualToolFirework_" + tool.modelData
                                        visible: tool.firework
                                        x: 5
                                        y: 5
                                        width: 13
                                        height: 13
                                        radius: 3
                                        color: "#ffdc87"
                                        border.color: "#896126"
                                        Text {
                                            anchors.centerIn: parent
                                            text: "F"
                                            color: "#302316"
                                            font.pixelSize: 10
                                            font.bold: true
                                        }
                                    }
                                    Image {
                                        objectName: "visualToolTrack_" + tool.modelData
                                        visible: tool.breakTrack
                                        width: Math.max(6, Math.min(10, (parent.width - 26) / 2 - 3))
                                        x: 3
                                        y: root.compactPanel ? 6 : 9
                                        height: 19
                                        source: visible ? tracks.sprite("track/slide_track_break") : ""
                                        fillMode: Image.TileVertically
                                        sourceSize: Theme.iconSourceSize(width, height)
                                        mipmap: true
                                    }
                                    Text {
                                        anchors.right: parent.right
                                        anchors.rightMargin: 5
                                        y: 3
                                        text: String(tool.index + 1)
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.captionFontSize
                                        color: tool.selected ? root.panelColors.text.active : root.panelColors.text.secondary
                                        opacity: tool.enabled ? 1 : 0.55
                                    }
                                    Text {
                                        anchors.horizontalCenter: parent.horizontalCenter
                                        anchors.bottom: parent.bottom
                                        anchors.bottomMargin: root.compactPanel ? 4 : 6
                                        color: tool.foregroundColor
                                        width: parent.width - 4
                                        horizontalAlignment: Text.AlignHCenter
                                        objectName: "visualToolLabel_" + tool.modelData
                                        text: tool.label
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.secondaryFontSize
                                        fontSizeMode: Text.HorizontalFit
                                        minimumPixelSize: 9
                                        elide: Text.ElideRight
                                        font.weight: tool.selected ? Font.DemiBold : Font.Normal
                                    }
                                }
                            }
                        }
                    }

                    HintText {
                        objectName: "visualFirstNoteHint"
                        visible: root.canEdit && !!root.controller?.emptyChart && !root.pasting
                            && !root.choosingEnd && !root.showingBoxMode && !root.blockedSource
                        Layout.leftMargin: root.panelInset
                        Layout.rightMargin: root.panelInset
                        Layout.bottomMargin: 6
                        text: root.touchTool ? qsTrId("visual.start_touch")
                            : root.controller?.tool === "hold" ? qsTrId("visual.start_hold")
                            : root.controller?.tool === "slide" ? qsTrId("visual.start_slide")
                            : qsTrId("visual.start_tap")
                        font.pixelSize: Theme.secondaryFontSize
                    }

                    // Pending operations stay visible even when the inspector is scrolled.
                    Rectangle {
                        id: placementNotice
                        objectName: "visualPlacementNotice"
                        visible: root.pasting || root.choosingEnd || !!root.blockedSource
                        Layout.fillWidth: true
                        Layout.leftMargin: root.panelInset
                        Layout.rightMargin: root.panelInset
                        Layout.bottomMargin: 9
                        implicitHeight: noticeContent.implicitHeight + 12
                        color: root.selectionFill
                        radius: Theme.controlRadius
                        border.color: root.blockedSource || tracks.pasteBlocked || tracks.pasteOverlaps
                            ? root.panelColors.syntax.warning : root.selectionInk

                        ColumnLayout {
                            id: noticeContent
                            x: 9
                            y: 6
                            width: parent.width - 18
                            spacing: 3
                            RowLayout {
                                Layout.fillWidth: true
                                PanelCaption {
                                    text: root.blockedSource ? qsTrId("visual.locked_beat")
                                        : root.pasting ? qsTrId("visual.paste_preview") + "  ×" + (tracks.pasteInfo.count ?? 0)
                                        : root.tr1("visual.select_endpoint", root.controller?.placementStartKey ?? 0)
                                }
                                CompactButton {
                                    objectName: "visualRevealBlocked"
                                    visible: !!root.blockedSource
                                    text: "</> simai"
                                    tooltip: qsTrId("visual.show_source")
                                    Accessible.name: tooltip
                                    onClicked: root.openBlockedSource()
                                }
                                CompactButton {
                                    objectName: "visualCancelPlacement"
                                    Layout.preferredWidth: implicitWidth + 2
                                    Layout.maximumWidth: 92
                                    text: root.blockedSource ? "×" : qsTrId("action.cancel")
                                    Accessible.name: root.blockedSource ? qsTrId("action.close") : text
                                    tooltip: Accessible.name + " (Esc)"
                                    onClicked: {
                                        if (root.blockedSource) root.blockedSource = null
                                        else root.controller.cancelPlacement()
                                        tracks.forceActiveFocus()
                                    }
                                }
                            }
                            HintText {
                                objectName: "visualPastePosition"
                                visible: root.pasting
                                text: root.tr1("visual.paste_target", root.pastePositionText)
                                color: root.panelColors.text.active
                                font.pixelSize: Theme.secondaryFontSize
                            }
                            HintText {
                                objectName: "visualPasteTime"
                                visible: root.pasting && !!tracks.pasteInfo.count
                                text: !visible ? "" : tracks.timeStamp(tracks.pasteInfo.second)
                                    + (tracks.pasteInfo.endSecond > tracks.pasteInfo.second + 0.0005
                                        ? " → " + tracks.timeStamp(tracks.pasteInfo.endSecond) : "")
                                color: root.panelColors.text.active
                            }
                            RowLayout {
                                visible: root.pasting
                                enabled: root.canEdit && !!tracks.pasteInfo.count
                                Layout.fillWidth: true
                                Layout.topMargin: 3
                                Layout.bottomMargin: 2
                                spacing: 4
                                Repeater {
                                    model: [1, -1]
                                    delegate: GlyphCommand {
                                        required property int modelData
                                        objectName: modelData > 0 ? "visualPasteLater" : "visualPasteEarlier"
                                        Layout.preferredWidth: 28
                                        symbol: modelData > 0 ? "arrow-up" : "arrow-down"
                                        iconOnly: true
                                        text: qsTrId(modelData > 0 ? "visual.nudge_later" : "visual.nudge_earlier")
                                        tooltip: text + (modelData > 0 ? " (↑)" : " (↓)")
                                        Accessible.name: text
                                        onClicked: {
                                            tracks.nudgePaste(modelData)
                                            tracks.forceActiveFocus()
                                        }
                                    }
                                }
                                GlyphCommand {
                                    objectName: "visualAlignPaste"
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    symbol: "locate-note"
                                    text: qsTrId("visual.align_paste")
                                    tooltip: text
                                    Accessible.name: text
                                    onClicked: tracks.alignPaste()
                                }
                                PanelButton {
                                    objectName: "visualConfirmPaste"
                                    enabled: !tracks.pasteBlocked
                                    Layout.minimumWidth: 48
                                    text: tracks.pasteOverlaps && !tracks.pasteBlocked
                                        ? qsTrId("visual.keep_overlap") : qsTrId("visual.box_paste")
                                    emphasized: true
                                    tooltip: text + " (Enter)"
                                    onClicked: {
                                        tracks.commitPaste()
                                        tracks.forceActiveFocus()
                                    }
                                }
                            }
                            HintText {
                                objectName: "visualPasteOverlapWarning"
                                visible: tracks.pasteOverlaps && !tracks.pasteBlocked
                                color: root.inkAgainst(root.panelColors.syntax.warning, root.selectionFill, 4.52)
                                font.pixelSize: Theme.secondaryFontSize
                                font.weight: Font.DemiBold
                                text: !visible ? "" : root.tr1("visual.overlap_count", tracks.pasteInfo.overlapCount)
                                    + " · " + (tracks.pasteInfo.overlapPad
                                        || root.tr1("visual.overlap_key", tracks.pasteInfo.overlapKey))
                            }
                            HintText {
                                color: root.panelColors.text.active
                                visible: root.pasting && tracks.pasteBlocked
                                text: visible ? root.tr1("visual.paste_blocked", tracks.timeStamp(tracks.pasteInfo.blockedSecond)) : ""
                            }
                        }
                    }

                    ColumnLayout {
                        id: selectionActions
                        readonly property bool single: !!root.selected && !root.hasBox
                        readonly property bool clipboardOnly: !single && !tracks.boxTool && !root.hasBox
                        readonly property bool showBoxActions: !single && !clipboardOnly
                        visible: !placementNotice.visible && (!clipboardOnly || !!root.controller?.canPaste)
                        Layout.fillWidth: true
                        Layout.leftMargin: root.panelInset
                        Layout.rightMargin: root.panelInset
                        Layout.bottomMargin: root.compactPanel ? 6 : 9
                        spacing: 5

                        RowLayout {
                            visible: selectionActions.showBoxActions
                            Layout.fillWidth: true
                            PanelCaption {
                                objectName: "visualSelectionSummary"
                                text: root.activeDragCount >= 0 ? qsTrId("visual.release_box")
                                    : root.hasBox ? root.tr1("visual.selection_count", root.controller.boxNotes.length)
                                    : qsTrId("visual.box_hint")
                            }
                            PathButton {
                                visible: root.hasBox
                                objectName: "visualClearBox"
                                enabled: root.canEdit
                                text: qsTrId("visual.deselect")
                                tooltip: text + " (Esc)"
                                onClicked: root.clearSelection()
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            PanelButton {
                                id: revealButton
                                objectName: "visualShowSource"
                                visible: selectionActions.single && !!root.selectedSource?.text
                                Layout.fillWidth: true
                                Layout.minimumWidth: 62
                                Layout.preferredWidth: 1
                                tooltip: qsTrId("visual.show_source") + "\n" + (root.selectedSource?.text ?? "")
                                Accessible.name: qsTrId("visual.show_source")
                                Accessible.description: root.selectedSource?.text ?? ""
                                onClicked: root.openSource()
                                contentItem: Item {
                                    Text {
                                        id: codeMark
                                        // Keep a short simai token whole before reserving space for the icon.
                                        visible: token.implicitWidth + implicitWidth + 5 <= parent.width
                                            || (parent.width >= 118 && token.implicitWidth > parent.width)
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: "</>"
                                        textFormat: Text.PlainText
                                        font.family: Theme.codeFont.family
                                        font.pixelSize: Theme.compactFontSize
                                        font.weight: Font.DemiBold
                                        color: root.panelColors.text.secondary
                                    }
                                    Text {
                                        id: token
                                        objectName: "visualSourceToken"
                                        anchors.left: parent.left
                                        anchors.leftMargin: codeMark.visible ? codeMark.width + 5 : 0
                                        anchors.right: parent.right
                                        anchors.verticalCenter: parent.verticalCenter
                                        font.family: Theme.codeFont.family
                                        font.pixelSize: Theme.compactFontSize
                                        color: revealButton.foregroundColor
                                        textFormat: Text.PlainText
                                        text: root.selectedSource?.text ?? ""
                                        elide: Text.ElideMiddle
                                    }
                                }
                            }
                            GlyphCommand {
                                id: viewEndpoint
                                objectName: "visualViewEndpoint"
                                // Only show a shortcut for a clipped sustain. If both ends are
                                // on the same side, reveal the nearer one first.
                                readonly property bool available: selectionActions.single && root.canEdit
                                    && !!root.selected?.editable && root.selected.endSecond > root.selected.second
                                    && tracks.height > tracks.header + 100
                                readonly property real headY: available ? tracks.yAt(root.selected.second) : 0
                                readonly property real tailY: available ? tracks.yAt(root.selected.endSecond) : 0
                                readonly property real margin: Math.max(10, tracks.headSize / 2 + 3)
                                readonly property bool toEnd: (tailY < tracks.header + margin && headY >= tracks.header + margin)
                                    || tailY > tracks.height - margin
                                visible: available && (tailY < tracks.header + margin || headY > tracks.height - margin)
                                enabled: !tracks.pointerEditing && !root.focusedDisc?.pointerEditing
                                symbol: (toEnd ? tailY : headY) < tracks.header + margin ? "arrow-up" : "arrow-down"
                                text: qsTrId(toEnd ? "visual.note_tail" : "visual.note_head")
                                tooltip: !available ? "" : root.tr1(toEnd ? "visual.view_tail" : "visual.view_head",
                                    tracks.timeStamp(toEnd ? root.selected.endSecond : root.selected.second))
                                Accessible.name: tooltip
                                Layout.preferredWidth: Math.max(50, Math.min(66, contentItem.implicitWidth + 8))
                                leftPadding: 4
                                rightPadding: 4
                                onClicked: {
                                    if (available) tracks.revealSpan(root.selected.second, root.selected.endSecond, toEnd)
                                }
                            }
                            Repeater {
                                model: ["copy", "cut", "paste", "delete"]
                                delegate: GlyphCommand {
                                    required property string modelData
                                    objectName: "visualBox_" + modelData
                                    symbol: modelData === "delete" ? "trash" : modelData === "copy" ? "copy" : "edit-" + modelData
                                    iconOnly: selectionActions.single
                                    visible: selectionActions.showBoxActions || (modelData === "paste" ? root.controller?.canPaste ?? false
                                        : selectionActions.single && !!root.selected?.editable && modelData !== "delete")
                                    enabled: modelData === "paste" ? root.canPasteNotes : root.canCopyNotes
                                    Layout.fillWidth: !selectionActions.single
                                    Layout.minimumWidth: 0
                                    // Leave room for the selected simai token, even at large UI scales.
                                    Layout.preferredWidth: selectionActions.clipboardOnly ? 76 : selectionActions.single ? 30 : 1
                                    leftPadding: 2
                                    rightPadding: 2
                                    text: modelData === "copy" ? qsTrId("visual.box_copy")
                                        : modelData === "cut" ? qsTrId("visual.box_cut")
                                        : modelData === "paste" ? qsTrId("visual.box_paste")
                                        : qsTrId("metadata.delete")
                                    tooltip: modelData === "delete" ? qsTrId("visual.delete") + " (Del)"
                                        : text + (Qt.platform.os === "osx" ? " (⌘" : " (Ctrl+")
                                          + (modelData === "copy" ? "C)" : modelData === "cut" ? "X)" : "V)")
                                          + (modelData !== "paste" && root.selected?.branchCount > 1
                                              ? "\n" + qsTrId("visual.copy_branch_scope") : "")
                                    Accessible.name: modelData === "delete" ? qsTrId("visual.delete") : text
                                    onClicked: {
                                        if (modelData === "paste") root.beginPaste()
                                        else if (modelData === "delete") root.controller.removeSelected()
                                        else root.controller.copyBox(modelData === "cut")
                                    }
                                }
                            }
                        }
                    }

                    ScrollView {
                        id: tools
                        objectName: "visualInspectorScroll"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                        property real rhythmOrigin: NaN
                        readonly property real maxScroll: Math.max(0, contentHeight - availableHeight)
                        function scrollTo(offset) {
                            contentItem.cancelFlick()
                            contentItem.contentY = Math.max(0, Math.min(maxScroll, offset))
                        }
                        function showRhythm() {
                            if (!positionBadge.canJump) return
                            if (!Number.isFinite(rhythmOrigin)) rhythmOrigin = contentItem.contentY
                            scrollTo(maxScroll)
                            pointBpm.forceActiveFocus()
                            pointBpm.selectAll()
                        }
                        function leaveRhythm() {
                            const previous = rhythmOrigin
                            rhythmOrigin = NaN
                            tracks.forceActiveFocus()
                            if (Number.isFinite(previous)) scrollTo(previous)
                        }
                        // Only follow focus inside the scrolling controls. The tool
                        // strip, track and simai drawer must not change this offset.
                        function revealFocus() {
                            const control = root.Window.window?.activeFocusItem
                            if (!control?.visible || !visible || availableHeight <= 0) return
                            let ancestor = control.parent
                            while (ancestor && ancestor !== toolsBody) ancestor = ancestor.parent
                            if (!ancestor) return
                            const top = control.mapToItem(toolsBody, 0, 0).y
                            const bottom = top + control.height
                            const current = contentItem.contentY
                            const next = top < current ? top - 4
                                : bottom > current + availableHeight ? bottom - availableHeight + 4 : current
                            if (next !== current)
                                contentItem.contentY = Math.max(0, Math.min(contentHeight - availableHeight, next))
                        }
                        onAvailableHeightChanged: Qt.callLater(revealFocus)
                        Connections {
                            target: root.Window.window
                            function onActiveFocusItemChanged() {
                                if (Number.isFinite(tools.rhythmOrigin)) {
                                    let item = root.Window.window?.activeFocusItem
                                    while (item && item !== rhythmSection) item = item.parent
                                    if (!item) tools.rhythmOrigin = NaN
                                }
                                Qt.callLater(tools.revealFocus)
                            }
                        }

                        ColumnLayout {
                            id: toolsBody
                            width: Math.max(0, tools.availableWidth - 2 * root.panelInset)
                            x: root.panelInset
                            spacing: 0

                            PanelSection {
                                rowSpacing: root.compactPanel ? 4 : 5
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 6
                                    PanelCaption {
                                        text: qsTrId("visual.subdivision")
                                    }
                                    IntegerField {
                                        id: divisionInput
                                        objectName: "visualSubdivisionInput"
                                        Accessible.name: qsTrId("visual.subdivision")
                                        modelText: String(root.subdivision)
                                        maximum: 384
                                        Layout.maximumWidth: 68
                                        function apply() {
                                            if (validValue) root.subdivision = Number(text)
                                            resetValue()
                                        }
                                        onAccepted: { apply(); tracks.forceActiveFocus() }
                                        onActiveFocusChanged: if (!activeFocus) apply()
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 3
                                    Repeater {
                                        model: [4, 8, 12, 16, 24, 32]
                                        delegate: PanelButton {
                                            required property int modelData
                                            objectName: "visualSubdivision_" + modelData
                                            implicitHeight: 24
                                            Layout.preferredWidth: 1
                                            Layout.fillWidth: true
                                            leftPadding: 0
                                            rightPadding: 0
                                            text: String(modelData)
                                            tooltip: qsTrId("visual.subdivision") + " " + text + " ([ / ])"
                                            selected: root.subdivision === modelData
                                            Accessible.checkable: true
                                            Accessible.checked: selected
                                            Accessible.name: qsTrId("visual.subdivision") + " " + text
                                            onClicked: root.subdivision = modelData
                                        }
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    LabeledSlider {
                                        id: zoomControl
                                        colorScheme: root.panelColors
                                        label: qsTrId("visual.zoom")
                                        labelWidth: 48
                                        objectName: "visualZoom"
                                        from: 50; to: 500; stepSize: 5
                                        value: root.zoom * 100
                                        onMoved: value => root.zoom = value / 100
                                    }
                                    IconButton {
                                        objectName: "visualResetZoom"
                                        compact: true
                                        glyph: "1:1"
                                        Layout.preferredWidth: 32
                                        Layout.preferredHeight: 22
                                        tooltip: qsTrId("visual.reset_zoom")
                                        enabled: Math.abs(root.zoom - 1) > 0.0001
                                        onClicked: {
                                            root.zoom = 1
                                            tracks.forceActiveFocus()
                                        }
                                    }
                                }
                            }

                            PanelSection {
                                id: propertiesSection
                                visible: !root.pasting && !root.hasBox && (!tracks.boxTool || !!root.selected)
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 3
                                    Image {
                                        visible: root.canEdit && !!root.selected?.editable && !root.slideProperties
                                            && !!root.selected?.icon
                                        Layout.preferredWidth: 16
                                        Layout.preferredHeight: 16
                                        Layout.rightMargin: 2
                                        source: visible ? tracks.sprite(root.selected.icon) : ""
                                        fillMode: Image.PreserveAspectFit
                                        mipmap: true
                                    }
                                    PanelCaption {
                                        id: propertyHeading
                                        objectName: "visualPropertyHeading"
                                        Layout.minimumWidth: 0
                                        Layout.preferredWidth: 1
                                        readonly property bool showBranch: (root.selected?.branchCount ?? 0) > 1 && !branchCounter.visible
                                        readonly property string fraction: (branchList.currentIndex + 1) + "/" + branchList.count
                                        TextMetrics {
                                            id: fullHeading
                                            font: propertyHeading.font
                                            text: qsTrId("visual.slide_properties") + " · " + root.tr1("visual.branch", propertyHeading.fraction)
                                        }
                                        TextMetrics {
                                            id: shortHeading
                                            font: propertyHeading.font
                                            text: qsTrId("visual.slide_properties") + " · " + propertyHeading.fraction
                                        }
                                        text: root.controller?.playbackReadOnly ? qsTrId("visual.playback_readonly")
                                            : root.selected && !root.selected.editable ? qsTrId("editor.visual_chart.readonly")
                                            : root.slideProperties && root.selected
                                                ? !showBranch ? qsTrId("visual.slide_properties")
                                                    : fullHeading.advanceWidth <= width ? fullHeading.text
                                                    : shortHeading.advanceWidth <= width ? shortHeading.text : "Slide · " + fraction
                                            : root.selected ? root.tr1("visual.selected_note", root.noteName(root.selected.kind))
                                                + " " + (root.selected.sensorId || root.selected.key)
                                            : qsTrId("visual.defaults")
                                        fontSizeMode: Text.HorizontalFit
                                        minimumPixelSize: 10
                                        elide: Text.ElideRight
                                        wrapMode: Text.NoWrap
                                    }
                                    PathButton {
                                        id: branchCounter
                                        objectName: "visualRevealBranch"
                                        visible: (root.selected?.branchCount ?? 0) > 2 && branches.overflow && root.canEdit
                                        selected: !branchList.currentInView
                                        leftPadding: 5
                                        rightPadding: 5
                                        font.family: Theme.codeFont.family
                                        font.pixelSize: Theme.compactFontSize
                                        implicitWidth: Math.ceil(counterMetrics.advanceWidth) + leftPadding + rightPadding
                                        TextMetrics {
                                            id: counterMetrics
                                            font: branchCounter.font
                                            readonly property string digits: String(Math.max(99, branchList.count))
                                            text: digits + "/" + digits
                                        }
                                        text: (branchList.currentIndex + 1) + "/" + branchList.count
                                        tooltip: qsTrId("visual.reveal_branch")
                                        Accessible.name: tooltip
                                        onClicked: branchList.revealCurrent()
                                    }
                                    PathButton {
                                        objectName: "visualAddBranch"
                                        leftPadding: 6
                                        rightPadding: 6
                                        visible: root.slideProperties && !!root.selected?.editable
                                        enabled: root.canEdit
                                        text: qsTrId("visual.add_branch")
                                        onClicked: root.controller.addBranch()
                                    }
                                    PathButton {
                                        objectName: "visualDeleteSlide"
                                        tooltip: qsTrId("visual.delete_slide")
                                        leftPadding: 6
                                        rightPadding: 6
                                        visible: root.slideProperties && !!root.selected?.editable
                                        enabled: root.canEdit
                                        text: root.selected?.branchCount > 1
                                            ? qsTrId("visual.delete_whole") : qsTrId("metadata.delete")
                                        Accessible.name: qsTrId("visual.delete_slide")
                                        onClicked: root.controller.removeSelectedSlideGroup()
                                    }
                                    PathButton {
                                        objectName: "visualRemoveNote"
                                        visible: !root.slideProperties && !!root.selected?.editable
                                        enabled: root.canEdit && !!root.selected?.editable
                                        destructive: enabled
                                        text: root.selected?.branchCount > 1 ? qsTrId("visual.remove_branch") : qsTrId("metadata.delete")
                                        tooltip: qsTrId("visual.delete")
                                        Accessible.name: qsTrId("visual.delete")
                                        onClicked: root.controller.removeSelected()
                                    }
                                    PanelButton {
                                        objectName: "visualDeselect"
                                        implicitHeight: 24
                                        Layout.preferredWidth: 24
                                        leftPadding: 0
                                        rightPadding: 0
                                        visible: root.canEdit && !!root.selected
                                        text: "×"
                                        Accessible.name: qsTrId("visual.deselect")
                                        tooltip: qsTrId("visual.deselect") + " (Esc)"
                                        onClicked: root.clearSelection()
                                    }
                                }

                                RowLayout {
                                    visible: root.touchTool && (!root.selected || root.touchProperties) && !root.slideProperties
                                    enabled: root.canEdit
                                    spacing: 4
                                    Layout.fillWidth: true
                                    Repeater {
                                        model: ["touch", "touch_hold"]
                                        delegate: PanelButton {
                                            required property string modelData
                                            implicitHeight: 25
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            text: modelData === "touch" ? "Touch" : "Touch Hold"
                                            objectName: "visualSubtool_" + modelData
                                            selected: root.controller?.tool === modelData
                                            onClicked: root.controller.tool = modelData
                                        }
                                    }
                                }

                                ColumnLayout {
                                    visible: root.slideProperties && ((!!root.selected?.editable && !!root.segment) || (root.selected?.branchCount ?? 0) > 1)
                                    enabled: root.canEdit
                                    Layout.fillWidth: true
                                    spacing: 4

                                    RowLayout {
                                        id: branches
                                        visible: (root.selected?.branchCount ?? 0) > 1
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        spacing: 3
                                        readonly property real chipWidth: Math.ceil(branchMetrics.advanceWidth) + 15
                                        readonly property bool overflow: branchList.count > 2
                                            && (chipWidth + spacing) * branchList.count > width - (removeBranch.visible ? removeBranch.implicitWidth + spacing : 0)
                                        TextMetrics {
                                            id: branchMetrics
                                            font.family: Theme.uiFont
                                            font.pixelSize: Theme.secondaryFontSize
                                            text: root.tr1("visual.branch", Math.max(1, branchList.count)) + " → 8"
                                        }
                                        IconButton {
                                            objectName: "visualPreviousBranches"
                                            visible: branches.overflow
                                            enabled: !branchList.atXBeginning
                                            Layout.preferredWidth: 23
                                            Layout.preferredHeight: 25
                                            compact: true
                                            iconSource: Theme.iconUrl("chevron-left.svg")
                                            tooltip: qsTrId("visual.branches_before")
                                            onClicked: branchList.shiftView(-branchList.pageSize)
                                        }
                                        ListView {
                                            id: branchList
                                            objectName: "visualBranchPicker"
                                            property BranchChip hoveredButton: null
                                            orientation: ListView.Horizontal
                                            boundsBehavior: Flickable.StopAtBounds
                                            clip: true
                                            spacing: 3
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            Layout.preferredHeight: 26
                                            Layout.preferredWidth: 1
                                            model: root.selected?.branchCount ?? 0
                                            snapMode: ListView.SnapToItem
                                            readonly property int pageSize: !branches.overflow ? Math.max(1, count)
                                                : Math.max(2, Math.floor((width + spacing) / (branches.chipWidth + spacing)))
                                            readonly property real cellWidth: {
                                                const fitted = Math.max(1, (width - (pageSize - 1) * spacing) / pageSize)
                                                return branches.overflow ? fitted : Math.min(fitted, branches.chipWidth)
                                            }
                                            readonly property bool currentInView: !!currentItem
                                                && currentItem.x >= contentX - 0.5
                                                && currentItem.x + currentItem.width <= contentX + width + 0.5
                                            function shiftView(steps) {
                                                if (!branches.overflow || !count) return
                                                cancelFlick()
                                                const first = Math.round((contentX - originX) / (cellWidth + spacing))
                                                const target = Math.max(0, Math.min(count - pageSize, first + steps))
                                                positionViewAtIndex(target, ListView.Beginning)
                                            }
                                            // A mouse wheel scrolls one branch per notch. Native horizontal
                                            // gestures still go to ListView and finish on a whole chip.
                                            WheelHandler {
                                                enabled: branches.overflow
                                                target: null
                                                acceptedDevices: PointerDevice.Mouse
                                                orientation: Qt.Vertical
                                                property real remainder: 0
                                                onActiveChanged: if (!active) remainder = 0
                                                onWheel: event => {
                                                    const delta = event.angleDelta.y
                                                    if (!delta || event.pixelDelta.x || event.angleDelta.x) {
                                                        event.accepted = false
                                                        return
                                                    }
                                                    remainder += delta
                                                    const steps = Math.trunc(remainder / 120)
                                                    if (steps) {
                                                        remainder -= steps * 120
                                                        branchList.shiftView(-steps)
                                                    }
                                                    event.accepted = true
                                                }
                                            }
                                            onWidthChanged: Qt.callLater(revealCurrent)
                                            currentIndex: root.selected ? root.selected.noteId - root.selected.groupFirst : -1
                                            onCountChanged: Qt.callLater(revealCurrent)
                                            onCurrentIndexChanged: Qt.callLater(revealCurrent)
                                            function revealCurrent() {
                                                if (currentIndex >= 0 && currentIndex < count) {
                                                    cancelFlick()
                                                    positionViewAtIndex(currentIndex, ListView.Contain)
                                                }
                                            }
                                            component BranchChip: PathButton {
                                                id: branchButton
                                                required property int index
                                                width: branchList.cellWidth
                                                leftPadding: 3
                                                rightPadding: 3
                                                objectName: "visualBranch_" + index
                                                readonly property var branch: root.controller?.notes.find(n =>
                                                    n.noteId === (root.selected?.groupFirst ?? -1) + index)
                                                readonly property string endpoint: branch?.endKey ? " → " + branch.endKey : ""
                                                readonly property string fullLabel: root.tr1("visual.branch", index + 1) + endpoint
                                                text: branchList.cellWidth + 6 < branches.chipWidth
                                                    ? "#" + (index + 1) + endpoint : fullLabel
                                                tooltip: fullLabel + (branch?.durationLabel ? "\n" + branch.durationLabel : "")
                                                Accessible.name: fullLabel
                                                selected: branchList.currentIndex === index
                                                Accessible.checkable: true
                                                Accessible.checked: selected
                                                onHoveredChanged: if (hovered) branchList.hoveredButton = branchButton
                                                onClicked: if (branch) root.controller.selectBranch(branch.noteId)
                                            }
                                            delegate: BranchChip {}
                                            ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                                        }
                                        IconButton {
                                            objectName: "visualNextBranches"
                                            visible: branches.overflow
                                            enabled: !branchList.atXEnd
                                            Layout.preferredWidth: 23
                                            Layout.preferredHeight: 25
                                            compact: true
                                            iconSource: Theme.iconUrl("chevron-right.svg")
                                            tooltip: qsTrId("visual.branches_after")
                                            onClicked: branchList.shiftView(branchList.pageSize)
                                        }
                                        PathButton {
                                            id: removeBranch
                                            objectName: "visualRemoveBranch"
                                            visible: !!root.selected?.editable
                                            enabled: !branches.overflow || branchList.currentInView
                                            text: qsTrId("visual.delete_this_branch")
                                            Accessible.name: qsTrId("visual.remove_branch") + " " + (branchList.currentIndex + 1)
                                            tooltip: Accessible.name + " (Delete)"
                                            onClicked: root.controller.removeSelected()
                                        }
                                    }

                                    Flickable {
                                        id: pathBar
                                        objectName: "visualSlidePathBar"
                                        visible: !!root.selected?.editable && !!root.segment
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: 0
                                        Layout.preferredWidth: 1
                                        Layout.preferredHeight: pathNodes.implicitHeight + (contentWidth > width ? 6 : 0)
                                        contentWidth: pathNodes.implicitWidth
                                        contentHeight: height
                                        clip: true
                                        flickableDirection: Flickable.HorizontalFlick
                                        boundsBehavior: Flickable.StopAtBounds
                                        readonly property int selectedSegment: root.controller?.segmentIndex ?? -1
                                        onSelectedSegmentChanged: Qt.callLater(revealSegment)
                                        readonly property int segmentCount: root.selected?.segments.length ?? 0
                                        // Keep the common one- and two-leg controls after first use.
                                        // A long chain should not leave all of its pickers alive.
                                        property int retainedNodes: 0
                                        onSegmentCountChanged: {
                                            if (segmentCount > 0 || retainedNodes > 0) retainedNodes = Math.max(2, segmentCount)
                                            if (segmentCount <= 1) {
                                                wheelScroll.stop()
                                                cancelFlick()
                                                contentX = 0
                                            }
                                        }
                                        onContentWidthChanged: Qt.callLater(revealSegment)
                                        function revealSegment() {
                                            const item = pathLegs.itemAt(selectedSegment)
                                            if (!visible || !item || width <= 0) return
                                            wheelScroll.stop()
                                            if (contentWidth <= width) {
                                                contentX = 0
                                                return
                                            }
                                            const left = Math.max(0, item.x - headNode.width)
                                            if (left < contentX) contentX = left
                                            else if (item.x + item.width > contentX + width)
                                                contentX = Math.max(0, item.x + item.width - width)
                                        }
                                        Row {
                                            id: pathNodes
                                            LaneNode { id: headNode; nodeIndex: 0 }
                                            Repeater {
                                                id: pathLegs
                                                model: pathBar.retainedNodes
                                                delegate: Row {
                                                    id: leg
                                                    required property int index
                                                    visible: index < pathBar.segmentCount
                                                    PanelButton {
                                                        id: link
                                                        objectName: "visualSegment_" + leg.index
                                                        text: root.selected?.segments[leg.index]?.shape ?? ""
                                                        Accessible.name: root.tr1("visual.segment", leg.index + 1) + " " + text
                                                        tooltip: Accessible.name
                                                        selected: pathBar.selectedSegment === leg.index
                                                        readonly property color ink: selected || hovered || visualFocus
                                                            ? root.panelColors.accent.primary : root.panelColors.text.secondary
                                                        width: 34
                                                        implicitHeight: headNode.height
                                                        height: headNode.height
                                                        padding: 0
                                                        background: Item {}
                                                        contentItem: Item {
                                                            Rectangle {
                                                                anchors.centerIn: parent
                                                                width: parent.width
                                                                height: 1.5
                                                                color: link.ink
                                                            }
                                                            Rectangle {
                                                                anchors.centerIn: parent
                                                                width: Math.max(20, shapeLabel.implicitWidth + 8)
                                                                height: Math.max(18, shapeLabel.implicitHeight + 2)
                                                                radius: 3
                                                                color: link.selected ? root.actionFill : link.hovered
                                                                    ? root.panelColors.buttonState.hover : root.panelColors.background.elevated
                                                                border.width: link.selected ? 0 : 1 / link.Screen.devicePixelRatio
                                                                border.color: link.visualFocus ? root.selectionInk : root.panelColors.border.control
                                                                Text {
                                                                    id: shapeLabel
                                                                    anchors.centerIn: parent
                                                                    text: link.text === "-" ? "−" : link.text
                                                                    color: link.selected ? root.panelColors.text.onAccent : root.panelColors.text.active
                                                                    font.family: Theme.uiFont
                                                                    font.pixelSize: Theme.secondaryFontSize
                                                                    font.weight: Font.DemiBold
                                                                }
                                                            }
                                                        }
                                                        onClicked: root.controller.selectSegment(leg.index)
                                                    }
                                                    LaneNode { nodeIndex: leg.index + 1 }
                                                }
                                            }
                                        }
                                        NumberAnimation {
                                            id: wheelScroll
                                            target: pathBar
                                            property: "contentX"
                                            duration: 120
                                            easing.type: Easing.OutCubic
                                        }
                                        onDragStarted: wheelScroll.stop()
                                        MouseArea {
                                            parent: pathBar
                                            anchors.fill: parent
                                            acceptedButtons: Qt.NoButton
                                            onWheel: event => {
                                                const pixels = event.pixelDelta.x || event.pixelDelta.y
                                                const delta = pixels || (event.angleDelta.x || event.angleDelta.y) / 120 * headNode.width
                                                const from = !pixels && wheelScroll.running ? wheelScroll.to : pathBar.contentX
                                                const next = Math.max(0, Math.min(pathBar.contentWidth - pathBar.width, from - delta))
                                                event.accepted = next !== from
                                                if (!event.accepted) return
                                                wheelScroll.stop()
                                                if (pixels) pathBar.contentX = next
                                                else {
                                                    wheelScroll.from = pathBar.contentX
                                                    wheelScroll.to = next
                                                    wheelScroll.start()
                                                }
                                            }
                                        }
                                        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                                    }

                                    RowLayout {
                                        visible: pathBar.visible
                                        Layout.fillWidth: true
                                        spacing: 4
                                        PathButton {
                                            objectName: "visualExtendChain"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            text: qsTrId("visual.extend")
                                            enabled: root.selected?.kind !== "wifi"
                                            onClicked: root.controller.extendChain()
                                        }
                                        PathButton {
                                            objectName: "visualShortenChain"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            text: qsTrId("visual.shorten")
                                            enabled: (root.selected?.segments.length ?? 0) > 1
                                            onClicked: root.controller.shortenChain()
                                        }
                                    }

                                    GridLayout {
                                        id: shapePicker
                                        property Item activeButton: null
                                        readonly property string preview: activeButton?.enabled && activeButton.visible
                                            && (activeButton.hovered || activeButton.visualFocus) && !activeButton.selected
                                            ? activeButton.text : ""
                                        // The legal shape set is small and bounded. Reuse its canvases
                                        // across selections, with only valid entries visible and enabled.
                                        property int capacity: 0
                                        onAllowedChanged: if (allowed.length > capacity) capacity = allowed.length
                                        readonly property var allowed: !root.segment || !root.selected?.editable ? [] :
                                            ["-", "^", "<", ">", "p", "q", "pp", "qq", "s", "z", "v", "w",
                                             "V1", "V2", "V3", "V4", "V5", "V6", "V7", "V8"].filter(shape =>
                                                (shape !== "w" || root.selected.segments.length === 1)
                                                && root.controller.slideShapeAllowed(root.segment.start, shape, root.segment.end))
                                        visible: allowed.length > 0
                                        readonly property int maxColumns: Math.min(6, Math.max(1, Math.floor((toolsPane.width - 2 * root.panelInset + columnSpacing) / 40)))
                                        columns: Math.max(1, Math.ceil(allowed.length / Math.max(1, Math.ceil(allowed.length / maxColumns))))
                                        uniformCellWidths: true
                                        Layout.fillWidth: true
                                        rowSpacing: 4
                                        columnSpacing: 4
                                        Repeater {
                                            model: shapePicker.capacity
                                            delegate: ShapeButton {
                                                required property int index
                                                modelData: shapePicker.allowed[index] ?? ""
                                                visible: !!modelData
                                                enabled: visible
                                            }
                                        }
                                    }
                                }

                                HintText {
                                    objectName: "visualToolHint"
                                    visible: !placementNotice.visible && root.canEdit && !root.showingBoxMode
                                        && (root.selected ? !root.selected.editable : root.touchTool)
                                    text: root.selected ? qsTrId("visual.readonly_hint") : qsTrId("visual.touch_hint")
                                }

                                ColumnLayout {
                                    id: fractionEditor
                                    spacing: 3
                                    readonly property bool sustain: root.selected ? ["hold", "touch_hold"].includes(root.selected.kind)
                                        : ["hold", "touch_hold"].includes(root.controller?.tool)
                                    visible: (root.slideProperties || sustain) && pair.length === 2 && (!root.selected || root.selected.editable)
                                    enabled: root.canEdit && (!root.selected || root.selected.editable)
                                    Layout.fillWidth: true
                                    readonly property var pair: {
                                        const selected = root.selected
                                        const raw = root.slideProperties ? (selected?.slideDuration ?? root.controller?.slidePreset)
                                            : (selected?.holdFraction ?? root.controller?.durationPreset)
                                        const fraction = (raw ?? "").replace(/[\[\]]/g, "")
                                        if (/^\d+:\d+$/.test(fraction)) return fraction.split(":")
                                        if (!selected) return [root.subdivision, 1]
                                        const label = (selected.durationLabel ?? "").replace(/^≈/, "")
                                        return /^\d+:\d+$/.test(label) ? label.split(":") : []
                                    }
                                    property int draftEpoch: -1
                                    property int draftNote: -1
                                    property string draftTool: ""
                                    function cancelDraft() {
                                        draftEpoch = -1
                                        denField.resetValue()
                                        numField.resetValue()
                                    }
                                    function markEdited() {
                                        draftEpoch = root.controller.mapEpoch
                                        draftNote = root.controller.selectedNote
                                        draftTool = root.controller.tool
                                    }
                                    function submit() {
                                        if (!denField.validValue) { denField.explain(); return }
                                        if (!numField.validValue) { numField.explain(); return }
                                        apply()
                                        tracks.forceActiveFocus()
                                    }
                                    function apply() {
                                        const valid = enabled && visible && draftEpoch === root.controller?.mapEpoch
                                            && draftNote === root.controller.selectedNote && draftTool === root.controller.tool
                                            && denField.validValue && numField.validValue
                                        draftEpoch = -1
                                        if (valid) {
                                            if (root.slideProperties) root.controller.setSlideDuration(Number(denField.text), Number(numField.text))
                                            else root.controller.setSustainDuration(Number(denField.text), Number(numField.text))
                                        }
                                        denField.resetValue()
                                        numField.resetValue()
                                    }
                                    FocusScope {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: fractionFields.implicitHeight
                                        onActiveFocusChanged: if (!activeFocus && fractionEditor.draftEpoch >= 0) fractionEditor.apply()
                                        RowLayout {
                                            id: fractionFields
                                            anchors.fill: parent
                                            spacing: 4
                                            Caption {
                                                text: qsTrId("visual.duration")
                                                Layout.fillWidth: false
                                                Layout.rightMargin: 4
                                                font.weight: Font.Normal
                                            }
                                            IntegerField {
                                                id: denField
                                                objectName: "visualDurationDen"
                                                Accessible.name: qsTrId("visual.duration_den")
                                                modelText: String(fractionEditor.pair[0] ?? "")
                                                onCanceled: fractionEditor.cancelDraft()
                                                maximum: 384
                                                onTextEdited: fractionEditor.markEdited()
                                                onAccepted: fractionEditor.submit()
                                            }
                                            PanelCaption { Layout.fillWidth: false; text: ":" }
                                            IntegerField {
                                                id: numField
                                                objectName: "visualDurationNum"
                                                Accessible.name: qsTrId("visual.duration_num")
                                                modelText: String(fractionEditor.pair[1] ?? "")
                                                onCanceled: fractionEditor.cancelDraft()
                                                onTextEdited: fractionEditor.markEdited()
                                                onAccepted: fractionEditor.submit()
                                            }
                                        }
                                    }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 3
                                        Repeater {
                                            model: ["8:1", "16:3", "4:1", "2:1"]
                                            delegate: PathButton {
                                                required property string modelData
                                                objectName: (root.slideProperties ? "visualSlideDuration_" : "visualSustainDuration_") + modelData
                                                Layout.fillWidth: true
                                                Layout.preferredWidth: 1
                                                leftPadding: 0
                                                rightPadding: 0
                                                text: modelData
                                                selected: {
                                                    const [den, num] = modelData.split(":").map(Number)
                                                    return !!fractionEditor.pair[0] && Number(fractionEditor.pair[1]) * den
                                                        === Number(fractionEditor.pair[0]) * num
                                                }
                                                onClicked: {
                                                    const [den, num] = modelData.split(":").map(Number)
                                                    if (root.slideProperties) root.controller.setSlideDuration(den, num)
                                                    else root.controller.setSustainDuration(den, num)
                                                }
                                            }
                                        }
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    visible: !root.selected || root.selected.editable
                                    enabled: root.canEdit
                                    spacing: 4
                                    Repeater {
                                        model: ["b", "x", "trackBreak", "f"]
                                        delegate: PathButton {
                                            id: modifier
                                            required property string modelData
                                            objectName: "visualModifier_" + modelData
                                            visible: modelData === "f" ? root.touchProperties
                                                : !root.touchProperties && (modelData !== "trackBreak" || root.slideProperties)
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            Layout.preferredWidth: Math.ceil(modifierLabel.implicitWidth) + 12
                                            leftPadding: 4
                                            rightPadding: 4
                                            selected: checked
                                            checked: {
                                                const note = root.selected
                                                if (modelData === "b")
                                                    return (root.slideProperties ? note?.headBreak : note?.isBreak)
                                                        ?? root.controller?.defaultBreak ?? false
                                                if (modelData === "x") return note?.isEx ?? root.controller?.defaultEx ?? false
                                                if (modelData === "f") return note?.firework ?? root.controller?.defaultFirework ?? false
                                                return note?.slideBreak ?? root.controller?.defaultSlideBreak ?? false
                                            }
                                            text: {
                                                if (modelData === "b") return root.slideProperties ? qsTrId("visual.slide_head_break") : qsTrId("visual.break")
                                                if (modelData === "x") return root.slideProperties ? qsTrId("visual.slide_head_ex") : qsTrId("visual.ex")
                                                return modelData === "f" ? qsTrId("visual.firework") : qsTrId("visual.slide_break")
                                            }
                                            Accessible.role: Accessible.CheckBox
                                            Accessible.checked: selected
                                            contentItem: Text {
                                                id: modifierLabel
                                                text: modifier.text
                                                font.family: Theme.uiFont
                                                font.pixelSize: root.slideProperties ? Theme.compactFontSize : Theme.secondaryFontSize
                                                font.weight: modifier.selected ? Font.DemiBold : Font.Normal
                                                fontSizeMode: Text.HorizontalFit
                                                minimumPixelSize: 9
                                                elide: Text.ElideRight
                                                horizontalAlignment: Text.AlignHCenter
                                                verticalAlignment: Text.AlignVCenter
                                                color: modifier.foregroundColor
                                            }
                                            onClicked: root.controller.toggleModifier(modelData)
                                        }
                                    }
                                }
                            }

                            PanelSection {
                                objectName: "visualTransformSection"
                                visible: !root.pasting && (root.hasBox || !!root.selected?.editable)
                                PanelCaption {
                                    visible: !foldTransform.visible
                                    text: qsTrId("visual.transform")
                                }
                                AbstractButton {
                                    id: foldTransform
                                    objectName: "visualFoldTransform"
                                    Layout.fillWidth: true
                                    visible: toolsPane.height < 660
                                    implicitHeight: 22
                                    checkable: true
                                    text: qsTrId("visual.transform")
                                    Accessible.name: text
                                    contentItem: PanelCaption {
                                        text: foldTransform.text
                                        verticalAlignment: Text.AlignVCenter
                                        color: foldTransform.hovered || foldTransform.visualFocus
                                            ? root.selectionInk : root.panelColors.text.heading
                                        ControlsImpl.IconImage {
                                            anchors.right: parent.right
                                            anchors.verticalCenter: parent.verticalCenter
                                            width: 14
                                            height: width
                                            color: parent.color
                                            rotation: foldTransform.checked ? -90 : 0
                                            source: Theme.iconUrl("chevron-down.svg")
                                            sourceSize: Theme.iconSourceSize(width, height)
                                        }
                                    }
                                }
                                GridLayout {
                                    visible: !foldTransform.visible || !foldTransform.checked
                                    columns: 2
                                    rowSpacing: 3
                                    columnSpacing: 4
                                    uniformCellWidths: true
                                    Layout.fillWidth: true
                                    Repeater {
                                        model: ["mirror_lr", "mirror_ud", "rotate_cw_45", "rotate_ccw_45"]
                                        delegate: GlyphCommand {
                                            required property string modelData
                                            symbol: modelData.startsWith("mirror_") ? "mirror-axis" : "rotate-step"
                                            turn: modelData === "mirror_ud" ? 90 : 0
                                            reverse: modelData === "rotate_ccw_45"
                                            tooltip: text
                                            implicitHeight: 25
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            font.pixelSize: Theme.compactFontSize
                                            leftPadding: 2
                                            rightPadding: 2
                                            objectName: "visualTransform_" + modelData
                                            enabled: root.canEdit && (root.hasBox || !!root.selected?.editable)
                                            text: qsTrId((modelData.startsWith("mirror_") ? "visual." : "action.transform.") + modelData)
                                            onClicked: root.controller.transformSelected(modelData)
                                        }
                                    }
                                }
                            }

                            PanelSection {
                                id: rhythmSection
                                visible: !root.pasting
                                PanelCaption { text: qsTrId("visual.rhythm") }
                                GridLayout {
                                    columns: 2
                                    uniformCellWidths: true
                                    columnSpacing: 8
                                    rowSpacing: 4
                                    Layout.fillWidth: true
                                    Caption { text: qsTrId("visual.start_bpm"); font.weight: Font.Normal }
                                    Caption { text: qsTrId("visual.first"); font.weight: Font.Normal }
                                    RhythmField {
                                        objectName: "visualStartBpm"
                                        modelValue: root.controller?.initialBpm ?? 120
                                        Accessible.name: qsTrId("visual.start_bpm")
                                        onCommitted: v => root.controller.setStartBpm(v)
                                    }
                                    RhythmField {
                                        objectName: "visualFirst"
                                        modelValue: root.controller?.firstSeconds ?? 0
                                        allowNegative: true
                                        Accessible.name: qsTrId("visual.first")
                                        onCommitted: v => root.controller.setOffset(v)
                                    }
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    Caption {
                                        text: qsTrId("visual.point_bpm")
                                        font.weight: Font.Normal
                                        Layout.fillWidth: false
                                        Layout.rightMargin: 2
                                    }
                                    RhythmField {
                                        id: pointBpm
                                        objectName: "visualPointBpm"
                                        modelValue: root.playheadPosition?.bpm ?? root.controller?.initialBpm ?? 120
                                        applyOnFinish: false
                                        Accessible.name: qsTrId("visual.point_bpm")
                                        readonly property real targetSecond: root.controller?.playheadSecond ?? 0
                                        onTargetSecondChanged: if (draftEpoch >= 0) resetValue()
                                        onSubmitted: if (applyBpm.enabled) applyBpm.click()
                                    }
                                    CompactButton {
                                        id: applyBpm
                                        objectName: "visualApplyBpm"
                                        implicitHeight: 26
                                        emphasized: enabled
                                        text: qsTrId("visual.set_short")
                                        Accessible.name: qsTrId("visual.set_bpm")
                                        enabled: root.canEdit && pointBpm.validValue
                                            && (pointBpm.draftEpoch < 0 || pointBpm.draftEpoch === root.controller.mapEpoch)
                                        onClicked: {
                                            root.controller.setPointBpm(Number(pointBpm.text))
                                            pointBpm.resetValue()
                                            tracks.forceActiveFocus()
                                        }
                                    }
                                    CompactButton {
                                        objectName: "visualDeleteBpm"
                                        implicitHeight: 26
                                        destructive: enabled
                                        text: qsTrId("metadata.delete")
                                        Accessible.name: qsTrId("visual.remove_bpm")
                                        enabled: root.canEdit && root.controller.tempos.some(t => !t.initial
                                            && Math.abs(t.second - root.controller.playheadSecond) < 1e-7)
                                        onClicked: root.controller.removePointBpm()
                                    }
                                }
                            }


                        }
                    }
                    // Reserve space only when the full viewport is too short.
                    // Keeping the cue outside the Flickable leaves every control clickable.
                    PanelButton {
                        objectName: "visualInspectorMore"
                        readonly property real room: toolsPane.height - tools.y
                        readonly property bool atBottom: tools.contentItem.contentY >= tools.maxScroll - 1
                        visible: room > 88 && tools.contentHeight > room + 1
                        Layout.fillWidth: true
                        Layout.leftMargin: root.panelInset
                        Layout.rightMargin: root.panelInset
                        Layout.bottomMargin: 3
                        implicitHeight: 22
                        text: atBottom ? qsTrId("visual.scroll_top") : qsTrId("visual.more_below")
                        onClicked: tools.scrollTo(atBottom ? 0 : tools.contentItem.contentY + tools.availableHeight * 0.85)
                    }
                }
            }

            // Right Column: Live Preview Disc Host
            Item {
                id: preview
                SplitView.fillWidth: true
                SplitView.minimumWidth: 240
                clip: true
            }
        }

        // Bottom Resizable Drawer: Live simai Source Editor Host
        FocusScope {
            id: code
            objectName: "visualCodeHost"
            visible: root.codeOpen
            SplitView.fillWidth: true
            // Leave readable source lines under the difficulty fields and search bar.
            SplitView.minimumHeight: Math.max(120, Math.ceil(root.codeControlsHeight) + 52)
            SplitView.preferredHeight: Math.round(Math.max(120, Math.min(270, mainVerticalSplit.height * 0.36, mainVerticalSplit.height - 390)))
            SplitView.maximumHeight: Math.round(Math.max(code.SplitView.minimumHeight, mainVerticalSplit.height * 0.65))
            clip: true
        }
    }
}
