import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Pickers and filtered lists use a row-based wheel and page step.
// Scrolling browses the list; only explicit activation commits.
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
    // Grouped lists can step over just their actionable rows.
    function nextIndex(key, index, total) {
        const page = key === Qt.Key_PageUp || key === Qt.Key_PageDown
        if (!page && key !== Qt.Key_Up && key !== Qt.Key_Down) return undefined
        if (!total) return -1
        const up = key === Qt.Key_Up || key === Qt.Key_PageUp
        if (index < 0) return up ? total - 1 : 0
        if (page) return Math.max(0, Math.min(total - 1, index + (up ? -pageRows : pageRows)))
        return (index + (up ? -1 : 1) + total) % total
    }
    function navigate(key) {
        const index = nextIndex(key, currentIndex, count)
        if (index === undefined) return false
        if (index < 0) return true
        stopWheel()
        currentIndex = index
        positionViewAtIndex(currentIndex, ListView.Contain)
        return true
    }
}
