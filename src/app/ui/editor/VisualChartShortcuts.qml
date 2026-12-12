pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiaCode.UI

AppDialog {
    id: guide
    objectName: "visualShortcutsDialog"
    title: qsTrId("visual.guide_title")
    preferredWidth: 494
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

    component GuideSection: ColumnLayout {
        id: section
        required property string title
        required property var rows
        width: parent ? parent.width : 0
        spacing: 4
        Text {
            color: Theme.colors.text.heading
            text: section.title
            font.family: Theme.uiFont
            font.pixelSize: Theme.secondaryFontSize
            font.weight: Font.DemiBold
            Layout.bottomMargin: 3
        }
        Repeater {
            model: section.rows
            delegate: RowLayout {
                id: entry
                required property var modelData
                Layout.fillWidth: true
                spacing: 10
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
                        delegate: Rectangle {
                            required property string modelData
                            height: 22
                            width: Math.max(height, keyText.implicitWidth + 12)
                            radius: Theme.compactControlRadius
                            color: Theme.colors.background.elevated
                            border.color: Theme.colors.border.control
                            Text {
                                id: keyText
                                anchors.centerIn: parent
                                text: parent.modelData
                                color: Theme.colors.text.active
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.compactFontSize
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                }
            }
        }
    }

    body: Column {
        id: sheet
        spacing: 14
        GuideSection {
            title: qsTrId("visual.guide_tools")
            rows: [
                [qsTrId("visual.guide_toolkeys"), ["1", "2", "3", "4"]],
                [qsTrId("visual.guide_switch"), ["V"]],
                [qsTrId("visual.guide_box"), ["Shift", qsTrId("visual.guide_drag")]],
                [qsTrId("visual.guide_cancel"), ["Esc"]]
            ]
        }
        GuideSection {
            title: qsTrId("visual.guide_grid")
            rows: [
                [qsTrId("visual.guide_step"), ["↑", "↓", guide.wheel]],
                [qsTrId("visual.guide_div"), ["[", "]"]],
                [qsTrId("visual.guide_zoom"), [guide.command, guide.wheel]],
                [qsTrId("visual.guide_pan"), ["Shift", guide.wheel]],
                [qsTrId("visual.guide_home"), ["Home"]]
            ]
        }
        GuideSection {
            title: qsTrId("visual.guide_clip")
            rows: [
                [qsTrId("visual.guide_flags"), ["B", "X", "F"]],
                [qsTrId("visual.guide_all"), [guide.command, "A"]],
                [qsTrId("visual.guide_copy"), [guide.command, "C / X"]],
                [qsTrId("visual.guide_paste"), [guide.command, "V"]],
                [qsTrId("visual.guide_delete"), ["Del", qsTrId("visual.guide_right")]]
            ]
        }
    }
}
