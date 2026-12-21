import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Use the overlay's coordinates throughout a drag, not the moving label's.
// An untouched sheet stays centered as its form grows. Once moved, keep
// the requested position separate from the space the host currently allows.
Dialog {
    id: sheet
    property Item moveHandle: (header as SheetBar)?.heading ?? header
    function bounded(value, room) {
        const inset = Math.min(Theme.spaceSmall, Math.max(0, Math.floor(room / 2)))
        return Math.max(inset, Math.min(Math.round(value), room - inset))
    }
    function position(left, top) {
        return Qt.point(bounded(left, parent.width - width), bounded(top, parent.height - height))
    }
    readonly property point location: !parent ? Qt.point(0, 0)
        : grip.requested.x < 0 ? position((parent.width - width) / 2, (parent.height - height) / 2)
                              : position(grip.requested.x, grip.requested.y)
    x: location.x
    y: location.y
    onClosed: grip.center()

    readonly property MouseArea titleGrip: MouseArea {
        id: grip
        parent: sheet.moveHandle
        anchors.fill: parent
        preventStealing: true
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
        property point requested: Qt.point(-1, -1)
        property point offset
        function center() { requested = Qt.point(-1, -1) }
        onPressed: mouse => {
            const point = mapToItem(sheet.parent, mouse.x, mouse.y)
            offset = Qt.point(point.x - sheet.x, point.y - sheet.y)
        }
        onPositionChanged: mouse => {
            if (!pressed) return
            const point = mapToItem(sheet.parent, mouse.x, mouse.y)
            requested = sheet.position(point.x - offset.x, point.y - offset.y)
        }
        onDoubleClicked: center()
    }
}
