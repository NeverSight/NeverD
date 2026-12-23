import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// The workbench's scroll bar slider, shown while scrolling or hovered.
ScrollBar {
    id: bar
    property real thumbRadius: 4
    implicitWidth: vertical ? 14 : implicitContentWidth + leftPadding + rightPadding
    padding: 2
    horizontalPadding: vertical ? (hovered || pressed ? 3 : 4) : padding
    // Retain a grabbable thumb on very long histories without taking a
    // fixed fraction of a large screen. Keep the track hit box stable.
    minimumSize: Math.min(0.45, 28 / Math.max(1, vertical ? availableHeight : availableWidth))
    contentItem: Rectangle {
        id: thumb
        implicitWidth: 8
        implicitHeight: implicitWidth
        radius: bar.thumbRadius
        color: bar.pressed ? Theme.scrollbarActive : bar.hovered ? Theme.scrollbarHover : Theme.scrollbar
        opacity: 0
        states: State {
            name: "shown"
            when: bar.policy === ScrollBar.AlwaysOn || (bar.active && bar.size < 1)
            PropertyChanges { target: thumb; opacity: 1 }
        }
        transitions: Transition {
            from: "shown"
            SequentialAnimation {
                PauseAnimation { duration: 360 }
                NumberAnimation { property: "opacity"; duration: Theme.motionAllowed ? 130 : 0 }
            }
        }
    }
    background: null
}
