import QtQuick

// Observe the chart surface without taking its mouse grab or consuming its wheel event.
Item {
    id: root
    anchors.fill: parent
    z: 1
    signal navigated()

    WheelHandler {
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.KeyboardModifierMask
        blocking: false
        onWheel: event => {
            if (event.angleDelta.x || event.angleDelta.y || event.pixelDelta.x || event.pixelDelta.y)
                root.navigated()
            event.accepted = false
        }
    }
    PointHandler {
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedButtons: Qt.LeftButton
        property bool reported: false
        onActiveChanged: if (!active) reported = false
        onPointChanged: {
            if (reported || !(point.pressedButtons & Qt.LeftButton)) return
            const dx = point.scenePosition.x - point.scenePressPosition.x
            const dy = point.scenePosition.y - point.scenePressPosition.y
            if (Math.hypot(dx, dy) >= Qt.styleHints.startDragDistance) {
                reported = true
                root.navigated()
            }
        }
    }
}
