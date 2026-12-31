import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl as ControlsImpl
import MiaCode.UI

AbstractButton {
    id: root

    property url iconSource
    property url filledIconSource
    property string label: ""
    // Optional text glyph (e.g. "+" / "−") when no iconSource is set.
    property string glyph: ""
    property string tooltip
    property bool active: false
    property bool highlightWhenActive: true
    property bool compact: false
    property int iconWidth: compact ? 14 : 16
    property int iconHeight: compact ? 14 : 16
    property real cornerRadius: compact ? Theme.compactControlRadius : Theme.controlRadius
    property real highlightOutset: 0
    property alias backgroundFillsWidth: chrome.fillWidth
    property var stateColors: Theme.colors.buttonState
    property Item keyForwardTarget: null
    readonly property real horizontalInset: chrome.horizontalInset

    Keys.priority: Keys.BeforeItem
    Keys.forwardTo: root.keyForwardTarget ? [root.keyForwardTarget] : []

    readonly property real contentImplicitWidth: glyph.length > 0
        ? glyphLabel.implicitWidth
        : iconWidth + (label.length > 0 ? labelText.implicitWidth + contentRow.spacing : 0)
    implicitWidth: compact ? Theme.compactControlHeight : Math.max(Theme.controlMinHeight,
                            contentImplicitWidth
                            + 2 * (Theme.chromePadding + Theme.chromeInsetX))
    implicitHeight: compact ? Theme.compactControlHeight : Math.max(Theme.controlMinHeight,
                             (glyph.length > 0 ? glyphLabel.implicitHeight : iconHeight)
                             + 2 * (Theme.chromePadding + Theme.chromeInsetY))
    hoverEnabled: true
    focusPolicy: Qt.TabFocus
    Accessible.name: root.tooltip

    readonly property color defaultGlyphColor:
        !root.enabled
            ? Theme.colors.text.disabled
            : (root.highlightWhenActive && (root.active || root.checked))
                    || root.hovered || root.down || root.visualFocus
                ? Theme.colors.text.active
                : Theme.colors.text.secondary
    readonly property color glyphColor: root.defaultGlyphColor

    contentItem: Item {
        anchors.fill: parent
        transformOrigin: Item.Center
        scale: root.enabled && root.down && Theme.animationsEnabled ? 0.90 : 1.0

        Behavior on scale {
            enabled: Theme.animationsEnabled
            NumberAnimation { duration: Theme.iconPressDuration; easing.type: Easing.OutCubic }
        }

        Row {
            id: contentRow
            anchors.centerIn: parent
            spacing: 5
            visible: root.glyph.length === 0

            ControlsImpl.IconImage {
                anchors.verticalCenter: parent.verticalCenter
                width: root.iconWidth
                height: root.iconHeight
                source: (root.active || root.checked) && root.filledIconSource.toString().length > 0
                    ? root.filledIconSource : root.iconSource
                sourceSize: Theme.iconSourceSize(root.iconWidth, root.iconHeight)
                color: root.glyphColor
            }

            Text {
                id: labelText
                anchors.verticalCenter: parent.verticalCenter
                visible: root.label.length > 0
                text: root.label
                color: root.glyphColor
                font.family: Theme.uiFont
                font.pixelSize: Theme.uiFontSize
                verticalAlignment: Text.AlignVCenter
            }
        }

        Text {
            id: glyphLabel
            anchors.centerIn: parent
            visible: root.glyph.length > 0
            text: root.glyph
            color: root.glyphColor
            font.family: Theme.uiHeadingFont
            font.pixelSize: Theme.uiFontSize + 2
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    background: HoverChrome {
        id: chrome
        cornerRadius: root.cornerRadius
        highlightOutset: root.highlightOutset
        contentWidth: root.contentImplicitWidth
        contentHeight: Theme.controlHighlightHeight - 2 * Theme.chromePadding
        stateColors: root.stateColors
        selected: root.highlightWhenActive && (root.active || root.checked)
        hovered: root.hovered
        pressed: root.down
        focused: root.visualFocus
    }

    Tooltip {
        visible: root.hovered && root.tooltip.length > 0
        text: root.tooltip
    }
}
