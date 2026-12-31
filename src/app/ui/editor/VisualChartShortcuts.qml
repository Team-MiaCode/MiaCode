pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiaCode.UI

AppDialog {
    id: guide
    objectName: "visualShortcutsDialog"
    title: qsTrId("visual.guide_title")
    property string iconSkinRevision: ""
    preferredWidth: 720
    preferredHeight: header.implicitHeight + topPadding + bottomPadding + sheet.implicitHeight + 6
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    readonly property string command: Qt.platform.os === "osx" ? "⌘" : "Ctrl"
    readonly property string wheel: qsTrId("visual.guide_wheel")

    header: Item {
        implicitHeight: 44
        Text {
            anchors.left: parent.left
            anchors.leftMargin: Theme.dialogPadding
            anchors.verticalCenter: parent.verticalCenter
            text: guide.title
            font.family: Theme.uiFont
            font.pixelSize: Theme.headingFontSize
            font.weight: Font.DemiBold
            color: Theme.colors.text.heading
        }
        IconButton {
            anchors.right: parent.right
            anchors.rightMargin: Theme.panelPadding
            anchors.verticalCenter: parent.verticalCenter
            glyph: "×"
            Accessible.name: qsTrId("action.close")
            onClicked: guide.close()
        }
    }

    component KeyCap: Rectangle {
        id: cap
        required property string legend
        readonly property bool separator: legend === "+" || legend === "/"
        implicitHeight: 22
        implicitWidth: separator ? keyText.implicitWidth + 1 : Math.max(implicitHeight, keyText.implicitWidth + 11)
        radius: Theme.compactControlRadius
        color: separator ? "transparent" : Theme.colors.background.elevated
        border.width: separator ? 0 : 1
        border.color: Theme.colors.border.control
        Text {
            id: keyText
            anchors.centerIn: parent
            text: cap.legend
            color: cap.separator ? Theme.colors.text.secondary : Theme.colors.text.active
            font.family: Theme.uiFont
            font.pixelSize: Theme.compactFontSize
            font.weight: Font.DemiBold
        }
    }

    component GuideSection: ColumnLayout {
        id: section
        required property string title
        required property var rows
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.preferredWidth: 1
        Layout.alignment: Qt.AlignTop
        spacing: 4
        RowLayout {
            Layout.fillWidth: true
            Layout.bottomMargin: 3
            spacing: 10
            Text {
                color: Theme.colors.text.heading
                text: section.title
                font.family: Theme.uiFont
                font.pixelSize: Theme.uiFontSize
                font.weight: Font.DemiBold
            }
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.separatorColor
            }
        }
        Repeater {
            model: section.rows
            delegate: RowLayout {
                id: entry
                required property var modelData
                Layout.fillWidth: true
                spacing: 8
                Text {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: entry.modelData[0]
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: Theme.colors.text.primary
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.secondaryFontSize
                }
                Row {
                    spacing: 4
                    Repeater {
                        model: entry.modelData[1]
                        delegate: KeyCap {
                            required property string modelData
                            legend: modelData
                        }
                    }
                }
            }
        }
    }

    body: Column {
        id: sheet
        objectName: "visualShortcutSheet"
        readonly property bool wide: width >= 548
        spacing: 14
        GridLayout {
            width: sheet.width
            columns: sheet.width < 424 ? 2 : 4
            columnSpacing: 6
            rowSpacing: 4
            uniformCellWidths: true
            Repeater {
                model: ["Tap", "Hold", "Slide", "Touch"]
                delegate: Rectangle {
                    id: tool
                    required property int index
                    required property string modelData
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    implicitHeight: 36
                    radius: Theme.controlRadius
                    color: Theme.colors.background.control
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 8
                        anchors.rightMargin: 7
                        spacing: 6
                        Image {
                            objectName: "visualGuideTool_" + tool.modelData
                            Layout.preferredWidth: 19
                            Layout.preferredHeight: 19
                            source: "image://noteicon/" + tool.modelData.toLowerCase() + "?skin=" + guide.iconSkinRevision
                            fillMode: Image.PreserveAspectFit
                            mipmap: true
                        }
                        Text {
                            Layout.fillWidth: true
                            text: tool.modelData
                            color: Theme.colors.text.active
                            font.family: Theme.uiFont
                            font.pixelSize: Theme.secondaryFontSize
                            font.weight: Font.DemiBold
                        }
                        KeyCap { legend: String(tool.index + 1) }
                    }
                }
            }
        }
        GridLayout {
            width: sheet.width
            columns: sheet.wide ? 2 : 1
            uniformCellWidths: true
            rowSpacing: 14
            columnSpacing: 26
            GuideSection {
                title: qsTrId("visual.guide_tools")
                rows: [
                    [qsTrId("visual.guide_toolkeys"), ["4"]],
                    [qsTrId("visual.guide_switch"), ["V"]],
                    [qsTrId("visual.guide_box"), ["Shift", "+", qsTrId("visual.guide_drag")]],
                    [qsTrId("visual.guide_cancel"), ["Esc"]]
                ]
            }
            GuideSection {
                title: qsTrId("visual.guide_clip")
                rows: [
                    [qsTrId("visual.guide_flags"), ["B", "/", "X", "/", "F"]],
                    [qsTrId("visual.guide_all"), [guide.command, "+", "A"]],
                    [qsTrId("visual.guide_copy"), [guide.command, "+", "C", "/", guide.command, "+", "X"]],
                    [qsTrId("visual.guide_delete"), ["Del", "/", qsTrId("visual.guide_right")]]
                ]
            }
            GuideSection {
                title: qsTrId("visual.guide_grid")
                rows: [
                    [qsTrId("visual.guide_step"), ["↑", "/", "↓", "/", guide.wheel]],
                    [qsTrId("visual.guide_div"), ["[", "/", "]"]],
                    [qsTrId("visual.guide_zoom"), [guide.command, "+", guide.wheel]],
                    [qsTrId("visual.guide_pan"), ["Shift", "+", guide.wheel]],
                    [qsTrId("visual.guide_home"), ["Home"]]
                ]
            }
            GuideSection {
                title: qsTrId("visual.paste_preview")
                rows: [
                    [qsTrId("visual.guide_paste"), [guide.command, "+", "V"]],
                    [qsTrId("visual.guide_nudge"), ["↑", "/", "↓"]],
                    [qsTrId("visual.guide_confirm"), [qsTrId("visual.guide_click"), "/", "Enter"]],
                    [qsTrId("visual.guide_abort"), ["Esc", "/", qsTrId("visual.guide_right")]]
                ]
            }
        }
    }
}
