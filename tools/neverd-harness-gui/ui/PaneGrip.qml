import QtQuick
import NeverD.Harness

// Use scene coordinates: moving the panel under the pointer
// must not feed its displacement into the next drag event. Emit only on
// release. Resizing the host must never overwrite the preferred width.
MouseArea {
    id: handle
    required property int preferred
    required property int automaticWidth
    required property int minimum
    required property int maximum
    required property bool panelOnLeft
    readonly property int panelWidth: bounded(dragWidth || preferred || automaticWidth)
    property int pressWidth
    property real pressX
    property int dragWidth: 0
    width: 11
    cursorShape: Qt.SplitHCursor
    hoverEnabled: true
    preventStealing: true
    function bounded(value) {
        return Math.max(minimum, Math.min(maximum, Math.round(value)))
    }
    signal adjusted(int value)
    onPressed: mouse => {
        pressX = mapToItem(null, mouse.x, mouse.y).x
        pressWidth = panelWidth
    }
    onPositionChanged: mouse => {
        if (!pressed) return
        const dx = mapToItem(null, mouse.x, mouse.y).x - pressX
        dragWidth = bounded(pressWidth + (panelOnLeft ? dx : -dx))
    }
    onReleased: {
        if (dragWidth && dragWidth !== pressWidth) adjusted(dragWidth)
        dragWidth = 0
    }
    onCanceled: dragWidth = 0
    onDoubleClicked: {
        dragWidth = 0
        adjusted(0)
    }
    // The same short grip as the workbench, without narrowing the drag
    // target. Only fade the ink: the divider must track the pointer exactly.
    Rectangle {
        anchors.centerIn: parent
        height: Math.min(48, parent.height)
        width: 3
        radius: width / 2
        color: Theme.chrome("DockSeparatorHover")
        opacity: handle.pressed || handle.containsMouse ? 1 : 0
        Behavior on opacity {
            enabled: !handle.pressed && Theme.motionAllowed
            NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
        }
    }
}
