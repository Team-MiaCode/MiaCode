pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Window
import MiaCode.UI
import "qrc:/preview/runtime/qml" as Preview

Rectangle {
    id: root
    property var visualChartEditor: null
    property bool visualWorkspace: false
    readonly property bool compactVisualPreview: visualWorkspace && height < 500
    property string slideShapePreview: ""
    property var timelineSlidePreview: null
    property var endpointPreview: null
    property int branchPreviewId: -1
    property int discPointedNoteId: -1
    property string selectedNoteTime: ""
    signal locateSelectedNote()

    required property var previewSession
    required property var preferences
    required property var exportSession
    property bool documentAvailable: true
    property bool latencyActive: false
    // See PreviewTransport: the canvas menu hides on the export page.
    property bool exportPageActive: false
    // Only the selected pane owns the live runtime and media output.
    property bool surfaceActive: true
    property bool detached: false
    // Mirrors the transport row when the preview sits left of the editor; set
    // by the workspace layout, kept separate from `detached` so the detached
    // window always renders the default order.
    property bool transportMirrored: false
    readonly property real minimumHeight: heading.implicitHeight + transport.implicitHeight
                                          + statistics.implicitHeight + 64
    readonly property real minimumWidth: transport.minimumWidth
    signal detachRequested()
    signal dockRequested()
    readonly property alias cornerSourceItem: heading
    readonly property Item transportItem: transport
    readonly property Item renderModeItem: renderModeButton
    // The 预览 → 渲染模式 menu entry stands in for a click on the button, so it
    // is available exactly when the button can be clicked.
    readonly property bool renderModeMenuAvailable: renderModeButton.visible && renderModeButton.enabled

    // Export page still uses the backend ratio. Edit mode defaults to 1:1;
    // free aspect sizes the surface to the live stage geometry.
    readonly property bool freeAspectActive:
        !root.exportPageActive && root.preferences && root.preferences.previewCanvasFreeAspect
    readonly property real canvasAspectRatio: {
        const ratio = root.previewSession && root.previewSession.canvasAspectRatio !== undefined
                      ? root.previewSession.canvasAspectRatio
                      : 1.0
        return Math.max(1.0, (ratio > 0 && isFinite(ratio)) ? ratio : 1.0)
    }

    color: Theme.surfaceColor(Theme.colors.background.panel)
    clip: true

    function toggleRenderModeMenu() {
        if (renderModeMenu.active) {
            renderModeMenu.close()
            return
        }
        renderModeMenu.openAt(renderModeButton)
    }

    function closeMenus() {
        renderModeMenu.close()
        transport.closeMenus()
    }

    function fittedFrameWidth(hostWidth, hostHeight) {
        const safeWidth = Math.max(1, hostWidth)
        const safeHeight = Math.max(1, hostHeight)
        return Math.max(1, Math.min(safeWidth, safeHeight * root.canvasAspectRatio))
    }

    function fittedFrameHeight(hostWidth, hostHeight) {
        const frameWidth = fittedFrameWidth(hostWidth, hostHeight)
        return Math.max(1, Math.min(hostHeight, frameWidth / root.canvasAspectRatio))
    }

    PanelHeader {
        id: heading
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        title: root.visualWorkspace && root.visualChartEditor?.pastePending
            ? qsTrId("visual.preview_playhead") : qsTrId("dialog.render_settings.preview_group")
        sidebarTitle: true

        IconButton {
            id: visualModeButton
            objectName: "visualChartModeButton"
            visible: !root.visualWorkspace && !!root.visualChartEditor && root.documentAvailable
            active: root.visualChartEditor?.enabled ?? false
            iconSource: Theme.iconUrl("visual-editor.svg")
            text: qsTrId("editor.visual_chart.mode")
            readonly property real room: heading.width - heading.titleNaturalWidth - renderModeButton.implicitWidth - 32
            label: room >= Theme.toolbarLabeledButtonWidth(fullText) ? text
                 : room >= Theme.toolbarLabeledButtonWidth(shortText) ? shortText.text : ""
            tooltip: text + "\n" + qsTrId("visual.entry_hint")
            Accessible.name: text
            Accessible.description: qsTrId("visual.entry_hint")
            Accessible.checkable: true
            Accessible.checked: active
            onClicked: root.visualChartEditor.enabled = !root.visualChartEditor.enabled
            TextMetrics {
                id: fullText
                font.family: Theme.uiFont
                font.pixelSize: Theme.uiFontSize
                text: visualModeButton.text
            }
            TextMetrics {
                id: shortText
                font: fullText.font
                text: qsTrId("visual.entry_short")
            }
        }

        IconButton {
            id: locateNote
            objectName: "visualLocateSelectedNote"
            readonly property real room: heading.width - heading.titleNaturalWidth - renderModeButton.implicitWidth - 32
            visible: root.visualWorkspace && root.surfaceActive && root.selectedNoteTime.length > 0
            iconSource: Theme.iconUrl("locate-note.svg")
            iconWidth: 15
            iconHeight: 15
            active: true
            label: room >= measureFull.advanceWidth + 46 ? measureFull.text
                 : room >= measureTime.advanceWidth + 46 ? root.selectedNoteTime : ""
            tooltip: qsTrId("visual.locate_note_hint").arg(root.selectedNoteTime)
            onClicked: root.locateSelectedNote()
            TextMetrics {
                id: measureFull
                text: qsTrId("visual.locate_note").arg(root.selectedNoteTime)
                font.family: Theme.uiFont
                font.pixelSize: Theme.uiFontSize
            }
            TextMetrics {
                id: measureTime
                text: root.selectedNoteTime
                font: measureFull.font
            }
        }

        ChromeRow {
            id: renderModeButton
            enabled: root.documentAvailable
            implicitWidth: renderModeLabelText.implicitWidth + leftPadding + rightPadding
            readonly property real actionWidth: locateNote.visible ? locateNote.implicitWidth
                : visualModeButton.visible ? visualModeButton.implicitWidth : 0
            width: actionWidth > 0 ? Math.min(implicitWidth, Math.max(44,
                heading.width - heading.titleNaturalWidth - actionWidth - 32)) : implicitWidth
            selected: renderModeMenu.active
            focusPolicy: Qt.TabFocus
            Accessible.role: Accessible.Button
            Accessible.name: qsTrId("qml.preview_rendering_mode")
            Accessible.description: root.previewSession.renderModeLabel
            onClicked: root.toggleRenderModeMenu()

            contentItem: Text {
                id: renderModeLabelText
                text: root.previewSession.renderModeLabel
                elide: Text.ElideRight
                color: !renderModeButton.enabled ? Theme.colors.text.disabled
                     : (renderModeButton.selected || renderModeButton.hovered || renderModeButton.visualFocus) ? Theme.colors.text.active
                     : Theme.colors.text.secondary
                font.family: Theme.uiFont
                font.pixelSize: Theme.uiFontSize
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
            }
            Tooltip {
                visible: renderModeButton.hovered && renderModeLabelText.truncated
                text: root.previewSession.renderModeLabel
            }
        }
    }

    PreviewRenderModeMenu {
        id: renderModeMenu
        previewSession: root.previewSession
    }

    Item {
        id: stageArea
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: heading.bottom
        anchors.bottom: transport.top
        clip: true

        // The empty editing field needs a stable contrast behind the white rim.
        // Keep this underneath the actual stage, outside playback and media rendering.
        Loader {
            id: plate
            active: root.visualWorkspace && !root.exportPageActive && !!root.visualChartEditor?.enabled
                && !root.visualChartEditor.playbackReadOnly && previewSurfaceLoader.presenting
                && !!previewSurfaceLoader.surface && !previewSurfaceLoader.surface.stageMediaVisible
                && !root.previewSession?.runtime?.introHidesChart
            readonly property rect field: active ? root.visualChartEditor.playfield(
                Qt.size(previewSurfaceLoader.width, previewSurfaceLoader.height),
                root.previewSession.runtime?.layoutSquareScale ?? 1) : Qt.rect(0, 0, 0, 0)
            x: previewSurfaceLoader.x + field.x
            y: previewSurfaceLoader.y + field.y
            width: field.width
            height: field.height
            sourceComponent: Rectangle {
                id: discBase
                objectName: "visualDiscBackdrop"
                readonly property var tones: Theme.darkTheme ? Theme.colors : Theme.themeCatalog.dark.colors
                readonly property color tint: Theme.colors.accent.primary
                radius: width / 2
                antialiasing: true
                border.color: Qt.alpha(discBase.tint, Theme.darkTheme ? 0.22 : 0.42)
                gradient: Gradient {
                    GradientStop { position: 0; color: Qt.tint(discBase.tones.background.panel, Qt.alpha(discBase.tint, Theme.darkTheme ? 0.10 : 0.24)) }
                    GradientStop { position: 1; color: Qt.tint(discBase.tones.background.surface, Qt.alpha(discBase.tint, 0.04)) }
                }
            }
        }

        Loader {
            id: previewSurfaceLoader
            readonly property Preview.PreviewSurface surface: item as Preview.PreviewSurface
            anchors.centerIn: parent
            width: root.freeAspectActive
                   ? parent.width
                   : root.fittedFrameWidth(parent.width, parent.height)
            height: root.freeAspectActive
                    ? parent.height
                    : root.fittedFrameHeight(parent.width, parent.height)
            readonly property bool presenting: root.surfaceActive && root.visible
                && !!root.Window.window && root.Window.window.visible
                && width >= 64 && height >= 64
            // Keep each surface in its own window after its first activation.
            property bool initialized: false
            onPresentingChanged: if (presenting) initialized = true
            Component.onCompleted: if (presenting) initialized = true
            active: initialized
            visible: presenting

            sourceComponent: Preview.PreviewSurface {
                anchors.fill: parent
                editorOverlay: root.visualChartEditor?.enabled && previewSurfaceLoader.presenting
                               ? visualEditorComponent : null
                runtime: previewSurfaceLoader.presenting ? root.previewSession.runtime : null
                mediaHost: root.previewSession.mediaHost
                logger: root.previewSession
                surfaceRole: root.detached ? "detached" : "workspace"
                backgroundColor: "transparent"
                hudTextColor: Theme.colors.previewHud.text
                hudShadowColor: Theme.colors.previewHud.shadow
            }
        }

        ChartNavigationGesture {
            anchors.fill: previewSurfaceLoader
            visible: previewSurfaceLoader.presenting
            onNavigated: root.previewSession.pauseForNavigation()
        }
    }

    Component {
        id: visualEditorComponent
        VisualChartOverlay {
            id: disc
            Binding {
                target: root
                property: "discPointedNoteId"
                value: disc.pointedNoteId
                when: disc.visible && root.surfaceActive
            }
            controller: root.visualChartEditor
            renderScale: Theme.uiScale
            iconSkinRevision: root.previewSession?.iconSkinRevision ?? ""
            layoutScale: root.previewSession.runtime?.layoutSquareScale ?? 1
            outlineHasSensorLabels: root.previewSession.runtime?.outlineHasSensorLabels ?? false
            labelMaskSource: Theme.darkTheme || plate.active ? root.previewSession.runtime?.outlineSensorLabelMask ?? "" : ""
            slideShapePreview: root.slideShapePreview
            timelineSlidePreview: root.timelineSlidePreview
            endpointPreview: root.endpointPreview
            branchPreviewId: root.branchPreviewId
        }
    }

    PreviewTransport {
        id: transport
        compact: root.compactVisualPreview
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: statistics.top
        previewSession: root.previewSession
        preferences: root.preferences
        exportSession: root.exportSession
        exportPageActive: root.exportPageActive
        allowDetach: !root.visualWorkspace
        detached: root.detached
        transportMirrored: root.transportMirrored
        dataAvailable: root.documentAvailable
        enabled: root.documentAvailable
        onDetachRequested: root.detachRequested()
        onDockRequested: root.dockRequested()
    }

    NoteStatistics {
        id: statistics
        compact: root.compactVisualPreview
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        efficientMode: root.preferences.efficientSidebarEnabled
        statistics: []
        dataAvailable: !root.latencyActive && root.previewSession.statisticsAvailable
        enabled: root.documentAvailable
    }

    Binding {
        target: statistics
        property: "statistics"
        value: root.previewSession.statistics
        when: root.visible
    }
}
