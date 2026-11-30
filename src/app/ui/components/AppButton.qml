import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiaCode.UI

// Shared push button — geometry mirrors v1 dialogPushButtonStyleSheet.
Button {
    id: root
    property var colorScheme: Theme.colors

    // Primary actions use an accent fill. High-risk actions use the danger fill.
    property bool emphasized: false
    property bool destructive: false
    property bool selected: false
    property alias backgroundFillsWidth: chrome.fillWidth

    readonly property bool filled: root.emphasized || root.destructive

    font.family: Theme.uiFont
    font.pixelSize: Theme.uiFontSize
    font.weight: root.filled ? Font.DemiBold : Font.Normal
    leftPadding: 12
    rightPadding: 12
    topPadding: 0
    bottomPadding: 0
    implicitHeight: Theme.controlMinHeight
    implicitWidth: Math.max(92, contentItem.implicitWidth + leftPadding + rightPadding)
    Layout.preferredHeight: implicitHeight
    Layout.maximumHeight: implicitHeight
    hoverEnabled: true

    contentItem: Text {
        text: root.text
        font: root.font
        color: {
            if (!root.enabled)
                return root.colorScheme.text.disabled
            if (root.destructive)
                return root.colorScheme.text.onDanger
            if (root.emphasized)
                return root.colorScheme.text.onAccent
            return root.colorScheme.text.primary
        }
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: HoverChrome {
        id: chrome
        baseColor: !root.enabled ? root.colorScheme.background.elevated
                   : root.destructive ? root.colorScheme.danger.primary
                   : root.emphasized ? root.colorScheme.accent.primary
                   : root.colorScheme.background.elevated
        stateColors: root.destructive ? root.colorScheme.dangerState
                   : root.emphasized ? root.colorScheme.accentState
                   : root.colorScheme.buttonState
        selected: root.selected || root.checked
        hovered: root.hovered
        pressed: root.down
        focused: root.visualFocus
    }
}
