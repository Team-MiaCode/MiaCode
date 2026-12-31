import QtQuick
import QtQuick.Controls
import MiaCode.UI

Rectangle {
    id: root

    required property var hostWindow
    required property var windowChrome
    readonly property var stateColors: Theme.chromeStateColorsFor(root.hostWindow.nativeMaterialActive)
    property var menuCommands: null
    property var shortcuts: null
    property var documentSession: null
    required property var platform
    property var pet: null
    property bool applicationMenusVisible: true
    property string documentTitle: ""
    property string titleText: (root.documentSession && root.documentSession.dirty ? "* " : "")
        + (root.documentTitle.length > 0 ? root.documentTitle : Qt.application.name)
    property bool saveEnabled: true
    property bool wholeDocumentSaveEnabled: true
    property bool documentAvailable: true
    property bool editorCommandsEnabled: true
    property bool chartCommandsEnabled: true
    property bool playbackCommandsEnabled: true
    property bool toolCommandsEnabled: true
    property real nativeHeight: root.windowChrome
        ? root.windowChrome.titleBarHeight / Theme.uiScale : 0
    property real leadingInset: root.windowChrome
        ? root.windowChrome.titleBarLeadingInset / Theme.uiScale : 0
    property real leadingToolAreaWidth: root.leadingInset
    property real trailingToolAreaWidth: trailingHostItem.width > 0 ? trailingHostItem.width + 8 : 0
    readonly property real captionButtonsWidth: captionButtons.width
    readonly property alias trailingHost: trailingHostItem

    readonly property bool useEmbeddedMenu: root.applicationMenusVisible && !!root.platform && root.platform.embeddedMenuInTitleBar
    readonly property bool useCaptionButtons: !!root.platform && root.platform.captionButtons
    readonly property real brandContentPadding: Theme.chromePadding
    readonly property real brandLeadingMargin:
        root.useEmbeddedMenu
            ? (Theme.activityButtonSize - Theme.titleBarBrandIconSize) / 2 - brandContentPadding
            : (root.leadingInset > 0 ? root.leadingInset : 10) - brandContentPadding

    implicitHeight: root.platform && root.platform.nativeMenuBar && root.nativeHeight > 0
                    ? root.nativeHeight
                    : (root.useEmbeddedMenu ? Theme.windowChromeRowHeight : 32)
    color: Theme.chromeSurfaceColor(Theme.colors.background.titleBar)

    // 标题以窗口中心为轴，左右留白取菜单与窗口按钮所需空间的较大值。
    readonly property real menuGap: 16
    readonly property real minimumMenuWidth: root.useEmbeddedMenu
        ? (mainMenuLoader.item ? mainMenuLoader.item.overflowButtonWidth : 30)
        : 0
    readonly property real mainMenuFullWidth: root.useEmbeddedMenu && mainMenuLoader.item
        ? mainMenuLoader.item.fullWidth : 0
    readonly property real brandCollapsedWidth: Theme.titleBarBrandIconSize + 2 * root.brandContentPadding
    readonly property real brandFullWidth: Theme.titleBarBrandIconSize + 7
        + (brandText ? Math.ceil(brandText.implicitWidth) : 0) + 2 * root.brandContentPadding
    readonly property real minimumLeftMargin: root.useEmbeddedMenu
        ? root.brandLeadingMargin + brandCollapsedWidth + minimumMenuWidth + menuGap
        : root.leadingToolAreaWidth + menuGap
    readonly property real minimumRightMargin: captionButtons.width + root.trailingToolAreaWidth + menuGap
    // 按标题文字宽度预留居中区域，两侧至少预留最小边距保证居中对称。
    readonly property real preferredTitleWidth: Math.min(titleLabel.implicitWidth, Math.max(0,
        width - 2 * Math.max(minimumLeftMargin, minimumRightMargin)))
    // 居中标题左侧提供给菜单与图标的可用空间。空间紧缩时优先折叠品牌文字，再折叠后续菜单项。
    readonly property real availableMenuAreaWidth: Math.max(0,
        (width - preferredTitleWidth) / 2 - menuGap - root.brandLeadingMargin)
    readonly property bool brandTextVisible: !root.useEmbeddedMenu
        || (availableMenuAreaWidth >= brandFullWidth + mainMenuFullWidth)
    readonly property real menuLeft: brand.x + brand.width
    readonly property real menuAvailableWidth: root.useEmbeddedMenu
        ? Math.max(minimumMenuWidth, (width - preferredTitleWidth) / 2 - menuGap - menuLeft)
        : 0
    readonly property real titleAreaLeft: root.useEmbeddedMenu
        ? menuHost.x + menuHost.width + menuGap
        : root.leadingToolAreaWidth + menuGap
    readonly property real titleAreaRight: width - captionButtons.width - root.trailingToolAreaWidth - menuGap
    readonly property real fullTitleWidth: Math.ceil(titleLabel.implicitWidth)
    readonly property real titleAvailableWidth: Math.max(0, titleAreaRight - titleAreaLeft)

    WindowGestureArea {
        anchors.fill: parent
        hostWindow: root.hostWindow
        windowChrome: root.windowChrome
        z: 0
    }

    ChromeRow {
        id: brand
        anchors.left: parent.left
        anchors.leftMargin: root.brandLeadingMargin
        anchors.verticalCenter: parent.verticalCenter
        height: Math.min(Theme.controlMinHeight, root.height)
        leftPadding: root.brandContentPadding
        rightPadding: root.brandContentPadding
        topPadding: 0
        bottomPadding: 0
        stateColors: root.stateColors
        selected: brandMenu.active
        Accessible.name: Theme.brandName
        z: 2
        visible: root.useEmbeddedMenu

        implicitWidth: visible
            ? (root.brandTextVisible ? root.brandFullWidth : root.brandCollapsedWidth)
            : 0

        contentItem: Row {
            id: brandContent
            spacing: brandText.visible ? 7 : 0

            Image {
                width: Theme.titleBarBrandIconSize
                height: Theme.titleBarBrandIconSize
                anchors.verticalCenter: parent.verticalCenter
                source: Qt.resolvedUrl("icons/app-titlebar.png")
                smooth: true
            }

            Text {
                id: brandText
                anchors.verticalCenter: parent.verticalCenter
                visible: root.brandTextVisible
                text: Theme.brandDisplayText
                textFormat: Text.StyledText
                color: brand.hovered || brandMenu.active
                       ? Theme.colors.text.active : Theme.colors.text.chrome
                font.family: Theme.uiHeadingFont
                font.pixelSize: Theme.uiFontSize
                font.bold: true
            }
        }

        Tooltip {
            visible: brand.hovered && !root.brandTextVisible && !brandMenu.active
            text: Theme.brandName
        }

        onClicked: {
            if (mainMenuLoader.item)
                mainMenuLoader.item.toggleAnchoredMenu(brandMenu, brand)
            else if (brandMenu.active)
                brandMenu.close()
            else
                brandMenu.popup(brand, 0, brand.height)
        }
        onHoveredChanged: {
            if (hovered && mainMenuLoader.item)
                mainMenuLoader.item.hoverAnchoredMenu(brandMenu, brand)
        }
    }

    AppMenu {
        id: brandMenu
        retainBackdrop: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

        AppMenuAction {
            text: qsTrId("qml.about_miacode")
            enabled: root.useEmbeddedMenu && root.visible
            onTriggered: root.menuCommands.aboutRequested()
        }
        AppMenuAction {
            text: qsTrId("dialog.preferences.title")
            enabled: root.useEmbeddedMenu && root.visible
            onTriggered: root.menuCommands.preferencesRequested()
        }
        AppMenuSeparator {}
        AppMenuAction {
            text: qsTrId("shortcut.file.quit")
            shortcut: StandardKey.Quit
            shortcutText: root.shortcuts ? root.shortcuts.standardDisplayText(StandardKey.Quit) : ""
            enabled: root.useEmbeddedMenu && root.visible
            onTriggered: root.menuCommands.exitRequested()
        }
    }

    Item {
        id: menuHost
        anchors.left: brand.right
        anchors.verticalCenter: parent.verticalCenter
        height: parent.height
        width: root.useEmbeddedMenu && mainMenuLoader.item ? mainMenuLoader.item.width : 0
        clip: true
        z: 2

        Loader {
            id: mainMenuLoader
            active: root.useEmbeddedMenu
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            height: parent.height
            sourceComponent: MainMenu {
                height: menuHost.height
                availableWidth: root.menuAvailableWidth
                commands: root.menuCommands
                shortcuts: root.shortcuts
                documentSession: root.documentSession
                pet: root.pet
                commandsEnabled: root.visible && root.menuCommands.commandsEnabled
                saveEnabled: root.saveEnabled
                wholeDocumentSaveEnabled: root.wholeDocumentSaveEnabled
                documentAvailable: root.documentAvailable
                editorCommandsEnabled: root.editorCommandsEnabled
                chartCommandsEnabled: root.chartCommandsEnabled
                playbackCommandsEnabled: root.playbackCommandsEnabled
                toolCommandsEnabled: root.toolCommandsEnabled
            }
        }
    }

    Text {
        id: titleLabel
        anchors.verticalCenter: parent.verticalCenter
        width: Math.min(implicitWidth, root.titleAvailableWidth)
        x: Math.max(root.titleAreaLeft,
            Math.min((root.width - width) / 2, root.titleAreaRight - width))
        clip: true
        z: 1
        text: root.titleText
        color: Theme.colors.text.chrome
        font.family: Theme.uiFont
        font.pixelSize: Theme.uiFontSize
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        HoverHandler { id: titleHover }
        Tooltip {
            visible: titleHover.hovered && titleLabel.truncated
            text: titleLabel.text
        }
    }

    Item {
        id: trailingHostItem
        anchors.right: captionButtons.left
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        height: parent.height
        width: childrenRect.width
        z: 2
    }

    WindowCaptionButtons {
        id: captionButtons
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        z: 2
        visible: root.useCaptionButtons
        width: root.useCaptionButtons ? implicitWidth : 0
        hostWindow: root.hostWindow
        windowChrome: root.windowChrome
    }
}
