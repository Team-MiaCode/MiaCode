pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MiaCode.UI

AppStickyPopup {
    id: root

    required property ChartLibraryModel sourceModel
    required property bool hasSearch
    signal clearRequested()
    readonly property bool filtering: sourceModel.selectedDifficulties.length > 0 || sourceModel.selectedLevels.length > 0
    readonly property var difficulties: [qsTrId("library.difficulty.1"), qsTrId("library.difficulty.2"),
        qsTrId("library.difficulty.3"), qsTrId("library.difficulty.4"), qsTrId("library.difficulty.5"),
        qsTrId("library.difficulty.6"), qsTrId("library.difficulty.7")]
    minimumWidth: sourceModel.levels.length > 0 ? 270 : 166

    function updated(values, value, selected) {
        return selected ? [...values, value] : values.filter(entry => entry !== value)
    }

    component SectionTitle: Label {
        leftPadding: 12
        verticalAlignment: Text.AlignVCenter
        font.family: Theme.uiFont
        font.pixelSize: Theme.secondaryFontSize
        color: Theme.colors.text.secondary
        Layout.preferredHeight: Theme.compactControlHeight
    }

    contentItem: ColumnLayout {
        spacing: 0

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: 4
            rowSpacing: 0

            SectionTitle {
                text: qsTrId("library.difficulty")
            }
            SectionTitle {
                visible: levelList.visible
                text: qsTrId("qml.level")
            }
            Column {
                id: difficultyList
                Layout.row: 1
                Layout.column: 0
                Layout.fillWidth: true
                Layout.minimumWidth: 146

                Repeater {
                    model: root.difficulties
                    delegate: AppMenuItem {
                        objectName: "chartLibraryDifficultyOption"
                        required property int index
                        required property string modelData
                        width: difficultyList.width
                        focusPolicy: Qt.StrongFocus
                        text: modelData
                        difficultyId: index + 1
                        checkable: true
                        checked: root.sourceModel.selectedDifficulties.includes(difficultyId)
                        onToggled: root.sourceModel.setFilters(
                            root.updated(root.sourceModel.selectedDifficulties, difficultyId, checked),
                            root.sourceModel.selectedLevels)
                    }
                }
            }
            ListView {
                id: levelList
                objectName: "chartLibraryLevels"
                Layout.row: 1
                Layout.column: 1
                Layout.preferredWidth: 96
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: count > 0
                clip: true
                model: root.sourceModel.levels
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: AppScrollBar {}
                delegate: AppMenuItem {
                    objectName: "chartLibraryLevelOption"
                    required property string modelData
                    width: levelList.width - 6
                    focusPolicy: Qt.StrongFocus
                    text: modelData.replace(/&/g, "&&")
                    tooltip: modelData
                    checkable: true
                    checked: root.sourceModel.selectedLevels.includes(modelData)
                    onToggled: root.sourceModel.setFilters(root.sourceModel.selectedDifficulties,
                        root.updated(root.sourceModel.selectedLevels, modelData, checked))
                }
            }
        }
        AppMenuSeparator { Layout.fillWidth: true }
        AppMenuItem {
            objectName: "chartLibraryClearFilters"
            Layout.fillWidth: true
            focusPolicy: Qt.StrongFocus
            text: qsTrId("library.clear_filters")
            enabled: root.filtering || root.hasSearch
            onTriggered: root.clearRequested()
        }
    }
}
