import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Fixed-height popup results. Scrolling browses the list, not the value:
// the search field keeps focus and only an explicit choice commits.
ListView {
    id: rows
    property int rowHeight: Theme.rowHeight
    readonly property int pageRows: Math.max(1, Math.floor(height / rowHeight))
    readonly property bool scrolling: moving || wheel.active || glide.running
    clip: true
    highlightMoveDuration: 0
    boundsBehavior: Flickable.StopAtBounds

    // Accumulate partial notches against the pending target. On reversal
    // start from the visible frame, so there's no queued travel to undo.
    VerticalWheel {
        id: wheel
        // Leave a row of overlap even on short menus.
        step: rows.rowHeight * Math.min(Math.max(3, Qt.styleHints.wheelScrollLines),
                                       Math.max(1, rows.pageRows - 1))
        onScroll: (distance, precise) => {
            const extend = !precise && glide.running && (glide.to - rows.contentY) * distance > 0
            const start = extend ? glide.to : rows.contentY
            glide.stop()
            rows.cancelFlick()
            const end = rows.originY + Math.max(0, rows.contentHeight - rows.height)
            const dest = Math.max(rows.originY, Math.min(end, start + distance))
            if (precise) rows.contentY = dest
            else if (rows.contentY !== dest) {
                glide.to = dest
                glide.start()
            }
        }
    }
    NumberAnimation {
        id: glide
        target: rows
        property: "contentY"
        duration: 110
        easing.type: Easing.OutCubic
    }
    onMovementStarted: glide.stop()
    onModelChanged: glide.stop()
    onVisibleChanged: if (!visible) glide.stop()
    ScrollBar.vertical: ThemedScrollBar {
        active: pressed || hovered || rows.scrolling
        onPressedChanged: if (pressed) glide.stop()
    }

    // The editor or search field owns keys. Arrows wrap, pages stop.
    function navigate(key) {
        const page = key === Qt.Key_PageUp || key === Qt.Key_PageDown
        if (!page && key !== Qt.Key_Up && key !== Qt.Key_Down) return false
        if (!count) return true
        glide.stop()
        const up = key === Qt.Key_Up || key === Qt.Key_PageUp
        if (currentIndex < 0) {
            currentIndex = up ? count - 1 : 0
        } else if (page) {
            currentIndex = Math.max(0, Math.min(count - 1, currentIndex + (up ? -pageRows : pageRows)))
        } else {
            currentIndex = (currentIndex + (up ? -1 : 1) + count) % count
        }
        positionViewAtIndex(currentIndex, ListView.Contain)
        return true
    }
}
