pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Window

// Keep logical coordinates for drawing and hit testing. The texture is sampled
// at the workbench scale, including when the software scene graph is in use.
Item {
    id: root

    property real renderScale: 1
    readonly property real resolution: Math.max(1, renderScale)
    readonly property real pixelsPerUnit: resolution * Screen.devicePixelRatio
    signal paint()

    function align(value) { return Math.round(value * pixelsPerUnit) / pixelsPerUnit }
    onPixelsPerUnitChanged: requestPaint()
    function requestPaint() { surface?.requestPaint() }
    function beginFrame() {
        const ctx = surface.getContext("2d")
        ctx.setTransform(1, 0, 0, 1, 0, 0)
        ctx.clearRect(0, 0, surface.width, surface.height)
        ctx.scale(resolution, resolution)
        return ctx
    }

    Canvas {
        id: surface
        width: Math.ceil(root.width * root.resolution)
        height: Math.ceil(root.height * root.resolution)
        transformOrigin: Item.TopLeft
        scale: 1 / root.resolution
        antialiasing: true
        onPaint: root.paint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onScaleChanged: requestPaint()
    }
}
