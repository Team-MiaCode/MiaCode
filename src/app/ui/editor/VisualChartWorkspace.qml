pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import MiaCode.UI

FocusScope {
    id: root
    objectName: "visualChartWorkspace"
    required property var controller
    required property var timeline
    signal navigationGesture()
    readonly property alias previewHost: preview
    readonly property alias codeHost: code
    readonly property bool canEdit: !!controller?.mapReady && !controller.playbackReadOnly
    property bool codeOpen: false
    property real zoom: 1
    property string iconSkinRevision: ""
    property real transportEnd: 0
    property int subdivision: 4
    property Item backgroundSource
    readonly property var panelColors: Theme.colors
    readonly property var stageColors: Theme.darkTheme ? Theme.colors : Theme.themeCatalog.dark.colors
    readonly property var selected: controller?.notes.find(n => n.noteId === controller.selectedNote)
    readonly property var segment: selected?.segments[controller?.segmentIndex ?? 0]
    readonly property bool hasBox: (controller?.boxNotes.length ?? 0) > 0
    readonly property bool touchTool: controller?.tool.startsWith("touch") ?? false
    readonly property bool slideProperties: selected ? ["slide", "wifi"].includes(selected.kind) : controller?.tool === "slide"
    readonly property bool touchProperties: selected ? !!selected.touchPad : touchTool
    readonly property bool visualChartCanvas: true
    readonly property var position: {
        const epoch = controller?.mapEpoch
        return controller?.mapReady ? controller.positionAt(controller.playheadSecond) : null
    }
    function formatMetric(value, decimals = 2) {
        if (typeof value !== "number" || !Number.isFinite(value)) return ""
        return String(Number(value.toFixed(decimals)))
    }
    function tr1(id, arg) {
        const tpl = qsTrId(id)
        return tpl.includes("%1") ? tpl.arg(arg) : `${tpl} ${arg}`
    }
    readonly property string positionText: {
        const p = root.position
        if (!p || p.measure === undefined) return ""
        const tpl = qsTrId("visual.position")
        const m = String(p.measure)
        const b = formatMetric(p.beat, 2)
        const bpm = formatMetric(p.bpm, 2)
        return tpl.includes("%1") ? tpl.arg(m).arg(b).arg(bpm) : `${m}:${b} · ${bpm} BPM`
    }
    onVisibleChanged: {
        codeOpen = false
        if (visible) tracks.forceActiveFocus()
    }
    function beginPaste() {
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
    function selectToolShortcut(slot) {
        controller.boxSelectionMode = false
        if (slot === 1) controller.tool = "tap"
        else if (slot === 2) controller.tool = "hold"
        else if (slot === 3) controller.tool = "slide"
        else if (slot === 4) controller.tool = controller.tool === "touch" ? "touch_hold" : "touch"
    }
    function shortcut(event) {
        const focusItem = root.Window.window?.activeFocusItem
        if (!canEdit || code.activeFocus || !visible || focusItem instanceof TextInput) return ""
        if (event.key === Qt.Key_Escape && (controller.placementStartKey || controller.pastePending)) return "cancel"
        if (hasBox && event.matches(StandardKey.Copy)) return "copy"
        if (hasBox && event.matches(StandardKey.Cut)) return "cut"
        if (controller.canPaste && event.matches(StandardKey.Paste)) return "paste"
        if (event.matches(StandardKey.Undo)) return "undo"
        if (event.matches(StandardKey.Redo)) return "redo"
        if (event.modifiers !== Qt.NoModifier) return ""
        if ((event.key === Qt.Key_Up || event.key === Qt.Key_Down)
                && (focusItem instanceof ComboBox || focusItem instanceof Slider))
            return ""
        switch (event.key) {
        case Qt.Key_Delete: case Qt.Key_Backspace: return "delete"
        case Qt.Key_1: return "tool_1"
        case Qt.Key_2: return "tool_2"
        case Qt.Key_3: return "tool_3"
        case Qt.Key_4: return "tool_4"
        case Qt.Key_V: return "toggle_box"
        case Qt.Key_Up: return "step_up"
        case Qt.Key_Down: return "step_down"
        case Qt.Key_BracketLeft: return "div_down"
        case Qt.Key_BracketRight: return "div_up"
        case Qt.Key_Home: return Number.isFinite(tracks.pannedSecond) ? "return_playhead" : ""
        case Qt.Key_B: return "b"
        case Qt.Key_X: return "x"
        case Qt.Key_F: return "f"
        }
        return ""
    }
    Keys.onShortcutOverride: e => { if (shortcut(e)) e.accepted = true }
    Keys.onPressed: e => {
        const action = shortcut(e)
        if (!action) return
        e.accepted = true
        const repeatable = action === "step_up" || action === "step_down"
        if (e.isAutoRepeat && !repeatable) return
        if (action === "cancel") controller.cancelPlacement()
        else if (action === "undo" || action === "redo") controller.requestHistory(action === "redo")
        else if (action === "copy" || action === "cut") controller.copyBox(action === "cut")
        else if (action === "paste") beginPaste()
        else if (action === "delete") controller.removeSelected()
        else if (action.startsWith("tool_")) selectToolShortcut(Number(action.slice(5)))
        else if (action === "toggle_box") controller.boxSelectionMode = !controller.boxSelectionMode
        else if (action === "step_up") tracks.stepGrid(1)
        else if (action === "step_down") tracks.stepGrid(-1)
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
        color: root.panelColors.text.section
    }
    component SectionCard: Rectangle {
        id: card
        default property alias content: cardColumn.data
        property int cardSpacing: 5
        Layout.fillWidth: true
        implicitHeight: cardColumn.implicitHeight + 14
        radius: Theme.controlRadius
        color: Theme.overlayColor(
            Theme.darkTheme ? Theme.colors.background.surface : Theme.colors.background.elevated,
            Theme.darkTheme ? 0.52 : 0.72)
        border.width: 1 / card.Screen.devicePixelRatio
        border.color: Theme.colors.border.normal
        ColumnLayout {
            id: cardColumn
            x: 7
            y: 7
            width: Math.max(0, parent.width - 14)
            spacing: card.cardSpacing
        }
    }
    component PanelButton: AppButton {
        colorScheme: root.panelColors
        minimumButtonWidth: 0
        implicitHeight: 26
        font.pixelSize: Theme.compactFontSize
        leftPadding: 8
        rightPadding: 8
        // Panel actions keep shortcuts such as Undo in the visual workspace.
        focusPolicy: Qt.StrongFocus
    }
    component CompactButton: PanelButton {
        leftPadding: 6
        rightPadding: 6
        Layout.minimumWidth: 34
        Layout.preferredWidth: Math.min(58, Math.max(38, contentItem.implicitWidth + leftPadding + rightPadding))
        Layout.maximumWidth: 58
        Layout.alignment: Qt.AlignVCenter
    }
    component PathButton: PanelButton {
        id: chip
        implicitHeight: 24
        leftPadding: 7
        rightPadding: 7
        implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
        font.pixelSize: Theme.compactFontSize
        background: HoverChrome {
            fillBounds: true
            cornerRadius: Theme.compactControlRadius
            baseColor: root.panelColors.background.elevated
            stateColors: root.panelColors.buttonState
            borderColor: chip.selected ? root.panelColors.accent.primary : root.panelColors.border.control
            borderWidth: chip.selected ? 1.5 : 1 / chip.Screen.devicePixelRatio
            selected: chip.selected
            hovered: chip.hovered
            pressed: chip.down
            focused: chip.visualFocus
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
        onActivated: i => {
            const key = choices[i]
            if (part && key && key !== lane) {
                const ends = pair(key)
                root.controller.selectSegment(segmentIndex)
                root.controller.setSlideEndpoints(ends[0], ends[1])
            }
        }
    }
    component IntegerField: AppTextField {
        id: integer
        required property string modelText
        property int maximum: 2147483647
        implicitHeight: 25
        topPadding: 2
        bottomPadding: 2
        leftPadding: 6
        rightPadding: 6
        font.pixelSize: Theme.secondaryFontSize
        Layout.fillWidth: true
        Layout.preferredWidth: 56
        Layout.minimumWidth: 0
        color: root.panelColors.text.active
        backgroundColor: root.panelColors.background.control
        outlined: true
        inputMethodHints: Qt.ImhDigitsOnly
        validator: IntValidator { bottom: 1; top: integer.maximum; locale: "C" }
        horizontalAlignment: TextInput.AlignHCenter
        text: modelText
        function resetValue() { text = Qt.binding(() => modelText) }
        onModelTextChanged: resetValue()
    }
    component RhythmField: AppTextField {
        id: field
        property real modelValue
        property bool allowNegative: false
        property bool applyOnFinish: true
        property int draftEpoch: -1
        signal committed(real value)
        implicitHeight: 26
        topPadding: 2
        bottomPadding: 2
        leftPadding: 8
        rightPadding: 8
        font.pixelSize: Theme.secondaryFontSize
        Layout.fillWidth: true
        Layout.preferredWidth: 72
        Layout.minimumWidth: 0
        Layout.alignment: Qt.AlignVCenter
        enabled: root.canEdit
        onEnabledChanged: if (!enabled) resetValue()
        color: root.panelColors.text.active
        backgroundColor: root.panelColors.background.control
        outlined: true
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
        onAccepted: if (applyOnFinish) tracks.forceActiveFocus()
        onTextEdited: draftEpoch = root.controller.mapEpoch
        onModelValueChanged: resetValue()
        onEditingFinished: {
            if (!applyOnFinish) return
            if (root.canEdit && draftEpoch === root.controller.mapEpoch && acceptableInput && (allowNegative || Number(text) > 0))
                committed(Number(text))
            resetValue()
        }
    }

    SplitView {
        id: mainVerticalSplit
        objectName: "visualMainSplit"
        anchors.fill: parent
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
                        title: qsTrId("visual.tracks")
                        sidebarTitle: true

                        Rectangle {
                            id: positionBadge
                            objectName: "visualPositionBadge"
                            visible: root.positionText.length > 0
                            readonly property real maxBadgeWidth: Math.max(72, tracksHeader.width - 112)
                            width: Math.min(maxBadgeWidth, positionLabel.implicitWidth + 14)
                            height: 22
                            radius: Theme.compactControlRadius
                            color: Theme.overlayColor(Theme.colors.background.control, Theme.darkTheme ? 0.72 : 0.85)
                            border.width: 1 / positionBadge.Screen.devicePixelRatio
                            border.color: root.controller?.playbackReadOnly
                                ? Theme.colors.syntax.warning : Theme.colors.border.normal

                            Text {
                                id: positionLabel
                                anchors.fill: parent
                                anchors.leftMargin: 7
                                anchors.rightMargin: 7
                                text: root.controller?.playbackReadOnly
                                    ? qsTrId("visual.playback_readonly") : root.positionText
                                color: root.controller?.playbackReadOnly
                                    ? Theme.colors.syntax.warning : Theme.colors.text.secondary
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.compactFontSize
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 1
                        color: Theme.separatorColor
                    }

                    VisualChartTracks {
                        id: tracks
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
                SplitView.minimumWidth: 252
                SplitView.preferredWidth: Math.round(Math.max(264, Math.min(296, root.width * 0.255)))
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
                        Layout.fillWidth: true
                        title: qsTrId("visual.inspector")
                        sidebarTitle: true

                        AppSegmentedControl {
                            objectName: "visualInteractionMode"
                            fontPixelSize: Theme.compactFontSize
                            horizontalTextPadding: 5
                            width: Math.min(
                                Math.max(104, implicitWidth),
                                Math.max(96, inspectorHeader.width - Math.min(inspectorHeader.titleNaturalWidth, 108) - 24))
                            implicitHeight: 24
                            radius: Theme.compactControlRadius
                            tabs: [
                                {id: "place", label: qsTrId("visual.place_mode"), tooltip: qsTrId("visual.place_mode") + " (V)", objectName: "visualPlaceMode"},
                                {id: "box", label: qsTrId("visual.box_tool"), tooltip: qsTrId("visual.box_tool") + " (V)", objectName: "visualBoxMode"}
                            ]
                            selectedId: tracks.boxTool ? "box" : "place"
                            activeBackground: Theme.colors.accent.primary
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

                    ScrollView {
                        id: tools
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        contentWidth: availableWidth
                        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                        ColumnLayout {
                            width: Math.max(0, tools.availableWidth - 2 * Theme.panelPadding)
                            x: Theme.panelPadding
                            spacing: 6

                            Item { implicitHeight: 2 }

                            // Box Selection Clipboard Strip (zero text truncation)
                            GridLayout {
                                columns: 4
                                columnSpacing: 3
                                Layout.fillWidth: true
                                visible: tracks.boxTool || root.hasBox || !!root.controller?.canPaste
                                Repeater {
                                    model: ["copy", "cut", "paste", "delete"]
                                    delegate: PanelButton {
                                        required property string modelData
                                        objectName: "visualBox_" + modelData
                                        implicitHeight: 25
                                        destructive: modelData === "delete" && enabled
                                        text: modelData === "copy" ? qsTrId("visual.box_copy")
                                            : modelData === "cut" ? qsTrId("visual.box_cut")
                                            : modelData === "paste" ? qsTrId("visual.box_paste")
                                            : qsTrId("metadata.delete")
                                        tooltip: modelData === "delete" ? qsTrId("visual.delete") : ""
                                        Accessible.name: modelData === "delete" ? qsTrId("visual.delete") : text
                                        enabled: root.canEdit && (modelData === "paste" ? root.controller.canPaste : root.hasBox)
                                        Layout.fillWidth: true
                                        Layout.preferredWidth: 1
                                        leftPadding: 2
                                        rightPadding: 2
                                        onClicked: {
                                            if (modelData === "paste") root.beginPaste()
                                            else if (modelData === "delete") root.controller.removeSelected()
                                            else root.controller.copyBox(modelData === "cut")
                                        }
                                    }
                                }
                            }

                            // Section 1: Subdivision & Zoom
                            SectionCard {
                                cardSpacing: 4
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
                                            if (acceptableInput) root.subdivision = Number(text)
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
                                            Rectangle {
                                                anchors.bottom: parent.bottom
                                                anchors.bottomMargin: 2
                                                anchors.horizontalCenter: parent.horizontalCenter
                                                width: parent.width * 0.52
                                                height: 2
                                                radius: 1
                                                color: root.panelColors.accent.primary
                                                visible: parent.selected
                                            }
                                        }
                                    }
                                }
                                LabeledSlider {
                                    colorScheme: root.panelColors
                                    label: qsTrId("visual.zoom")
                                    labelWidth: 38
                                    objectName: "visualZoom"
                                    from: 50; to: 500; stepSize: 5
                                    value: root.zoom * 100
                                    onMoved: value => root.zoom = value / 100
                                }
                            }

                            // Section 2: Note Authoring Tools (compact 2x2 horizontal cards)
                            SectionCard {
                                cardSpacing: 4
                                PanelCaption { text: qsTrId("visual.tools") }
                                GridLayout {
                                    columns: 2
                                    rowSpacing: 4
                                    columnSpacing: 4
                                    uniformCellWidths: true
                                    Layout.fillWidth: true
                                    Repeater {
                                        model: ["Tap", "Hold", "Slide", "Touch"]
                                        delegate: PanelButton {
                                            id: tool
                                            required property int index
                                            required property string modelData
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            implicitHeight: 34
                                            leftPadding: 8
                                            rightPadding: 8
                                            objectName: "visualTool_" + modelData
                                            enabled: root.canEdit
                                            selected: index === 3 ? root.touchTool : modelData.toLowerCase() === root.controller?.tool
                                            tooltip: modelData + " (" + (index + 1) + ")"
                                            Accessible.name: modelData
                                            onClicked: { root.controller.boxSelectionMode = false; root.controller.tool = modelData.toLowerCase() }
                                            contentItem: RowLayout {
                                                spacing: 6
                                                Item {
                                                    Layout.preferredWidth: 22
                                                    Layout.preferredHeight: 22
                                                    Layout.alignment: Qt.AlignVCenter
                                                    Image {
                                                        objectName: "visualToolIcon_" + tool.modelData
                                                        anchors.centerIn: parent
                                                        width: tool.modelData === "Hold" ? 15 : tool.modelData === "Slide" ? 21 : 19
                                                        height: tool.modelData === "Hold" ? 21 : width
                                                        source: tracks.sprite(tool.modelData.toLowerCase())
                                                        sourceSize: Theme.iconSourceSize(width, height)
                                                        fillMode: tool.modelData === "Hold" ? Image.Stretch : Image.PreserveAspectFit
                                                        opacity: tool.enabled ? 1 : 0.55
                                                    }
                                                }
                                                Text {
                                                    Layout.fillWidth: true
                                                    horizontalAlignment: Text.AlignLeft
                                                    verticalAlignment: Text.AlignVCenter
                                                    color: !tool.enabled ? root.panelColors.text.disabled
                                                        : tool.selected ? root.panelColors.text.active
                                                        : root.panelColors.text.primary
                                                    text: tool.modelData
                                                    font.family: Theme.uiFont
                                                    font.pixelSize: Theme.secondaryFontSize
                                                    font.weight: tool.selected ? Font.DemiBold : Font.Normal
                                                    elide: Text.ElideRight
                                                }
                                            }
                                        }
                                    }
                                }
                            }

                            // Section 3: Contextual Note / Slide Properties
                            SectionCard {
                                cardSpacing: 5
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 3
                                    PanelCaption {
                                        text: root.slideProperties ? qsTrId("visual.slide_properties")
                                            : root.controller?.playbackReadOnly ? qsTrId("visual.playback_readonly")
                                            : root.selected ? (root.selected.editable ? qsTrId("visual.selected") : qsTrId("editor.visual_chart.readonly"))
                                                + (root.selected.durationLabel ? " · " + root.selected.durationLabel : "")
                                            : qsTrId("visual.defaults")
                                        elide: Text.ElideRight
                                        wrapMode: Text.NoWrap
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
                                        leftPadding: 6
                                        rightPadding: 6
                                        visible: root.slideProperties && !!root.selected?.editable
                                        enabled: root.canEdit
                                        text: qsTrId("metadata.delete")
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
                                        tooltip: qsTrId("visual.deselect")
                                        onClicked: root.controller.press(-1, 0)
                                    }
                                }

                                RowLayout {
                                    visible: root.touchTool && !root.slideProperties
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
                                    visible: root.slideProperties
                                    enabled: root.canEdit && (!root.selected || root.selected.editable)
                                    Layout.fillWidth: true
                                    spacing: 4

                                    RowLayout {
                                        visible: !!root.selected?.editable && (root.selected?.branchCount ?? 0) > 1
                                        Layout.fillWidth: true
                                        spacing: 3
                                        ListView {
                                            id: branchList
                                            objectName: "visualBranchPicker"
                                            orientation: ListView.Horizontal
                                            boundsBehavior: Flickable.StopAtBounds
                                            clip: true
                                            spacing: 3
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            Layout.preferredHeight: 26
                                            model: root.selected?.branchCount ?? 0
                                            currentIndex: root.selected ? root.selected.noteId - root.selected.groupFirst : -1
                                            onCountChanged: Qt.callLater(revealCurrent)
                                            onCurrentIndexChanged: Qt.callLater(revealCurrent)
                                            function revealCurrent() {
                                                if (currentIndex >= 0 && currentIndex < count) positionViewAtIndex(currentIndex, ListView.Contain)
                                            }
                                            delegate: PathButton {
                                                required property int index
                                                objectName: "visualBranch_" + index
                                                text: root.tr1("visual.branch", index + 1)
                                                selected: branchList.currentIndex === index
                                                onClicked: root.controller.selectBranch(root.selected.groupFirst + index)
                                            }
                                            ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                                        }
                                        PathButton {
                                            objectName: "visualRemoveBranch"
                                            text: "−"
                                            Accessible.name: qsTrId("visual.remove_branch")
                                            tooltip: qsTrId("visual.remove_branch")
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
                                        onSegmentCountChanged: {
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
                                                model: root.selected?.segments.length ?? 0
                                                delegate: Row {
                                                    id: leg
                                                    required property int index
                                                    PanelButton {
                                                        id: link
                                                        objectName: "visualSegment_" + leg.index
                                                        text: root.selected?.segments[leg.index]?.shape ?? ""
                                                        Accessible.name: root.tr1("visual.segment", leg.index + 1) + " " + text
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
                                                                width: link.text === "-" ? 10 : shapeLabel.implicitWidth + 6
                                                                height: link.text === "-" ? 3 : shapeLabel.implicitHeight + 2
                                                                radius: 3
                                                                color: link.text === "-" ? link.ink : root.panelColors.background.elevated
                                                                border.width: link.text === "-" ? 0 : 1 / link.Screen.devicePixelRatio
                                                                border.color: link.selected ? root.panelColors.accent.primary : "transparent"
                                                                Text {
                                                                    id: shapeLabel
                                                                    anchors.centerIn: parent
                                                                    visible: link.text !== "-"
                                                                    text: link.text
                                                                    color: link.ink
                                                                    font.family: Theme.uiFont
                                                                    font.pixelSize: Theme.compactFontSize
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
                                        readonly property var allowed: !root.segment || !root.selected?.editable ? [] :
                                            ["-", "^", "<", ">", "p", "q", "pp", "qq", "s", "z", "v", "w",
                                             "V1", "V2", "V3", "V4", "V5", "V6", "V7", "V8"].filter(shape =>
                                                (shape !== "w" || root.selected.segments.length === 1)
                                                && root.controller.slideShapeAllowed(root.segment.start, shape, root.segment.end))
                                        visible: allowed.length > 0
                                        columns: Math.max(1, Math.ceil(allowed.length / Math.max(1, Math.ceil(allowed.length / 6))))
                                        uniformCellWidths: true
                                        Layout.fillWidth: true
                                        rowSpacing: 2
                                        columnSpacing: 2
                                        Repeater {
                                            model: parent.allowed
                                            delegate: PathButton {
                                                required property string modelData
                                                objectName: "visualSlideShape_" + modelData
                                                implicitHeight: 23
                                                text: modelData
                                                Layout.fillWidth: true
                                                Layout.preferredWidth: 1
                                                Layout.minimumWidth: 0
                                                leftPadding: 0
                                                rightPadding: 0
                                                selected: root.segment?.shape === modelData
                                                onClicked: root.controller.setSlideShape(modelData)
                                            }
                                        }
                                    }
                                }

                                ColumnLayout {
                                    id: fractionEditor
                                    spacing: 3
                                    readonly property bool sustain: root.selected ? ["hold", "touch_hold"].includes(root.selected.kind)
                                        : ["hold", "touch_hold"].includes(root.controller?.tool)
                                    visible: (root.slideProperties || sustain) && pair.length === 2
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
                                    function markEdited() {
                                        draftEpoch = root.controller.mapEpoch
                                        draftNote = root.controller.selectedNote
                                        draftTool = root.controller.tool
                                    }
                                    function apply() {
                                        const valid = enabled && visible && draftEpoch === root.controller?.mapEpoch
                                            && draftNote === root.controller.selectedNote && draftTool === root.controller.tool
                                            && denField.acceptableInput && numField.acceptableInput
                                        draftEpoch = -1
                                        if (valid) {
                                            if (root.slideProperties) root.controller.setSlideDuration(Number(denField.text), Number(numField.text))
                                            else root.controller.setSustainDuration(Number(denField.text), Number(numField.text))
                                        }
                                        denField.resetValue()
                                        numField.resetValue()
                                    }
                                    PanelCaption { visible: !root.slideProperties; text: qsTrId("visual.duration") }
                                    FocusScope {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: fractionFields.implicitHeight
                                        onActiveFocusChanged: if (!activeFocus && fractionEditor.draftEpoch >= 0) fractionEditor.apply()
                                        RowLayout {
                                            id: fractionFields
                                            anchors.fill: parent
                                            spacing: 4
                                            PanelCaption { Layout.fillWidth: false; text: "[" }
                                            IntegerField {
                                                id: denField
                                                objectName: "visualDurationDen"
                                                Accessible.name: qsTrId("visual.duration_den")
                                                modelText: String(fractionEditor.pair[0] ?? "")
                                                maximum: 384
                                                onTextEdited: fractionEditor.markEdited()
                                                onAccepted: { fractionEditor.apply(); tracks.forceActiveFocus() }
                                            }
                                            PanelCaption { Layout.fillWidth: false; text: ":" }
                                            IntegerField {
                                                id: numField
                                                objectName: "visualDurationNum"
                                                Accessible.name: qsTrId("visual.duration_num")
                                                modelText: String(fractionEditor.pair[1] ?? "")
                                                onTextEdited: fractionEditor.markEdited()
                                                onAccepted: { fractionEditor.apply(); tracks.forceActiveFocus() }
                                            }
                                            PanelCaption { Layout.fillWidth: false; text: "]" }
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
                                    visible: root.slideProperties
                                    enabled: root.canEdit && (!root.selected || root.selected.editable)
                                    spacing: 3
                                    Repeater {
                                        model: root.slideProperties ? ["b", "x", "trackBreak"] : []
                                        delegate: PathButton {
                                            id: modifier
                                            required property string modelData
                                            objectName: "visualModifier_" + modelData
                                            clip: true
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            Layout.preferredWidth: Math.max(44, Math.ceil(modifierLabel.implicitWidth) + 8)
                                            leftPadding: 3
                                            rightPadding: 3
                                            selected: modelData === "b" ? (root.selected?.headBreak ?? root.controller.defaultBreak)
                                                : modelData === "x" ? (root.selected?.isEx ?? root.controller.defaultEx)
                                                : (root.selected?.slideBreak ?? root.controller.defaultSlideBreak)
                                            text: qsTrId(modelData === "b" ? "visual.slide_head_break"
                                                : modelData === "x" ? "visual.slide_head_ex" : "visual.slide_break")
                                            Accessible.role: Accessible.CheckBox
                                            Accessible.checked: selected
                                            contentItem: Text {
                                                id: modifierLabel
                                                text: modifier.text
                                                font.family: Theme.uiFont
                                                font.pixelSize: Theme.compactFontSize
                                                font.weight: modifier.selected ? Font.DemiBold : Font.Normal
                                                fontSizeMode: Text.HorizontalFit
                                                minimumPixelSize: 9
                                                elide: Text.ElideRight
                                                horizontalAlignment: Text.AlignHCenter
                                                verticalAlignment: Text.AlignVCenter
                                                color: modifier.selected ? root.panelColors.text.onAccent : root.panelColors.text.primary
                                            }
                                            background: Rectangle {
                                                radius: Theme.compactControlRadius
                                                color: modifier.selected ? root.panelColors.accent.primary : root.panelColors.background.elevated
                                                border.width: 1 / modifier.Screen.devicePixelRatio
                                                border.color: modifier.selected || modifier.hovered || modifier.visualFocus
                                                    ? root.panelColors.accent.primary : root.panelColors.border.control
                                            }
                                            onClicked: root.controller.toggleModifier(modelData)
                                        }
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 2
                                    visible: !root.slideProperties
                                    Repeater {
                                        model: root.slideProperties ? [] : root.touchProperties ? ["f"] : ["b", "x"]
                                        delegate: AppCheckBox {
                                            colorScheme: root.panelColors
                                            compact: true
                                            required property string modelData
                                            Layout.fillWidth: true
                                            objectName: "visualModifier_" + modelData
                                            enabled: root.canEdit && (!root.selected || root.selected.editable)
                                            text: qsTrId(modelData === "b" ? "visual.break" : modelData === "f" ? "visual.firework" : "visual.ex")
                                            checked: modelData === "b" ? (root.selected?.isBreak ?? root.controller?.defaultBreak ?? false)
                                                : modelData === "f" ? (root.selected?.firework ?? root.controller?.defaultFirework ?? false)
                                                : (root.selected?.isEx ?? root.controller?.defaultEx ?? false)
                                            onClicked: root.controller.toggleModifier(modelData)
                                        }
                                    }
                                }
                            }

                            // Section 4: Transform Selected Notes
                            SectionCard {
                                cardSpacing: 4
                                PanelCaption { text: qsTrId("visual.transform") }
                                GridLayout {
                                    columns: 2
                                    rowSpacing: 3
                                    columnSpacing: 4
                                    uniformCellWidths: true
                                    Layout.fillWidth: true
                                    Repeater {
                                        model: ["mirror_lr", "mirror_ud", "rotate_cw_45", "rotate_ccw_45"]
                                        delegate: PanelButton {
                                            required property string modelData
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

                            // Section 5: Rhythm & BPM
                            SectionCard {
                                cardSpacing: 4
                                PanelCaption { text: qsTrId("visual.rhythm") }
                                GridLayout {
                                    columns: 2
                                    uniformCellWidths: true
                                    columnSpacing: 6
                                    rowSpacing: 2
                                    Layout.fillWidth: true
                                    PanelCaption { text: qsTrId("visual.start_bpm") }
                                    PanelCaption { text: qsTrId("visual.first") }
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
                                PanelCaption { text: qsTrId("visual.point_bpm") }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    RhythmField {
                                        id: pointBpm
                                        objectName: "visualPointBpm"
                                        modelValue: root.position?.bpm ?? root.controller?.initialBpm ?? 120
                                        applyOnFinish: false
                                        Accessible.name: qsTrId("visual.point_bpm")
                                    }
                                    CompactButton {
                                        objectName: "visualApplyBpm"
                                        implicitHeight: 26
                                        emphasized: enabled
                                        text: qsTrId("visual.set_short")
                                        Accessible.name: qsTrId("visual.set_bpm")
                                        enabled: root.canEdit && pointBpm.acceptableInput && Number(pointBpm.text) > 0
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

                            Item { implicitHeight: 4 }
                        }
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
            SplitView.minimumHeight: 120
            SplitView.preferredHeight: Math.round(Math.min(270, root.height * 0.36))
            SplitView.maximumHeight: Math.round(Math.max(180, root.height * 0.65))
            clip: true
        }
    }
}
