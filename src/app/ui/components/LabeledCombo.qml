import QtQuick
import QtQuick.Layouts
import MiaCode.UI

// Label + dropdown, the settings-form row every settings page uses. `options`
// is a list of { value, label }; `picked` carries the option's value, not its
// index, so callers never have to keep the two lists in step.
RowLayout {
    id: root

    required property string label
    property var options: []
    property var currentValue
    property string valueRole: "value"
    property int labelWidth: 120
    property string fontFamilyRole: ""
    property alias comboObjectName: combo.objectName
    property alias labelWidths: combo.labelWidths
    signal picked(var value)

    function indexOfValue(value) {
        if (!root.options)
            return 0
        for (let i = 0; i < root.options.length; ++i) {
            if (root.options[i][root.valueRole] === value)
                return i
        }
        return 0
    }

    Layout.fillWidth: true

    Text {
        font.family: Theme.uiFont
        font.pixelSize: Theme.uiFontSize
        Layout.preferredWidth: root.labelWidth
        text: root.label
        color: Theme.colors.text.secondary
        wrapMode: Text.WordWrap
    }
    AppComboBox {
        id: combo
        Layout.fillWidth: true
        textRole: "label"
        model: root.options
        fontFamilyRole: root.fontFamilyRole
        Accessible.name: root.label
        currentIndex: root.indexOfValue(root.currentValue)
        onActivated: function(index) { root.picked(root.options[index][root.valueRole]) }
    }
}
