import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Attach to the actual Flickable: it handles the event before the
// surrounding ScrollView. Reserve a trailing gutter even before overflow
// so appearing scrollbars never cover text or change line wrapping.
ScrollView {
    id: pane
    readonly property alias bar: handle
    readonly property alias wheelInput: wheel
    clip: true
    leftPadding: mirrored ? handle.width : 0
    rightPadding: mirrored ? 0 : handle.width
    WheelScroll {
        id: wheel
        parent: pane.contentItem
        viewport: pane.contentItem
        step: Math.min(Theme.controlHeight * Math.max(4, Qt.styleHints.wheelScrollLines),
                       pane.availableHeight * 0.75)
    }
    onVisibleChanged: if (!visible) wheel.stop()
    Connections {
        target: pane.contentItem
        function onMovementStarted() { wheel.stop() }
    }
    onContentHeightChanged: wheel.stop()
    onHeightChanged: wheel.stop()
    ScrollBar.vertical: ThemedScrollBar {
        id: handle
        parent: pane
        x: pane.mirrored ? 0 : pane.width - width
        height: pane.availableHeight
        active: hovered || pressed || wheel.scrolling || pane.contentItem.moving
        onPressedChanged: if (pressed) wheel.stop()
    }

    function stopWheel() { wheel.stop() }
    function scrollToStart() {
        wheel.stop()
        contentItem.cancelFlick()
        contentItem.contentY = contentItem.originY
    }
}
