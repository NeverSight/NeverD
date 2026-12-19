import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

ListView {
    id: rows
    property real wheelStep: Math.min(Theme.rowHeight * Math.max(4, Qt.styleHints.wheelScrollLines),
                                      height * 0.75)
    readonly property alias bar: handle
    readonly property bool scrolling: moving || wheel.scrolling
    WheelScroll {
        id: wheel
        viewport: rows
        step: rows.wheelStep
    }
    onMovementStarted: wheel.stop()
    onModelChanged: wheel.stop()
    onVisibleChanged: if (!visible) wheel.stop()
    onHeightChanged: wheel.stop()
    function stopWheel() { wheel.stop() }
    ScrollBar.vertical: ThemedScrollBar {
        id: handle
        active: pressed || hovered || rows.scrolling
        onPressedChanged: if (pressed) wheel.stop()
    }
}
