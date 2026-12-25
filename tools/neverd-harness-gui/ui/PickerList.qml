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

    // Software Shapes can paint through an empty clip. Keep both icon
    // slots, but cull glyphs outside the list. A layer on a retiring row
    // can outlive the popup when we filter and immediately close it.
    function showRowIcons(row) {
        if (GraphicsInfo.api !== GraphicsInfo.Software) return true
        const center = row.y + row.height / 2 - rows.contentY
        return center > -Theme.iconSize / 2 && center < rows.height + Theme.iconSize / 2
    }

    // Only fixed-height choosers opt in. Move the paper, never the
    // delegate, so a fast Return always belongs to the new row.
    property color selectionFill: "transparent"
    property bool singleStep: false
    highlightFollowsCurrentItem: selectionFill.a === 0
    highlight: selectionFill.a > 0 ? paper : null
    Component {
        id: paper
        Rectangle {
            id: selection
            width: rows.currentItem?.width ?? 0
            height: rows.rowHeight
            y: rows.currentItem?.y ?? 0
            color: rows.selectionFill
            radius: Theme.toolRadius
            Behavior on y {
                id: slide
                enabled: rows.singleStep && Theme.motionAllowed
                         && Math.abs(slide.targetValue - selection.y) <= rows.rowHeight
                NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
            }
        }
    }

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
    function navigate(key, repeated = false) {
        const index = nextIndex(key, currentIndex, count)
        if (index === undefined) return false
        if (index < 0) return true
        const target = (index - currentIndex) * rowHeight + (currentItem?.y ?? 0)
        singleStep = selectionFill.a > 0 && !repeated && !scrolling && !!currentItem
                     && Math.abs(index - currentIndex) === 1 && (key === Qt.Key_Up || key === Qt.Key_Down)
                     && currentItem.y >= contentY && currentItem.y + rowHeight <= contentY + height
                     && target >= contentY && target + rowHeight <= contentY + height
        stopWheel()
        currentIndex = index
        positionViewAtIndex(currentIndex, ListView.Contain)
        return true
    }
}
