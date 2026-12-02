pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.impl as ControlsImpl
import QtQuick.Effects
import QtQuick.Layouts
import QtQuick.Window
import MiaCode.UI

Item {
    id: root

    required property var documentSession

    readonly property var shortcuts: root.Window.window && root.Window.window.applicationContext
        ? root.Window.window.applicationContext.shortcuts : null
    readonly property string displayTitle: {
        const metaTitle = root.documentSession ? root.documentSession.metadataTitle.trim() : ""
        if (metaTitle.length > 0)
            return metaTitle
        return root.documentSession ? root.documentSession.documentTitle : ""
    }
    readonly property string displayArtist: root.documentSession
        ? root.documentSession.metadataArtist.trim() : ""
    readonly property url coverSource: root.documentSession
        ? root.documentSession.metadataCoverSource : ""
    readonly property bool hasDifficulties: root.documentSession
        && root.documentSession.difficulties.length > 0

    function splitShortcutTokens(text) {
        if (!text || text.length === 0)
            return []
        if (text.indexOf("+") >= 0) {
            return text.split("+").map(part => part.trim()).filter(part => part.length > 0)
        }
        // macOS native sequences concatenate modifier symbols (⌃⌥⇧⌘) directly before the key.
        const tokens = []
        let rest = text
        while (rest.length > 0 && "⌃⌥⇧⌘".indexOf(rest[0]) >= 0) {
            tokens.push(rest[0])
            rest = rest.slice(1)
        }
        if (rest.length > 0)
            tokens.push(rest)
        return tokens
    }

    readonly property var shortcutHints: {
        if (!root.shortcuts)
            return []
        // Subscribe to shortcut edits so displayed keycaps track user changes.
        const rev = root.shortcuts.revision
        void rev
        const rows = [
            {
                icon: Qt.resolvedUrl("icons/folder-open.svg"),
                label: qsTrId("action.open"),
                keyText: root.shortcuts.displayText("file.open", "Ctrl+Shift+O")
            },
            {
                icon: Qt.resolvedUrl("icons/save.svg"),
                label: qsTrId("action.save"),
                keyText: root.shortcuts.standardDisplayText(StandardKey.Save)
            },
            {
                icon: Qt.resolvedUrl("icons/search.svg"),
                label: qsTrId("metadata.find"),
                keyText: root.shortcuts.standardDisplayText(StandardKey.Find)
            },
            {
                icon: Qt.resolvedUrl("icons/play.svg"),
                label: qsTrId("shortcut.preview.play_pause_global"),
                keyText: root.shortcuts.displayText("preview.play_pause_global", "Ctrl+Shift+X")
            },
            {
                icon: Qt.resolvedUrl("icons/arrow-down.svg"),
                label: qsTrId("action.preview_speed_down"),
                keyText: root.shortcuts.displayText("preview.speed_down", "Ctrl+O")
            },
            {
                icon: Qt.resolvedUrl("icons/arrow-up.svg"),
                label: qsTrId("action.preview_speed_up"),
                keyText: root.shortcuts.displayText("preview.speed_up", "Ctrl+P")
            }
        ]
        return rows.map(row => ({
            icon: row.icon,
            label: row.label,
            tokens: root.splitShortcutTokens(row.keyText)
        })).filter(row => row.tokens.length > 0)
    }

    component KeyCap: Rectangle {
        required property string keyText

        implicitWidth: Math.max(22, capLabel.implicitWidth + 10)
        implicitHeight: 22
        radius: Theme.smallControlRadius
        color: Theme.colors.background.elevated
        border.width: 1 / Screen.devicePixelRatio
        border.color: Theme.floatingBorderColor

        Text {
            id: capLabel
            anchors.centerIn: parent
            text: parent.keyText
            color: Theme.colors.text.secondary
            font.family: Theme.uiFont
            font.pixelSize: Theme.secondaryFontSize
        }
    }

    ColumnLayout {
        anchors.centerIn: parent
        width: Math.min(360, Math.max(220, parent.width - 48))
        spacing: 8

        Rectangle {
            id: coverFrame
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 96
            Layout.preferredHeight: 96
            Layout.bottomMargin: 6
            radius: Theme.workspaceRadius
            color: Theme.colors.background.control

            ControlsImpl.IconImage {
                anchors.centerIn: parent
                width: 28
                height: 28
                visible: coverImage.status !== Image.Ready
                source: Qt.resolvedUrl("icons/image.svg")
                sourceSize: Theme.iconSourceSize(28, 28)
                color: Theme.colors.text.disabled
            }

            Image {
                id: coverImage
                anchors.fill: parent
                source: root.coverSource
                sourceSize: Qt.size(192, 192)
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                visible: false
            }

            Rectangle {
                id: coverMask
                anchors.fill: parent
                radius: coverFrame.radius
                visible: false
                layer.enabled: true
            }

            MultiEffect {
                anchors.fill: parent
                visible: coverImage.status === Image.Ready
                source: coverImage
                maskEnabled: true
                maskSource: coverMask
                maskThresholdMin: 0.5
                maskSpreadAtMin: 1.0
            }

            Rectangle {
                anchors.fill: parent
                radius: coverFrame.radius
                color: "transparent"
                border.width: 1 / Screen.devicePixelRatio
                border.color: Theme.separatorColor
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.displayTitle.length > 0
            text: root.displayTitle
            color: Theme.colors.text.heading
            font.family: Theme.uiFont
            font.pixelSize: 18
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
        }

        Text {
            Layout.fillWidth: true
            visible: root.displayArtist.length > 0
            text: root.displayArtist
            color: Theme.colors.text.secondary
            font.family: Theme.uiFont
            font.pixelSize: Theme.uiFontSize
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
        }

        Text {
            Layout.fillWidth: true
            Layout.topMargin: 4
            text: root.hasDifficulties
                ? qsTrId("qml.open_metadata_or_a_difficulty_from_the_sidebar")
                : qsTrId("qml.open_chart_info_or_add_a_difficulty")
            color: Theme.colors.text.disabled
            font.family: Theme.uiFont
            font.pixelSize: Theme.secondaryFontSize
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }

        ColumnLayout {
            visible: root.shortcutHints.length > 0
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: Math.min(260, parent.width)
            Layout.topMargin: 18
            spacing: 8

            Repeater {
                model: root.shortcutHints
                delegate: RowLayout {
                    id: shortcutRow
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 12

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 8

                        ControlsImpl.IconImage {
                            Layout.preferredWidth: 14
                            Layout.preferredHeight: 14
                            Layout.alignment: Qt.AlignVCenter
                            source: shortcutRow.modelData.icon
                            sourceSize: Theme.iconSourceSize(14, 14)
                            color: Theme.colors.text.disabled
                        }

                        Text {
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                            text: shortcutRow.modelData.label
                            color: Theme.colors.text.secondary
                            font.family: Theme.uiFont
                            font.pixelSize: Theme.secondaryFontSize
                            horizontalAlignment: Text.AlignLeft
                            elide: Text.ElideRight
                        }
                    }

                    Row {
                        Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                        spacing: 4

                        Repeater {
                            model: shortcutRow.modelData.tokens
                            delegate: KeyCap {
                                required property string modelData
                                keyText: modelData
                            }
                        }
                    }
                }
            }
        }
    }
}
