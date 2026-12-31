.pragma library

// Both canvases use the same keys. Focus, gesture and paste guards stay local.
function editKey(key) {
    switch (key) {
    case Qt.Key_Delete: case Qt.Key_Backspace: return "delete"
    case Qt.Key_1: return "tool_1"
    case Qt.Key_2: return "tool_2"
    case Qt.Key_3: return "tool_3"
    case Qt.Key_4: return "tool_4"
    case Qt.Key_V: return "toggle_box"
    case Qt.Key_B: return "b"
    case Qt.Key_X: return "x"
    case Qt.Key_F: return "f"
    }
    return ""
}

function selectTool(controller, slot) {
    controller.boxSelectionMode = false
    if (slot === 1) controller.tool = "tap"
    else if (slot === 2) controller.tool = "hold"
    else if (slot === 3) controller.tool = "slide"
    else if (slot === 4) controller.tool = controller.tool === "touch" ? "touch_hold" : "touch"
}
