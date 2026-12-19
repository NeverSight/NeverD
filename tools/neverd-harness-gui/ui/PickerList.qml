import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Fixed-height popup results. Scrolling browses the list, not the value:
// the search field keeps focus and only an explicit choice commits.
ScrollList {
    id: rows
    property int rowHeight: Theme.rowHeight
    readonly property int pageRows: Math.max(1, Math.floor(height / rowHeight))
    clip: true
    highlightMoveDuration: 0
    boundsBehavior: Flickable.StopAtBounds

    property int wheelRows: 4
    // Leave at least one row of overlap, even on short menus.
    wheelStep: rowHeight * Math.min(Math.max(wheelRows, Qt.styleHints.wheelScrollLines),
                                     Math.max(1, pageRows - 1))

    // The editor or search field owns keys. Arrows wrap, pages stop.
    function navigate(key) {
        const page = key === Qt.Key_PageUp || key === Qt.Key_PageDown
        if (!page && key !== Qt.Key_Up && key !== Qt.Key_Down) return false
        if (!count) return true
        stopWheel()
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
