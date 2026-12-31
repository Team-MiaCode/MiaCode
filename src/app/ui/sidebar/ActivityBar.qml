import QtQuick
import QtQuick.Controls
import MiaCode.UI

Rectangle {
    id: root

    property string activeView: "chart"
    property bool documentAvailable: true
    property bool netUploadEnabled: false
    property bool networkActive: false
    property bool toolsAvailable: true
    property var buttonStateColors: Theme.chromeStateColors
    readonly property bool toolsMenuActive: toolsPopup.item !== null && toolsPopup.item.active
    signal viewRequested(string viewId)
    signal toolRequested(string toolId)
    signal settingsRequested()

    function showMediaToolsMenu(anchorItem) {
        if (root.toolsAvailable)
            toolsPopup.ensure().popup(anchorItem || toolsButton, (anchorItem || toolsButton).width, 0)
    }

    implicitWidth: Theme.activityButtonSize
    color: Theme.chromeSurfaceColor(Theme.colors.background.activityBar, false)

    Column {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top

        ActivityButton {
            objectName: "chartActivityButton"
            height: 2 * Theme.workspaceHeaderContentCenterY
            iconSource: Qt.resolvedUrl("icons/file.svg")
            filledIconSource: Qt.resolvedUrl("icons/file-fill.svg")
            tooltip: qsTrId("qml.chart")
            selected: root.activeView === "chart"
            onClicked: root.viewRequested("chart")
        }
        ActivityButton {
            objectName: "chartLibraryActivityButton"
            iconSource: Qt.resolvedUrl("icons/chart-library.svg")
            filledIconSource: Qt.resolvedUrl("icons/chart-library-fill.svg")
            tooltip: qsTrId("library.title")
            selected: root.activeView === "library"
            activeFocusOnTab: true
            onClicked: root.viewRequested("library")
        }
        ActivityButton {
            iconSource: Qt.resolvedUrl("icons/export.svg")
            filledIconSource: Qt.resolvedUrl("icons/export-fill.svg")
            tooltip: qsTrId("sidebar.export")
            enabled: root.documentAvailable
            selected: root.activeView === "export"
            onClicked: root.viewRequested("export")
        }
        ActivityButton {
            id: majnetButton
            objectName: "majnetActivityButton"
            iconSource: Qt.resolvedUrl("icons/globe.svg")
            filledIconSource: Qt.resolvedUrl("icons/globe-fill.svg")
            tooltip: qsTrId("net.ui.majnet")
            selected: root.activeView === "network"
            onClicked: root.viewRequested("network")
        }
        ActivityButton {
            id: toolsButton
            iconSource: Qt.resolvedUrl("icons/tools.svg")
            filledIconSource: Qt.resolvedUrl("icons/tools-fill.svg")
            tooltip: qsTrId("qml.tools")
            enabled: root.toolsAvailable
            selected: root.activeView === "tools"
            onClicked: root.viewRequested("tools")
        }
    }

    RetainedLoader {
        id: toolsPopup
        sourceComponent: AppMenu {
            parent: root
            hugContent: true

            AudioProcessingMenu {
                enabled: root.toolsAvailable
                documentAvailable: root.documentAvailable
                onToolRequested: toolId => root.toolRequested("media." + toolId)
            }
            VideoProcessingMenu {
                enabled: root.toolsAvailable
                documentAvailable: root.documentAvailable
                onToolRequested: toolId => root.toolRequested("media." + toolId)
            }
        }
    }

    onToolsAvailableChanged: {
        if (!toolsAvailable && toolsPopup.item)
            toolsPopup.item.close()
    }

    ActivityButton {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        iconSource: Qt.resolvedUrl("icons/settings.svg")
        tooltip: qsTrId("qml.view_settings")
        onClicked: root.settingsRequested()
    }

    component ActivityButton: AbstractButton {
        id: button

        required property url iconSource
        property url filledIconSource
        required property string tooltip
        property bool selected: false

        width: Theme.activityButtonSize
        height: Theme.activityButtonSize
        hoverEnabled: true
        Accessible.name: button.tooltip

        // Controls size contentItem to the button's available area. Keep the
        // icon inside a container so its higher-resolution source cannot
        // change its painted size relative to the selection chrome.
        contentItem: Item {
            NavigationIcon {
                imageObjectName: "activityButtonIcon"
                anchors.centerIn: parent
                width: Theme.activityIconSize
                height: Theme.activityIconSize
                source: button.iconSource
                filledSource: button.filledIconSource
                selected: button.selected
                hovered: button.hovered || button.visualFocus
                pressed: button.down
                color: !button.enabled ? Theme.colors.text.disabled
                     : button.selected ? Theme.colors.activityIcon.active
                     : button.hovered ? Theme.colors.activityIcon.hover
                     : Theme.colors.activityIcon.idle
            }
        }

        background: Item {
            HoverChrome {
                objectName: "activityButtonChrome"
                anchors.fill: parent
                contentWidth: Theme.activityIconSize + 1
                contentHeight: Theme.activityIconSize
                stateColors: root.buttonStateColors
                hovered: button.hovered
                pressed: button.down
                selected: button.selected
            }

        }

        Tooltip {
            visible: button.hovered
            text: button.tooltip
        }
    }
}
