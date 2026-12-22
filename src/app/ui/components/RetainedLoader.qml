import QtQuick

// Keep form state and scroll positions after the first visit.
Loader {
    property bool needed: false
    active: false
    onNeededChanged: if (needed) active = true
    Component.onCompleted: if (needed) active = true

    function ensure() {
        if (status !== Loader.Ready) {
            asynchronous = false
            active = true
        }
        return item
    }
}
