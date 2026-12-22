import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts
import MiaCode.UI

AppDialog {
    id: root

    required property var preferencesModel
    required property var previewSettings
    required property var shortcuts
    required property var preferences
    required property var appBackground
    property var updateService: null

    signal updateRequested()
    signal completionSettingsClosed()
    property string requestedCompletionGroup: ""
    property bool returnToEditor: false

    function openCompletionSettings(group) {
        root.requestedCompletionGroup = group
        root.returnToEditor = true
        root.open()
    }
    function setEditorScrollPosition(position) {
        const flickable = editorViewport.scrollViewport
        if (!flickable) return
        const minimum = flickable.originY
        const maximum = minimum + Math.max(0, flickable.contentHeight - flickable.height)
        flickable.contentY = Math.max(minimum, Math.min(position, maximum))
    }
    function clampEditorScroll() {
        const flickable = editorViewport.scrollViewport
        if (flickable) root.setEditorScrollPosition(flickable.contentY)
    }
    function scrollCompletionBy(distance) {
        root.setEditorScrollPosition(editorViewport.scrollViewport.contentY + distance)
    }
    function releaseCompletionInputFocus() {
        completionCustomizer.releaseInputFocus()
    }
    function ensureCompletionItemVisible(item, alignment) {
        if (alignment === "top") {
            completionCustomizer.ensureContentLayout()
            editorSettingsColumn.ensurePolished()
            editorViewport.ensurePolished()
            editorViewport.scrollViewport.ensurePolished()
        }
        const flickable = editorViewport.scrollViewport
        const position = item.mapToItem(flickable.contentItem, 0, 0)
        const visibleHeight = flickable.height
        let target = flickable.contentY
        if (alignment === "top") {
            editorViewport.completionAlignmentY = position.y
            editorViewport.completionTopAligned = true
            editorViewport.ensurePolished()
            flickable.ensurePolished()
            target = position.y
        } else {
            const itemHeight = Math.min(item.height, visibleHeight)
            if (position.y < target) target = position.y
            else if (position.y + itemHeight > target + visibleHeight)
                target = position.y + itemHeight - visibleHeight
        }
        root.setEditorScrollPosition(target)
    }
    Component.onCompleted: root.preferencesModel.prepareEditorFonts()

    onOpened: {
        if (root.requestedCompletionGroup.length > 0) {
            root.currentPageIndex = root.pageIds.indexOf("editor")
            completionCustomizer.openGroup(root.requestedCompletionGroup)
        }
    }
    onAboutToHide: {
        root.releaseCompletionInputFocus()
        root.preferencesModel.finishCompletionEditing()
    }
    onClosed: {
        root.requestedCompletionGroup = ""
        if (root.returnToEditor) {
            root.returnToEditor = false
            root.completionSettingsClosed()
        }
    }

    title: qsTrId("dialog.preferences.title")
    preferredWidth: 960
    preferredHeight: Theme.dialogHeight + 140
    leftPadding: 0
    rightPadding: 0
    topPadding: 0
    bottomPadding: 0
    header: null
    footer: null

    property int currentPageIndex: 0
    property int versionTapCount: 0
    property string capturingId: ""
    property int capturedModifier: 0
    onCapturingIdChanged: capturedModifier = 0

    Connections {
        target: root.preferencesModel
        function onInterfaceChanged() {
            if (root.visible)
                root.refreshShortcuts()
        }
    }

    Binding {
        target: root.shortcuts
        property: "captureActive"
        value: root.visible && root.capturingId.length > 0
    }
    property var shortcutRows: []
    property string shortcutNotice: ""
    property bool shortcutNoticeWarning: false
    property string shortcutQuery: ""
    readonly property bool hasModifiedShortcuts: root.shortcutRows.some(row => !row.isDefault)
    readonly property var filteredShortcutRows: {
        const q = root.shortcutQuery.trim().toLowerCase()
        if (q.length === 0)
            return root.shortcutRows
        return root.shortcutRows.filter(row => {
            const label = root.shortcutLabel(row).toLowerCase()
            const group = (row.group || "").toLowerCase()
            const binding = (row.shortcutText || "").toLowerCase()
            return label.indexOf(q) >= 0 || group.indexOf(q) >= 0 || binding.indexOf(q) >= 0
        })
    }
    // The map is built in C++ with qtTrId, so QML retranslation cannot see its
    // dependencies. Read languageToken first to rebuild it after a switch.
    readonly property var aboutInfo: {
        root.preferencesModel.languageToken
        return root.preferences.aboutInfo()
    }
    readonly property real sidebarWidth: root.width < 650 ? 140 : 180
    readonly property int settingsRowHeight: Theme.controlMinHeight + 10
    readonly property int settingsLabelWidth: root.width < 650 ? 120 : 140
    readonly property int sectionSpacing: 2 * Theme.settingsRowSpacing
    readonly property var pageIds: ["interface", "editor", "background", "performance", "shortcuts", "about"]
    readonly property var pageTitles: [
        qsTrId("qml.interface"), qsTrId("dialog.preferences.editor_group"),
        qsTrId("dialog.preferences.background_group"), qsTrId("dialog.preferences.performance_group"),
        qsTrId("dialog.preferences.shortcuts_group"),
        qsTrId("action.about")
    ]

    onCurrentPageIndexChanged: {
        root.capturingId = ""
        root.releaseCompletionInputFocus()
        if (root.currentPageIndex !== root.pageIds.indexOf("editor"))
            completionCustomizer.expanded = false
    }
    onAboutToShow: {
        root.preferencesModel.prepareEditorFonts()
        root.versionTapCount = 0
        root.capturingId = ""
        root.shortcutQuery = ""
        root.shortcutNotice = ""
        root.shortcutNoticeWarning = false
        completionCustomizer.expanded = false
        root.refreshShortcuts()
    }

    function openPage(pageId) {
        root.currentPageIndex = root.pageIds.indexOf(pageId)
        root.open()
    }

    function focusPage(index) {
        root.currentPageIndex = (index + root.pageIds.length) % root.pageIds.length
        const button = root.currentPageIndex === root.pageIds.length - 1
            ? aboutButton : navigation.itemAt(root.currentPageIndex)
        button.forceActiveFocus(Qt.TabFocusReason)
    }

    function shortcutGroup(id) {
        switch (id.split(".")[0]) {
        case "ui": return qsTrId("qml.interface")
        case "transform": return qsTrId("dialog.preferences.group.chart_transforms")
        case "preview": return qsTrId("dialog.preferences.group.playback")
        case "timeline": return qsTrId("dialog.preferences.group.timeline")
        case "editor": return qsTrId("dialog.preferences.editor_group")
        default: return qsTrId("dialog.preferences.shortcuts_group")
        }
    }

    function refreshShortcuts() {
        const keepY = shortcutList.contentY
        root.shortcutRows = root.shortcuts.editableShortcuts().map(row =>
            Object.assign({group: root.shortcutGroup(row.id)}, row))
        shortcutList.contentY = Math.max(
            0, Math.min(keepY, Math.max(0, shortcutList.contentHeight - shortcutList.height)))
    }

    function shortcutLabel(row) {
        const translated = qsTrId(row.labelKey)
        return translated.length > 0 && translated !== row.labelKey ? translated : row.labelFallback
    }

    function splitShortcutTokens(text) {
        if (!text || text.length === 0)
            return []
        if (text.indexOf("+") >= 0) {
            // Preserve a literal "+" key at the end of a binding (e.g. "Ctrl++" or "⌘++").
            const trailingPlus = text.endsWith("++")
            const body = trailingPlus ? text.slice(0, -1) : text
            const parts = body.split("+").map(part => part.trim()).filter(part => part.length > 0)
            if (trailingPlus)
                parts.push("+")
            return parts
        }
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

    // Assigning a binding takes it from other commands; name where it moved from and to.
    function applyShortcutChange(id, change) {
        const before = root.shortcutRows
        change()
        root.refreshShortcuts()
        const released = root.shortcutRows.filter(row => row.shortcutText.length === 0
            && before.some(old => old.id === row.id && old.shortcutText.length > 0))
        const target = root.shortcutRows.find(row => row.id === id)
        root.shortcutNoticeWarning = false
        root.shortcutNotice = released.length === 0 || !target ? ""
            : qsTrId("qml.shortcut_moved").arg(target.shortcutText)
                .arg(released.map(root.shortcutLabel).join(" / ")).arg(root.shortcutLabel(target))
    }

    component PreferenceGroup: SettingsSection {
        Layout.fillWidth: true
        showDivider: false
        titleFontSize: Theme.uiFontSize + 1
        spacing: 12
        rowSpacing: 6
    }

    component PreferencePage: ScrollView {
        id: page
        default property alias fields: fieldColumn.data
        contentWidth: availableWidth
        rightPadding: pageScrollBar.width + 4
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ScrollBar.vertical: AppScrollBar {
            id: pageScrollBar
            parent: page
            x: page.width - width
            y: page.topPadding
            height: page.availableHeight
        }

        ColumnLayout {
            id: fieldColumn
            width: page.availableWidth
            spacing: root.sectionSpacing
        }
    }

    component PreferenceCombo: LabeledCombo {
        Layout.minimumHeight: root.settingsRowHeight
        labelWidth: root.settingsLabelWidth
    }

    component PreferenceSlider: LabeledSlider {
        Layout.minimumHeight: root.settingsRowHeight
        labelWidth: root.settingsLabelWidth
    }

    component PreferenceSwitch: AppSwitch {
        Layout.fillWidth: true
        Layout.minimumHeight: root.settingsRowHeight
        indicatorOnRight: true
    }

    component NavigationButton: ChromeRow {
        id: navigationButton
        required property int pageIndex
        Layout.fillWidth: true
        implicitHeight: root.settingsRowHeight
        selected: root.currentPageIndex === navigationButton.pageIndex
        text: root.pageTitles[navigationButton.pageIndex]
        labelFont: Qt.font({
            family: Theme.uiFont,
            pixelSize: Theme.uiFontSize,
            weight: navigationButton.selected ? Font.DemiBold : Font.Normal
        })
        Accessible.role: Accessible.PageTab
        Accessible.name: navigationButton.text
        Accessible.selected: navigationButton.selected
        onClicked: root.currentPageIndex = navigationButton.pageIndex
        Keys.onUpPressed: root.focusPage(navigationButton.pageIndex - 1)
        Keys.onDownPressed: root.focusPage(navigationButton.pageIndex + 1)
        Keys.onPressed: event => {
            if (event.key === Qt.Key_Home) {
                root.focusPage(0)
                event.accepted = true
            } else if (event.key === Qt.Key_End) {
                root.focusPage(root.pageIds.length - 1)
                event.accepted = true
            }
        }
    }

    component ShortcutKeyCap: Rectangle {
        required property string keyText
        property bool modified: false

        implicitWidth: Math.max(24, capText.implicitWidth + 12)
        implicitHeight: 22
        radius: Theme.smallControlRadius
        color: Theme.colors.background.elevated
        border.width: 1 / Screen.devicePixelRatio
        border.color: modified ? Theme.colors.accent.primary : Theme.floatingBorderColor

        Text {
            id: capText
            anchors.centerIn: parent
            text: parent.keyText
            color: parent.modified ? Theme.colors.accent.primary : Theme.colors.text.primary
            font.family: Theme.uiFont
            font.pixelSize: Theme.secondaryFontSize
        }
    }

    component AboutInfoLabel: Text {
        Layout.preferredWidth: root.settingsLabelWidth
        color: Theme.colors.text.secondary
        font.family: Theme.uiFont
        font.pixelSize: Theme.uiFontSize
    }

    component AboutInfoValue: TextEdit {
        Layout.fillWidth: true
        readOnly: true
        selectByMouse: true
        color: Theme.colors.text.primary
        selectionColor: Theme.colors.state.textSelection
        selectedTextColor: Theme.colors.text.active
        font.family: Theme.uiFont
        font.pixelSize: Theme.uiFontSize
        wrapMode: TextEdit.Wrap
    }

    component AboutLinkText: AbstractButton {
        id: linkButton
        required property string linkLabel
        required property string displayUrl
        required property string linkUrl

        Layout.alignment: Qt.AlignLeft | Qt.AlignVCenter
        padding: 0
        hoverEnabled: true
        focusPolicy: Qt.TabFocus
        Accessible.role: Accessible.Link
        Accessible.name: linkButton.linkLabel + " " + linkButton.displayUrl
        onClicked: Qt.openUrlExternally(linkButton.linkUrl)

        HoverHandler { cursorShape: Qt.PointingHandCursor }

        background: null

        contentItem: Text {
            text: linkButton.displayUrl
            color: Theme.colors.accent.primary
            opacity: linkButton.down ? 0.72 : 1.0
            font.family: Theme.uiFont
            font.pixelSize: Theme.uiFontSize
            font.underline: linkButton.hovered || linkButton.visualFocus
        }
    }

    background: FloatingCard {
        id: dialogSurface
        popup: root
        largeSurface: true
        tintDelegate: Item {
            readonly property real tintOpacity: dialogSurface.materialActive ? Theme.dialogTintOpacity : 1
            readonly property color sidebarTint: Theme.colors.background.surface
            readonly property color panelTint: Theme.colors.background.panel

            Rectangle {
                width: root.sidebarWidth
                height: parent.height
                topLeftRadius: Theme.popupRadius
                bottomLeftRadius: Theme.popupRadius
                color: Qt.rgba(parent.sidebarTint.r, parent.sidebarTint.g,
                               parent.sidebarTint.b, parent.tintOpacity)
            }
            Rectangle {
                x: root.sidebarWidth
                width: parent.width - x
                height: parent.height
                topRightRadius: Theme.popupRadius
                bottomRightRadius: Theme.popupRadius
                color: Qt.rgba(parent.panelTint.r, parent.panelTint.g,
                               parent.panelTint.b, parent.tintOpacity)
            }
        }
    }

    contentItem: RowLayout {
        id: preferencesBody
        spacing: 0

        TapHandler {
            parent: preferencesBody
            enabled: root.visible
            acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
            gesturePolicy: TapHandler.DragThreshold
            onPressedChanged: {
                if (pressed)
                    completionCustomizer.releaseInputFocusOutside(preferencesBody, point.position)
            }
        }

        Item {
            Layout.preferredWidth: root.sidebarWidth
            Layout.fillHeight: true

            Rectangle {
                anchors.right: parent.right
                width: 1 / Screen.devicePixelRatio
                height: parent.height
                color: Theme.separatorColor
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: 10
                anchors.rightMargin: 10
                anchors.topMargin: 24
                anchors.bottomMargin: 24
                spacing: 4

                Repeater {
                    id: navigation
                    model: root.pageIds.length - 1
                    delegate: NavigationButton {
                        required property int index
                        pageIndex: index
                    }
                }
                Item { Layout.fillHeight: true }
                NavigationButton {
                    id: aboutButton
                    objectName: "preferencesAboutButton"
                    pageIndex: root.pageIds.length - 1
                }
                Text {
                    objectName: "preferencesVersion"
                    Layout.fillWidth: true
                    Layout.leftMargin: Theme.rowPaddingX
                    Layout.rightMargin: Theme.rowPaddingX
                    Layout.topMargin: -3
                    text: qsTrId("about.version").arg(root.aboutInfo.version)
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.captionFontSize
                    color: Theme.colors.text.secondary
                    opacity: 0.6
                    wrapMode: Text.WordWrap
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: root.width < 650 ? 18 : 32
            Layout.rightMargin: root.width < 650 ? 18 : 32
            Layout.topMargin: 24
            Layout.bottomMargin: 24
            spacing: root.sectionSpacing

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.settingsRowSpacing

                Text {
                    Layout.fillWidth: true
                    text: root.pageTitles[root.currentPageIndex]
                    font.family: Theme.uiHeadingFont
                    font.pixelSize: Theme.uiFontSize + 8
                    font.weight: Font.DemiBold
                    color: Theme.colors.text.heading
                    elide: Text.ElideRight
                }
                IconButton {
                    objectName: "preferencesCloseButton"
                    iconSource: Qt.resolvedUrl("icons/close.svg")
                    tooltip: qsTrId("action.close")
                    onClicked: root.reject()
                }
            }

            AppTabPages {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: root.currentPageIndex

                PreferencePage {
                    PreferenceGroup {
                        title: qsTrId("dialog.preferences.group.appearance")
                        first: true

                        PreferenceCombo {
                            objectName: "preferencesUiScaleCombo"
                            label: qsTrId("dialog.preferences.ui_scale")
                            options: root.preferencesModel.uiScaleOptions
                            currentValue: root.preferencesModel.uiScalePercent
                            onPicked: value => root.preferencesModel.uiScalePercent = value
                        }

                        PreferenceCombo {
                            objectName: "preferencesThemeModeCombo"
                            label: qsTrId("dialog.preferences.theme.mode")
                            options: root.preferencesModel.themeModeOptions
                            currentValue: root.preferencesModel.themeModeToken
                            onPicked: value => root.preferencesModel.themeModeToken = value
                        }

                        ThemePicker {
                            id: palettePicker
                            objectName: "preferencesThemePicker"
                            darkPalette: Theme.darkTheme
                            label: ""
                            options: root.preferencesModel.themePaletteOptions
                            currentValue: darkPalette ? root.preferencesModel.darkThemeToken
                                : root.preferencesModel.lightThemeToken
                            onPicked: value => {
                                if (palettePicker.darkPalette)
                                    root.preferencesModel.darkThemeToken = value
                                else
                                    root.preferencesModel.lightThemeToken = value
                            }
                        }
                    }

                    PreferenceGroup {
                        title: qsTrId("dialog.preferences.group.workspace")
                        Layout.topMargin: 6

                        PreferenceCombo {
                            objectName: "preferencesLanguageCombo"
                            label: qsTrId("dialog.preferences.language")
                            options: root.preferencesModel.languageOptions
                            currentValue: root.preferencesModel.languageToken
                            onPicked: function(value) {
                                root.preferencesModel.languageToken = value
                                root.refreshShortcuts()
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 5

                            Text {
                                Layout.preferredWidth: root.settingsLabelWidth
                                Layout.alignment: Qt.AlignTop
                                Layout.topMargin: Math.round((Theme.controlMinHeight - implicitHeight) / 2)
                                text: qsTrId("dialog.preferences.sidebar_mode")
                                color: Theme.colors.text.secondary
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.uiFontSize
                                wrapMode: Text.WordWrap
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.topMargin: Theme.chromeInsetY
                                spacing: 12

                                SidebarModeCard {
                                    objectName: "preferencesStandardSidebarCard"
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: 200
                                    classic: false
                                    selected: !root.preferences.efficientSidebarEnabled
                                    onClicked: root.preferences.efficientSidebarEnabled = false
                                }
                                SidebarModeCard {
                                    objectName: "preferencesClassicSidebarCard"
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: 200
                                    classic: true
                                    selected: root.preferences.efficientSidebarEnabled
                                    onClicked: root.preferences.efficientSidebarEnabled = true
                                }
                                Item { Layout.fillWidth: true }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 5

                            Text {
                                Layout.preferredWidth: root.settingsLabelWidth
                                Layout.alignment: Qt.AlignTop
                                Layout.topMargin: Math.round((Theme.controlMinHeight - implicitHeight) / 2)
                                text: qsTrId("dialog.preferences.interface_layout")
                                color: Theme.colors.text.secondary
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.uiFontSize
                                wrapMode: Text.WordWrap
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.topMargin: Theme.chromeInsetY
                                spacing: 12

                                PreviewPositionCard {
                                    objectName: "preferencesPreviewRightCard"
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: 200
                                    previewOnLeft: false
                                    selected: !root.preferencesModel.previewOnLeft
                                    onClicked: root.preferencesModel.previewOnLeft = false
                                }
                                PreviewPositionCard {
                                    objectName: "preferencesPreviewLeftCard"
                                    Layout.fillWidth: true
                                    Layout.maximumWidth: 200
                                    previewOnLeft: true
                                    selected: root.preferencesModel.previewOnLeft
                                    onClicked: root.preferencesModel.previewOnLeft = true
                                }
                                Item { Layout.fillWidth: true }
                            }
                        }
                    }
                }

                ScrollView {
                    id: editorViewport
                    readonly property Flickable scrollViewport: contentItem as Flickable
                    property bool completionTopAligned: false
                    property real completionAlignmentY: 0
                    readonly property real scrollContentSpacing: 4
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    implicitHeight: 0
                    clip: true
                    rightPadding: editorScrollBar.width + scrollContentSpacing
                    contentWidth: availableWidth
                    onAvailableHeightChanged: Qt.callLater(root.clampEditorScroll)
                    contentHeight: Math.max(editorSettingsColumn.implicitHeight,
                        completionTopAligned ? completionAlignmentY + availableHeight : 0)
                    onContentHeightChanged: Qt.callLater(root.clampEditorScroll)
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    ScrollBar.vertical: AppScrollBar {
                        id: editorScrollBar
                        parent: editorViewport
                        orientation: Qt.Vertical
                        x: editorViewport.width - width
                        y: editorViewport.topPadding
                        height: editorViewport.availableHeight
                        policy: ScrollBar.AsNeeded
                        onPressedChanged: if (pressed) root.releaseCompletionInputFocus()
                    }

                    TapHandler {
                        parent: editorViewport
                        enabled: root.visible
                        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
                        gesturePolicy: TapHandler.DragThreshold
                        onPressedChanged: {
                            if (pressed)
                                completionCustomizer.releaseInputFocusOutside(editorViewport, point.position)
                        }
                    }

                    Connections {
                        target: editorViewport.scrollViewport
                        function onMovingChanged() {
                            if (editorViewport.scrollViewport.moving) root.releaseCompletionInputFocus()
                        }
                    }

                    ColumnLayout {
                        id: editorSettingsColumn
                        width: editorViewport.availableWidth
                        spacing: root.sectionSpacing

                        PreferenceGroup {
                            title: qsTrId("dialog.preferences.group.typography")
                            first: true

                            AppTextField {
                                id: fontSearch
                                objectName: "preferencesFontSearch"
                                Layout.fillWidth: true
                                leadingIcon: Qt.resolvedUrl("icons/search.svg")
                                placeholderText: qsTrId("dialog.preferences.font.search")
                                Accessible.name: placeholderText
                            }

                            RowLayout {
                                Layout.fillWidth: true
                                PreferenceCombo {
                                    objectName: "preferencesFontFamilyCombo"
                                    label: qsTrId("dialog.preferences.font.family")
                                    options: {
                                        if (!root.visible || !editorViewport.visible) return []
                                        const selected = root.preferencesModel.editorFontFamily
                                        return root.preferencesModel.editorFontOptions(fontSearch.text)
                                    }
                                    currentValue: root.preferencesModel.editorFontFamily
                                    fontFamilyRole: "family"
                                    labelWidths: () => root.preferencesModel.editorFontWidths()
                                    onPicked: function(value) { root.preferencesModel.editorFontFamily = value }
                                }
                                AppButton {
                                    objectName: "preferencesResetFontButton"
                                    text: qsTrId("dialog.preferences.font.reset")
                                    enabled: root.preferencesModel.editorFontFamily.length > 0
                                    onClicked: root.preferencesModel.editorFontFamily = ""
                                }
                            }

                            FontSamplePane {
                                FontMetrics {
                                    id: fontPreviewMetrics
                                    font: Theme.codeFont
                                }
                                Text {
                                    id: fontPreview
                                    objectName: "preferencesFontPreview"
                                    Layout.fillWidth: true
                                    Layout.minimumWidth: 0
                                    text: {
                                        const keyword = Theme.colors.syntax.keyword
                                        const beat = Theme.colors.syntax.beat || keyword
                                        const note = Theme.colors.syntax.note || Theme.colors.text.editor
                                        const duration = Theme.colors.syntax.duration
                                        const comment = Theme.colors.syntax.comment
                                        const sample = qsTrId("dialog.preferences.font.sample")
                                            .replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
                                        return "<font color='" + keyword + "'>(180)</font><font color='" + beat + "'>{4}</font><font color='" + note + "'>1</font>,<font color='" + note + "'>2</font>,<font color='" + note + "'>3</font>,<font color='" + note + "'>4</font>,<br>"
                                            + "<font color='" + note + "'>1-5</font><font color='" + duration + "'>[4:1]</font>,<font color='" + note + "'>2h</font>"
                                            + "<font color='" + duration + "'>[8:1]</font>,<font color='" + note + "'>3b</font>,<br>"
                                            + "<font color='" + comment + "'>|| " + sample + "</font>"
                                    }
                                    textFormat: Text.StyledText
                                    font: Theme.codeFont
                                    lineHeightMode: Text.FixedHeight
                                    lineHeight: fontPreviewMetrics.height + Theme.codeBlockSpacing
                                    color: Theme.colors.text.editor
                                    wrapMode: Text.Wrap
                                }
                            }

                            PreferenceSlider {
                                objectName: "preferencesFontSizeSlider"
                                label: qsTrId("dialog.preferences.editor_font_size")
                                from: root.preferencesModel.editorFontSizeMinimum
                                to: root.preferencesModel.editorFontSizeMaximum
                                value: root.preferencesModel.editorFontSize
                                readout: root.preferencesModel.editorFontSize + " pt"
                                onMoved: function(v) { root.preferencesModel.editorFontSize = Math.round(v) }
                            }

                            PreferenceCombo {
                                objectName: "preferencesLineSpacingCombo"
                                label: qsTrId("dialog.preferences.editor_line_spacing")
                                options: root.preferencesModel.lineSpacingOptions
                                currentValue: root.preferencesModel.editorLineSpacing
                                onPicked: function(value) { root.preferencesModel.editorLineSpacing = value }
                            }

                            PreferenceSwitch {
                                objectName: "preferencesAutoWrapSwitch"
                                text: qsTrId("preferences.editor_auto_wrap")
                                checked: root.preferencesModel.editorAutoWrap
                                onToggled: root.preferencesModel.editorAutoWrap = checked
                            }
                        }

                        PreferenceGroup {
                            title: qsTrId("dialog.preferences.group.input")
                            Layout.topMargin: 6

                            PreferenceCombo {
                                objectName: "preferencesInputHandlingCombo"
                                label: qsTrId("preferences.input_handling")
                                options: root.preferencesModel.inputHandlingOptions
                                currentValue: root.preferencesModel.editorInputHandlingMode
                                onPicked: function(value) { root.preferencesModel.editorInputHandlingMode = value }
                            }

                            PreferenceSwitch {
                                objectName: "preferencesTouchPadAuthoringSwitch"
                                text: root.previewSettings.labels.touchPadAuthoringShortcut || ""
                                checked: root.previewSettings.values.touchPadAuthoringShortcut === true
                                onToggled: root.previewSettings.setValue("touchPadAuthoringShortcut", checked)
                            }

                            PreferenceSwitch {
                                objectName: "preferencesAutoCompletionSwitch"
                                text: qsTrId("preferences.auto_completion")
                                checked: root.preferencesModel.editorAutoCompletion
                                onToggled: root.preferencesModel.editorAutoCompletion = checked
                            }

                            CompletionCandidatesEditor {
                                id: completionCustomizer
                                Layout.fillWidth: true
                                visible: root.preferencesModel.editorAutoCompletion
                                preferencesModel: root.preferencesModel
                                scrollViewport: editorViewport.scrollViewport
                                onExpandedChanged: {
                                    if (!completionCustomizer.expanded)
                                        editorViewport.completionTopAligned = false
                                }
                                onEnsureVisibleRequested: function(item, alignment) {
                                    root.ensureCompletionItemVisible(item, alignment)
                                }
                                onScrollRequested: function(distance) { root.scrollCompletionBy(distance) }
                            }
                        }

                        PreferenceGroup {
                            title: qsTrId("dialog.preferences.group.editing_aids")

                            PreferenceSwitch {
                                objectName: "preferencesScrollPastEndSwitch"
                                text: qsTrId("preferences.editor_scroll_past_end")
                                checked: root.preferencesModel.editorScrollPastEnd
                                onToggled: root.preferencesModel.editorScrollPastEnd = checked
                            }

                            PreferenceSwitch {
                                objectName: "preferencesSelectionBeatDisplaySwitch"
                                text: qsTrId("preferences.editor_selection_beat_display")
                                checked: root.preferencesModel.editorSelectionBeatDisplay
                                onToggled: root.preferencesModel.editorSelectionBeatDisplay = checked
                            }

                            PreferenceSwitch {
                                objectName: "preferencesOverviewRulerSwitch"
                                text: qsTrId("preferences.editor_overview_ruler")
                                checked: root.preferencesModel.editorOverviewRulerEnabled
                                onToggled: root.preferencesModel.editorOverviewRulerEnabled = checked
                            }
                        }
                    }
                }

                PreferencePage {
                    objectName: "preferencesBackgroundPage"
                    PreferenceGroup {
                        title: qsTrId("dialog.preferences.group.background_image")
                        first: true

                        PreferenceSwitch {
                            text: qsTrId("qml.enable_application_background")
                            checked: root.appBackground.enabled
                            onToggled: root.appBackground.enabled = checked
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.minimumHeight: root.settingsRowHeight
                            spacing: 8
                            Text {
                                font.pixelSize: Theme.uiFontSize
                                Layout.fillWidth: true
                                text: root.appBackground.imagePath.length > 0
                                      ? root.appBackground.imagePath
                                      : qsTrId("qml.no_background_image_selected")
                                color: root.appBackground.imageReadable
                                       ? Theme.colors.text.primary : Theme.colors.text.secondary
                                elide: Text.ElideMiddle
                                font.family: Theme.uiFont
                            }
                            AppButton {
                                text: qsTrId("cover.choose_image")
                                onClicked: root.appBackground.chooseImage()
                            }
                            AppButton {
                                text: qsTrId("dialog.preferences.background.clear")
                                enabled: root.appBackground.imagePath.length > 0
                                onClicked: root.appBackground.clearImage()
                            }
                        }

                        Text {
                            font.pixelSize: Theme.uiFontSize
                            Layout.fillWidth: true
                            visible: root.appBackground.errorMessage.length > 0
                            text: root.appBackground.errorMessage
                            color: Theme.colors.syntax.error
                            font.family: Theme.uiFont
                            wrapMode: Text.WordWrap
                        }

                        PreferenceSlider {
                            label: qsTrId("qml.image_opacity")
                            from: 0.1; to: 0.8; stepSize: 0.01
                            value: root.appBackground.opacity
                            readout: Math.round(root.appBackground.opacity * 100) + "%"
                            onMoved: function(value) { root.appBackground.opacity = value }
                        }
                    }

                    PreferenceGroup {
                        title: qsTrId("dialog.preferences.group.presentation")

                        PreferenceCombo {
                            label: qsTrId("qml.scale_mode")
                            options: [
                                { value: "cover", label: qsTrId("dialog.preferences.background.scale.cover") },
                                { value: "contain", label: qsTrId("dialog.preferences.background.scale.contain") },
                                { value: "stretch", label: qsTrId("dialog.preferences.background.scale.stretch") },
                                { value: "center", label: qsTrId("dialog.preferences.background.scale.center") },
                                { value: "repeat", label: qsTrId("dialog.preferences.background.scale.repeat") }
                            ]
                            currentValue: root.appBackground.sizeMode
                            onPicked: function(value) { root.appBackground.sizeMode = value }
                        }

                        PreferenceCombo {
                            label: qsTrId("dialog.preferences.background.position")
                            options: [
                                { value: "center", label: qsTrId("dialog.preferences.background.position.center") },
                                { value: "left", label: qsTrId("dialog.preferences.background.position.left") },
                                { value: "right", label: qsTrId("dialog.preferences.background.position.right") },
                                { value: "top", label: qsTrId("dialog.preferences.background.position.top") },
                                { value: "bottom", label: qsTrId("dialog.preferences.background.position.bottom") },
                                { value: "left_top", label: qsTrId("dialog.preferences.background.position.left_top") },
                                { value: "right_top", label: qsTrId("dialog.preferences.background.position.right_top") },
                                { value: "left_bottom", label: qsTrId("dialog.preferences.background.position.left_bottom") },
                                { value: "right_bottom", label: qsTrId("dialog.preferences.background.position.right_bottom") }
                            ]
                            currentValue: root.appBackground.position
                            onPicked: function(value) { root.appBackground.position = value }
                        }

                        PreferenceSlider {
                            label: qsTrId("qml.background_mask_opacity")
                            from: 0; to: 1; stepSize: 0.01
                            value: root.appBackground.panelAlpha / 255.0
                            readout: Math.round(root.appBackground.panelAlpha / 255.0 * 100) + "%"
                            onMoved: function(value) { root.appBackground.panelAlpha = Math.round(value * 255) }
                        }

                        PreferenceSlider {
                            label: qsTrId("qml.blur_radius")
                            from: 0; to: 64; stepSize: 1
                            value: root.appBackground.blur
                            readout: Math.round(root.appBackground.blur)
                            onMoved: function(value) { root.appBackground.blur = Math.round(value) }
                        }
                    }
                }

                PreferencePage {
                    PreferenceGroup {
                        title: qsTrId("dialog.preferences.group.video")
                        first: true

                        PreferenceCombo {
                            objectName: "preferencesVideoDecodeCombo"
                            label: qsTrId("qml.video_decoding")
                            options: [{ value: false, label: qsTrId("qml.hardware_decoding") }, { value: true, label: qsTrId("qml.software_decoding") }]
                            currentValue: root.preferencesModel.videoDecodePrefersSoftware
                            onPicked: function(value) { root.preferencesModel.videoDecodePrefersSoftware = value }
                        }

                        PreferenceCombo {
                            objectName: "preferencesPvFrameRateCombo"
                            label: qsTrId("qml.pv_frame_rate")
                            options: root.preferencesModel.appFrameRateOptions
                            currentValue: root.preferencesModel.stageMediaFrameRateMode
                            onPicked: function(value) { root.preferencesModel.stageMediaFrameRateMode = value }
                        }
                    }

                    PreferenceGroup {
                        title: qsTrId("dialog.preferences.group.rendering")

                        PreferenceSwitch {
                            objectName: "preferencesBlurMaterialsSwitch"
                            text: qsTrId("dialog.preferences.blur_materials")
                            checked: root.preferencesModel.blurMaterialsEnabled
                            onToggled: root.preferencesModel.blurMaterialsEnabled = checked
                        }

                        PreferenceSwitch {
                            objectName: "preferencesAnimationsSwitch"
                            text: qsTrId("dialog.preferences.animations")
                            checked: root.preferencesModel.animationsEnabled
                            onToggled: root.preferencesModel.animationsEnabled = checked
                        }

                        PreferenceCombo {
                            objectName: "preferencesCanvasFrameRateCombo"
                            label: qsTrId("qml.canvas_frame_rate")
                            options: root.preferencesModel.canvasFrameRateOptions
                            currentValue: root.preferencesModel.canvasFrameRateMode
                            onPicked: function(value) { root.preferencesModel.canvasFrameRateMode = value }
                        }

                        PreferenceCombo {
                            objectName: "preferencesTimelineFrameRateCombo"
                            label: qsTrId("qml.timeline_frame_rate")
                            options: root.preferencesModel.appFrameRateOptions
                            currentValue: root.preferencesModel.timelineFrameRateMode
                            onPicked: function(value) { root.preferencesModel.timelineFrameRateMode = value }
                        }
                    }
                }

                ColumnLayout {
                    spacing: root.sectionSpacing

                    AppTextField {
                        id: shortcutSearchField
                        objectName: "preferencesShortcutSearchField"
                        Layout.fillWidth: true
                        Layout.rightMargin: shortcutScrollBar.width + 4
                        outlined: true
                        leadingIcon: Qt.resolvedUrl("icons/search.svg")
                        placeholderText: qsTrId("metadata.find")
                        text: root.shortcutQuery
                        rightPadding: clearShortcutSearchButton.visible ? 30 : 10
                        onTextChanged: {
                            root.shortcutQuery = text
                            if (root.capturingId.length > 0
                                    && !root.filteredShortcutRows.some(row => row.id === root.capturingId)) {
                                root.capturingId = ""
                            }
                        }
                        Keys.onEscapePressed: function(event) {
                            if (text.length > 0) {
                                text = ""
                                event.accepted = true
                            } else {
                                event.accepted = false
                            }
                        }

                        IconButton {
                            id: clearShortcutSearchButton
                            compact: true
                            visible: shortcutSearchField.text.length > 0
                            anchors.right: parent.right
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            iconSource: Qt.resolvedUrl("icons/close.svg")
                            onClicked: {
                                shortcutSearchField.text = ""
                                shortcutSearchField.forceActiveFocus()
                            }
                        }
                    }

                    ListView {
                        id: shortcutList
                        objectName: "shortcutList"
                        property bool reservesPlainSpace: root.capturingId.length > 0
                        readonly property real rowContentWidth:
                            Math.max(0, width - shortcutScrollBar.width - 4)
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        focus: true
                        spacing: 6
                        model: root.filteredShortcutRows
                        section.property: "group"
                        section.criteria: ViewSection.FullString
                        section.delegate: Column {
                            required property string section
                            readonly property bool first: root.filteredShortcutRows.length > 0
                                                          && section === root.filteredShortcutRows[0].group
                            width: shortcutList.rowContentWidth
                            spacing: 0

                            Item { width: 1; height: parent.first ? 0 : root.sectionSpacing }
                            Text {
                                text: parent.section
                                font.family: Theme.uiHeadingFont
                                font.pixelSize: Theme.uiFontSize + 1
                                font.weight: Font.DemiBold
                                color: Theme.colors.text.section
                            }
                            Item { width: 1; height: 12 }
                        }
                        ScrollBar.vertical: AppScrollBar { id: shortcutScrollBar }

                        function commitBinding(text) {
                            if (text.length === 0) return
                            const id = root.capturingId
                            const owner = root.shortcuts.reservedShortcutOwner(text)
                            if (owner.length > 0) {
                                const target = root.shortcutRows.find(row => row.id === id)
                                root.shortcutNoticeWarning = true
                                root.shortcutNotice = qsTrId("qml.shortcut_reserved")
                                    .arg(root.shortcuts.nativeText(text)).arg(qsTrId(owner))
                                    .arg(target ? root.shortcutLabel(target) : "")
                                return
                            }
                            let accepted = false
                            root.applyShortcutChange(id, () => {
                                accepted = root.shortcuts.setShortcutText(id, text)
                            })
                            if (accepted) root.capturingId = ""
                        }

                        WheelHandler {
                            enabled: root.capturingId.length > 0
                            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                            onWheel: function(event) {
                                event.accepted = true
                                if (!root.shortcuts.acceptsWheel(root.capturingId)) return
                                const y = event.angleDelta.y !== 0 ? event.angleDelta.y : event.pixelDelta.y
                                const x = event.angleDelta.x !== 0 ? event.angleDelta.x : event.pixelDelta.x
                                shortcutList.commitBinding(root.shortcuts.shortcutTextForWheelEvent(y, x, event.modifiers))
                            }
                        }

                        Keys.onShortcutOverride: function(event) {
                            if (root.capturingId.length > 0) event.accepted = true
                        }
                        Keys.onPressed: function(event) {
                            if (root.capturingId.length === 0) return
                            event.accepted = true
                            if (event.isAutoRepeat) return
                            if (event.key === Qt.Key_Escape) {
                                root.capturingId = ""
                                return
                            }
                            if (event.key === Qt.Key_Control || event.key === Qt.Key_Shift
                                    || event.key === Qt.Key_Alt || event.key === Qt.Key_Meta) {
                                root.capturedModifier = event.key
                                return
                            }
                            root.capturedModifier = 0
                            const text = root.shortcuts.shortcutTextForKeyEvent(event.key, event.modifiers)
                            if (text.length === 0) return
                            shortcutList.commitBinding(text)
                        }
                        Keys.onReleased: function(event) {
                            if (root.capturingId.length === 0) return
                            event.accepted = true
                            if (event.isAutoRepeat || event.key !== root.capturedModifier) return
                            if (root.shortcuts.acceptsModifierKey(root.capturingId)) {
                                const ownModifier = event.key === Qt.Key_Control ? Qt.ControlModifier
                                    : event.key === Qt.Key_Meta ? Qt.MetaModifier
                                    : event.key === Qt.Key_Alt ? Qt.AltModifier : Qt.ShiftModifier
                                shortcutList.commitBinding(root.shortcuts.shortcutTextForKeyEvent(
                                    event.key, event.modifiers & ~ownModifier))
                            }
                            root.capturedModifier = 0
                        }

                        // The row is NOT one big button: the reset icon sits beside
                        // the clickable area, not inside it, so the highlight stops
                        // where the recording hit area stops.
                        delegate: RowLayout {
                            id: shortcutRow
                            required property var modelData
                            readonly property bool recording: root.capturingId === shortcutRow.modelData.id
                            readonly property bool modified: !shortcutRow.modelData.isDefault
                            readonly property var keyTokens: root.splitShortcutTokens(shortcutRow.modelData.shortcutText)
                            width: shortcutList.rowContentWidth
                            spacing: 4

                            ChromeRow {
                                id: captureArea
                                Layout.fillWidth: true
                                implicitHeight: root.settingsRowHeight
                                selected: shortcutRow.recording
                                onClicked: {
                                    root.capturingId = shortcutRow.recording ? "" : shortcutRow.modelData.id
                                    root.shortcutNotice = ""
                                    root.shortcutNoticeWarning = false
                                    if (root.capturingId.length > 0)
                                        shortcutList.forceActiveFocus()
                                }
                                contentItem: RowLayout {
                                    spacing: 10

                                    Text {
                                        Layout.fillWidth: true
                                        Layout.alignment: Qt.AlignVCenter
                                        text: root.shortcutLabel(shortcutRow.modelData)
                                        elide: Text.ElideRight
                                        color: captureArea.hovered || shortcutRow.recording || captureArea.visualFocus
                                               ? Theme.colors.text.active : Theme.colors.text.primary
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.uiFontSize
                                    }

                                    Rectangle {
                                        visible: shortcutRow.recording
                                        Layout.alignment: Qt.AlignVCenter
                                        implicitWidth: recordingLabel.implicitWidth + 16
                                        implicitHeight: 22
                                        radius: Theme.smallControlRadius
                                        color: Theme.colors.background.elevated
                                        border.width: 1 / Screen.devicePixelRatio
                                        border.color: Theme.colors.accent.primary

                                        Text {
                                            id: recordingLabel
                                            anchors.centerIn: parent
                                            text: qsTrId("qml.recording")
                                            color: Theme.colors.accent.primary
                                            font.family: Theme.uiFont
                                            font.pixelSize: Theme.secondaryFontSize
                                        }
                                    }

                                    Row {
                                        visible: !shortcutRow.recording && shortcutRow.keyTokens.length > 0
                                        Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                                        spacing: 4

                                        Repeater {
                                            model: shortcutRow.keyTokens
                                            delegate: ShortcutKeyCap {
                                                required property string modelData
                                                keyText: modelData
                                                modified: shortcutRow.modified
                                            }
                                        }
                                    }

                                    Text {
                                        visible: !shortcutRow.recording && shortcutRow.keyTokens.length === 0
                                        Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                                        text: qsTrId("qml.shortcut_unassigned")
                                        color: Theme.colors.text.disabled
                                        font.family: Theme.uiFont
                                        font.pixelSize: Theme.secondaryFontSize
                                    }
                                }
                            }

                            IconButton {
                                compact: true
                                visible: shortcutRow.modelData.shortcutText.length > 0
                                Layout.alignment: Qt.AlignVCenter
                                iconSource: Qt.resolvedUrl("icons/close.svg")
                                tooltip: qsTrId("qml.clear_shortcut")
                                onClicked: {
                                    root.capturingId = ""
                                    if (root.shortcuts.unbindShortcut(shortcutRow.modelData.id)) {
                                        root.shortcutNotice = ""
                                        root.shortcutNoticeWarning = false
                                        root.refreshShortcuts()
                                    }
                                }
                            }

                            IconButton {
                                compact: true
                                visible: shortcutRow.modified
                                Layout.alignment: Qt.AlignVCenter
                                iconSource: Qt.resolvedUrl("icons/undo.svg")
                                tooltip: qsTrId("qml.restore_defaults")
                                onClicked: root.applyShortcutChange(shortcutRow.modelData.id,
                                    () => root.shortcuts.resetShortcut(shortcutRow.modelData.id))
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.rightMargin: shortcutScrollBar.width + 4
                        spacing: 12

                        Text {
                            objectName: "preferencesShortcutNotice"
                            Layout.fillWidth: true
                            text: root.shortcutNotice
                            wrapMode: Text.Wrap
                            color: root.shortcutNoticeWarning
                                   ? Theme.colors.syntax.warning : Theme.colors.text.secondary
                            font.family: Theme.uiFont
                            font.pixelSize: Theme.secondaryFontSize
                        }

                        AppButton {
                            objectName: "preferencesResetShortcutsButton"
                            text: qsTrId("qml.restore_all_defaults")
                            enabled: root.hasModifiedShortcuts
                            onClicked: {
                                root.shortcutNotice = ""
                                root.shortcutNoticeWarning = false
                                root.capturingId = ""
                                root.shortcuts.resetAllShortcuts()
                                root.refreshShortcuts()
                            }
                        }
                    }
                }

                PreferencePage {
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12

                        Image {
                            Layout.preferredWidth: 48
                            Layout.preferredHeight: 48
                            source: "qrc:/icons/app.png"
                            sourceSize: Qt.size(96, 96)
                            fillMode: Image.PreserveAspectFit
                        }

                        ColumnLayout {
                            spacing: 2
                            Text {
                                text: Theme.brandDisplayText
                                textFormat: Text.StyledText
                                Accessible.name: Theme.brandName
                                color: Theme.colors.text.active
                                font.family: Theme.uiHeadingFont
                                font.pixelSize: Theme.uiFontSize + 6
                                font.bold: true
                            }
                            ChromeRow {
                                objectName: "aboutVersion"
                                text: "v" + root.aboutInfo.version
                                leftPadding: Theme.chromePadding
                                rightPadding: Theme.chromePadding
                                implicitHeight: Theme.controlMinHeight
                                Accessible.name: text
                                onClicked: {
                                    root.versionTapCount += 1
                                    if (root.versionTapCount >= 10) {
                                        root.versionTapCount = 0
                                        Theme.miaMiaCode = true
                                    }
                                }
                            }
                            Text {
                                objectName: "aboutUpdateHint"
                                visible: root.updateService && root.updateService.updateAvailable
                                text: qsTrId("status.update_available").arg(
                                    root.updateService ? root.updateService.availableVersion : "")
                                color: Theme.colors.text.active
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.secondaryFontSize

                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: root.updateRequested()
                                }
                            }
                        }
                        Item { Layout.fillWidth: true }
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: Theme.settingsLabelSpacing
                        rowSpacing: 12

                        AboutInfoLabel { text: root.aboutInfo.platformLabel }
                        // Selectable: these are the two lines a bug report asks for.
                        AboutInfoValue { text: root.aboutInfo.platform }
                        AboutInfoLabel { text: root.aboutInfo.buildTypeLabel }
                        AboutInfoValue { text: root.aboutInfo.buildType }
                    }

                    PreferenceGroup {
                        title: qsTrId("dialog.preferences.updates_group")

                        PreferenceSwitch {
                            objectName: "preferencesUpdateCheckSwitch"
                            text: qsTrId("dialog.preferences.update.auto_check")
                            checked: root.updateService ? root.updateService.checkEnabled : false
                            onToggled: if (root.updateService) root.updateService.checkEnabled = checked
                        }

                        Text {
                            Layout.fillWidth: true
                            visible: root.updateService && root.updateService.lastCheckText.length > 0
                            text: qsTrId("dialog.preferences.update.last_check").arg(
                                root.updateService ? root.updateService.lastCheckText : "")
                            color: Theme.colors.text.secondary
                            font.family: Theme.uiFont
                            font.pixelSize: Theme.secondaryFontSize
                            wrapMode: Text.WordWrap
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.minimumHeight: root.settingsRowHeight
                            spacing: 12

                            Text {
                                id: updateManualResult
                                property string outcome: ""
                                text: {
                                    if (outcome === "up-to-date") return qsTrId("dialog.preferences.update.up_to_date")
                                    if (outcome === "no-package") return qsTrId("dialog.preferences.update.no_package")
                                    if (outcome === "" || outcome === "available") return ""
                                    return qsTrId("dialog.preferences.update.failed")
                                }
                                objectName: "preferencesUpdateManualResultText"
                                Layout.fillWidth: true
                                color: Theme.colors.text.secondary
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.secondaryFontSize
                                wrapMode: Text.WordWrap
                            }

                            AppButton {
                                objectName: "preferencesUpdateCheckNowButton"
                                text: qsTrId("dialog.preferences.update.check_now")
                                enabled: root.updateService && !root.updateService.checkInFlight
                                onClicked: if (root.updateService) root.updateService.checkNow(true)
                            }
                        }

                        Connections {
                            target: root.updateService
                            function onManualCheckFinished(outcome, detail) {
                                updateManualResult.outcome = outcome
                                if (outcome === "available") {
                                    root.updateRequested()
                                    return
                                }
                            }
                        }
                    }

                    PreferenceGroup {
                        title: qsTrId("about.links_group")

                        GridLayout {
                            Layout.fillWidth: true
                            columns: 2
                            columnSpacing: Theme.settingsLabelSpacing
                            rowSpacing: 12

                            Repeater {
                                model: root.aboutInfo.links
                                delegate: AboutInfoLabel {
                                    required property var modelData
                                    required property int index
                                    Layout.row: index
                                    Layout.column: 0
                                    text: modelData.label
                                }
                            }
                            Repeater {
                                model: root.aboutInfo.links
                                delegate: Item {
                                    required property var modelData
                                    required property int index
                                    Layout.row: index
                                    Layout.column: 1
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    implicitHeight: linkItem.implicitHeight

                                    AboutLinkText {
                                        id: linkItem
                                        objectName: "aboutLink_" + parent.modelData.id
                                        anchors.left: parent.left
                                        anchors.verticalCenter: parent.verticalCenter
                                        linkLabel: parent.modelData.label
                                        displayUrl: parent.modelData.displayUrl
                                        linkUrl: parent.modelData.url
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
