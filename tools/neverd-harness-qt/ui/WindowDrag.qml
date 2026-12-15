import QtQuick

// The bare part of the strip along the window's top: dragging it moves the
// window, a double click maximizes or restores it.
MouseArea {
    onPressed: mouse => windowFrame.pressTitle(mapToItem(null, mouse.x, mouse.y))
    onCanceled: windowFrame.cancelTitleDrag()
    onDoubleClicked: windowFrame.toggleMaximized()
}
