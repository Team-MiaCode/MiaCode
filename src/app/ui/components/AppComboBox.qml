import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl as ControlsImpl
import QtQuick.Layouts
import QtQuick.Window
import MiaCode.UI

// Shared combo — geometry mirrors v1 dialogComboBoxStyleSheet (QML Popup, no Win11 chrome).
ComboBox {
    id: root

    property bool compact: false
    property color backgroundColor: Theme.colors.background.elevated
    property bool outlined: false
    // Only choices with an explicit font family preview it.
    property string fontFamilyRole: ""
    property var labelWidths: null
    // Custom fonts missing a PostScript name can render blank in Qt's
    // distance-field glyph cache; native rendering avoids dropping them.
    readonly property int optionRenderType: root.fontFamilyRole ? Text.NativeRendering : Text.QtRendering

    function optionFamily(index) {
        if (root.fontFamilyRole && root.model && index >= 0 && index < root.count)
            return root.model[index][root.fontFamilyRole] || Theme.uiFont
        return Theme.uiFont
    }

    function optionFont(index) {
        return root.fontFamilyRole ? Qt.font({ family: root.optionFamily(index),
                                              pixelSize: root.font.pixelSize,
                                              weight: root.font.weight }) : root.font
    }

    font.family: root.optionFamily(root.currentIndex)
    font.pixelSize: root.compact ? Theme.secondaryFontSize : Theme.uiFontSize
    implicitHeight: Theme.controlMinHeight
    Layout.preferredHeight: implicitHeight
    Layout.maximumHeight: implicitHeight
    leftPadding: 10
    rightPadding: 28
    hoverEnabled: true

    readonly property FontMetrics optionMetrics: FontMetrics {}

    contentItem: Text {
        leftPadding: 0
        rightPadding: 0
        text: root.displayText
        font: root.font
        renderType: root.optionRenderType
        color: root.enabled ? Theme.colors.text.active : Theme.colors.text.disabled
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    indicator: ControlsImpl.IconImage {
        x: root.width - width - 8
        y: root.topPadding + (root.availableHeight - height) / 2
        width: 12
        height: 12
        rotation: root.popup.visible ? 180 : 0
        Behavior on rotation {
            enabled: Theme.animationsEnabled
            NumberAnimation { duration: Theme.stateTransitionDuration; easing.type: Easing.OutCubic }
        }
        source: Qt.resolvedUrl("icons/chevron-down.svg")
        sourceSize: Theme.iconSourceSize(12, 12)
        color: !root.enabled ? Theme.colors.text.disabled
            : (root.hovered || root.popup.visible || root.visualFocus) ? Theme.colors.text.active : Theme.colors.text.secondary
    }

    background: HoverChrome {
        fillWidth: true
        highlightOutset: 0
        contentHeight: Theme.controlHighlightHeight - 2 * Theme.chromePadding
        baseColor: !root.enabled ? Theme.colors.background.controlDisabled : root.backgroundColor
        stateColors: Theme.colors.buttonState
        selected: root.popup.visible
        hovered: root.hovered
        pressed: root.down
        focused: root.visualFocus
        borderWidth: 1 / root.Screen.devicePixelRatio
        borderColor: root.enabled && (root.visualFocus || root.popup.visible)
            ? Theme.colors.accent.primary
            : root.outlined
                ? (root.enabled && root.hovered ? Theme.colors.border.control : Theme.colors.border.normal)
                : Theme.floatingBorderColor
    }

    delegate: ChromeRow {
        stateColors: Theme.colors.popupState
        id: itemDelegate
        width: ListView.view ? ListView.view.width : root.width
        height: 28
        highlighted: root.highlightedIndex === index
        text: root.textAt(index)
        labelFont: root.optionFont(index)
        labelRenderType: root.optionRenderType
    }

    popup: AppDropdownPanel {
        property real optionWidth: 0

        y: root.height + 2
        implicitWidth: Math.max(root.width, 100, optionWidth + leftPadding + rightPadding)
        width: Overlay.overlay
            ? Math.min(implicitWidth, Math.max(0, Overlay.overlay.width - 2 * margins))
            : implicitWidth
        implicitHeight: Math.min(contentItem.implicitHeight + topPadding + bottomPadding, 260)
        height: Overlay.overlay
            ? Math.min(implicitHeight, Math.max(0, Overlay.overlay.height - 2 * margins))
            : implicitHeight

        onAboutToShow: {
            let widest = 0
            // The editor font catalog measures labels off the GUI thread.
            const widths = root.labelWidths ? root.labelWidths() : null
            for (let i = 0; i < root.count; ++i) {
                const text = root.textAt(i)
                const advance = widths ? widths[text] : undefined
                if (Number.isFinite(advance)) {
                    widest = Math.max(widest, advance)
                    continue
                }
                root.optionMetrics.font = root.optionFont(i)
                widest = Math.max(widest, root.optionMetrics.advanceWidth(text))
            }
            optionWidth = Math.ceil(widest) + 2 * Theme.rowPaddingX
        }

        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: root.popup.visible ? root.delegateModel : null
            currentIndex: root.highlightedIndex
            ScrollIndicator.vertical: ScrollIndicator {}
        }
    }
}
