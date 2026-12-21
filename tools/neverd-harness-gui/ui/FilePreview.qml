import QtQuick
import NeverD.Harness

// Keep one native selection and one search coordinate space. Line numbers
// belong to the margin, never to the source or to the copied text.
MarkdownView {
    id: file
    required property string fileName
    required property string pathLabel
    signal seeking()
    property string overrideId: ""
    readonly property string detected: fileName ? documentModel.fileLanguage(fileName, source) : "plain"
    readonly property var modes: [
        {id: "plain", name: qsTr("Plain text")},
        {id: "generic", name: qsTr("Generic code")}
    ].concat(Array.from(documentModel.languages()))
    function modeName(id) { return modes.find(item => item.id === id).name }
    sourceLanguage: overrideId || detected
    markdown: sourceLanguage === "markdown"

    // Apply character wrapping before loading minified code. Keep it until
    // the old document has actually been replaced: changing the mode earlier
    // would reflow that same long line when switching or closing the file.
    readonly property bool longRun: documentModel.needsCharacterWrap(source)
    property bool previousLongRun: false
    property bool wordWrap: true
    readonly property bool unwrapped: numbered && !wordWrap
    wrapMode: unwrapped ? TextEdit.NoWrap
                        : longRun || previousLongRun ? TextEdit.WrapAnywhere : TextEdit.Wrap

    readonly property bool numbered: !!fileName && !markdown
    leftPadding: numbered ? gutter.width + Theme.spaceMedium : 0
    readonly property alias sourceLineCount: gutter.count
    readonly property bool hasSelection: selectionEnd > selectionStart
    // A selection ending at the start of the following line still refers
    // to the preceding line. With no visible cursor use the first visible
    // line, not a stale click hundreds of lines away.
    readonly property int firstLine: {
        if (!numbered || !viewport) return 1
        if (hasSelection || (cursorRectangle.y + cursorRectangle.height > viewport.contentY
                             && cursorRectangle.y < viewport.contentY + viewport.height))
            return documentModel.sourceLineNumber(selectionStart) || 1
        return gutter.rows[0]?.number ?? 1
    }
    readonly property int lastLine: hasSelection ? documentModel.sourceLineNumber(selectionEnd - 1) : firstLine
    readonly property string range: lastLine > firstLine ? firstLine + "-" + lastLine
        : targetColumn && targetLine === firstLine ? firstLine + ":" + targetColumn : String(firstLine)
    readonly property string location: pathLabel + ":" + range
    property var destination: null
    readonly property int targetLine: destination?.line ?? 0
    readonly property int targetColumn: destination?.column ?? 0
    onCursorPositionChanged: destination = null

    function moveTo(x, y) {
        seeking()
        viewport.cancelFlick()
        viewport.contentX = Math.max(0, Math.min(x, viewport.contentWidth - viewport.width))
        viewport.contentY = Math.max(0, Math.min(y, viewport.contentHeight - viewport.height))
    }
    // A wrap or resize can change the height of every preceding block.
    // Keep a document position and the partial row at the top edge.
    function bookmark() {
        const x = viewport.contentX, y = viewport.contentY
        const cursor = positionToRectangle(selectionStart)
        const onScreen = cursor.y >= y && cursor.y + cursor.height <= y + viewport.height
                         && cursor.x >= x + leftPadding && cursor.x <= x + viewport.width
        const start = onScreen ? selectionStart : positionAt(x + leftPadding, y + 1)
        return {x, y, start, dy: y - positionToRectangle(start).y, width, wrapMode}
    }
    function restore(mark) {
        if (mark.width === width && mark.wrapMode === wrapMode) {
            moveTo(mark.x, mark.y)
            return
        }
        const rect = positionToRectangle(mark.start)
        moveTo(unwrapped && rect.x > viewport.width ? rect.x - viewport.width / 2 : 0, rect.y + mark.dy)
    }
    function revealMatch(start, end) {
        const rect = positionToRectangle(start)
        const edge = positionToRectangle(end)
        let x = viewport.contentX, y = viewport.contentY
        if (unwrapped && (rect.x < x + leftPadding || edge.x > x + viewport.width))
            x = rect.x - leftPadding - Math.min(Theme.spaceLarge,
                Math.max(0, viewport.width - leftPadding - (edge.x - rect.x)))
        if (rect.y < y || rect.y + rect.height > y + viewport.height)
            y = rect.y - viewport.height / 3
        if (x !== viewport.contentX || y !== viewport.contentY) moveTo(x, y)
    }
    function jump(target, commit) {
        const {first, last, start} = target
        if (commit) {
            if (first === last) {
                deselect()
                cursorPosition = start
            } else {
                select(start, last === sourceLineCount ? length : documentModel.sourcePosition(last + 1) - 1)
            }
        }
        const column = target.hasColumn ? start - documentModel.sourcePosition(first) + 1 : 0
        positionJump(start, commit && first !== last ? 0 : first, column)
    }
    function positionJump(start, line, column) {
        const rect = positionToRectangle(start)
        const left = unwrapped && column && rect.x >= viewport.width - Theme.spaceLarge
            ? rect.x - leftPadding - (viewport.width - leftPadding) / 3 : 0
        moveTo(left, rect.y - viewport.height / 3)
        destination = {start, line, column, x: viewport.contentX, y: viewport.contentY}
    }
    function reflow() {
        // Closing the picker and resizing a dock can settle on different
        // frames. Follow the jump through rewrap, not through a user scroll.
        const mark = destination
        // Flickable rounds the offsets to whole pixels on resize.
        if (mark && numbered && Math.abs(mark.x - viewport.contentX) < 1
                && Math.abs(mark.y - viewport.contentY) < 1)
            positionJump(mark.start, mark.line, mark.column)
        gutter.updateRows()
    }
    onRendered: {
        previousLongRun = longRun
        gutter.count = documentModel.sourceLineCount()
        Qt.callLater(gutter.updateRows)
    }
    onWidthChanged: Qt.callLater(file.reflow)
    onHeightChanged: Qt.callLater(gutter.updateRows)
    onLeftPaddingChanged: Qt.callLater(gutter.updateRows)

    // Keep source coordinates independent of the horizontal scroll range.
    // Highlight a requested line without changing the native selection
    // during a tentative jump.
    Rectangle {
        readonly property var entry: file.targetLine ? gutter.rows.find(row => row.number === file.targetLine) : null
        visible: !!entry
        z: -1
        x: file.viewport?.contentX ?? 0
        width: file.viewport?.width ?? 0
        y: visible ? file.positionToRectangle(entry.position).y : 0
        readonly property rect last: visible ? file.positionToRectangle(entry.end) : Qt.rect(0, 0, 0, 0)
        height: last.y + last.height - y
        color: Theme.highContrast ? "transparent" : Theme.hover
        border.width: Theme.highContrast ? 1 : 0
        border.color: Theme.focusBorder
        Rectangle {
            // The reader is read-only: locate the requested column without
            // stealing the user's selection during a tentative jump.
            visible: file.targetColumn > 0 && !!parent.entry
            readonly property rect caret: visible
                ? file.positionToRectangle(parent.entry.position + file.targetColumn - 1) : Qt.rect(0, 0, 0, 0)
            x: caret.x - parent.x
            y: caret.y - parent.y
            width: 2
            height: caret.height
            color: Theme.highContrast ? Theme.emphasis : Theme.activityInk
        }
    }
    Rectangle {
        // Mask the scrolled glyphs under the pinned margin, not under
        // the selection or the horizontal scroll thumb.
        visible: file.unwrapped && x > 0
        x: gutter.x
        width: file.leftPadding
        height: file.height
        color: Theme.content
    }
    Item {
        id: gutter
        x: file.viewport?.contentX ?? 0
        objectName: "sourceGutter"
        visible: file.numbered
        property int count: 1
        property var rows: []
        width: Math.ceil(metrics.advanceWidth(String(Math.max(99, count))))
        height: file.height
        LayoutMirroring.enabled: false
        LayoutMirroring.childrenInherit: true

        FontMetrics {
            id: metrics
            font.family: "JetBrains Mono NL"
            font.pointSize: file.codePointSize
        }
        // Use TextEdit's actual positions: a long line may occupy several
        // rows, an empty line one. Allocate labels only for the viewport.
        function updateRows() {
            if (!file.ready || !file.numbered || !file.viewport) {
                rows = []
                return
            }
            const top = Math.max(0, file.viewport.contentY)
            const bottom = Math.min(file.height, top + file.viewport.height)
            const first = Math.max(0, file.positionAt(file.leftPadding, top))
            const last = file.positionAt(file.leftPadding, bottom)
            rows = file.documentModel.sourceLines(first, last < 0 ? file.length : last)
        }
        // Exclude the paragraph separator after the final selected line.
        // Extend from the same logical line even when Shift crosses it.
        function selectLine(row, extend) {
            file.forceActiveFocus(Qt.MouseFocusReason)
            if (!extend) {
                file.select(row.position, row.end)
                return
            }
            const anchor = file.cursorPosition === file.selectionEnd
                         ? file.selectionStart : file.selectionEnd
            const start = file.documentModel.sourceLines(anchor, anchor)[0]
            if (row.position < start.position) file.select(start.end, row.position)
            else file.select(start.position, row.end)
        }
        Connections {
            target: file.numbered ? file.viewport : null
            function onContentYChanged() { Qt.callLater(gutter.updateRows) }
            function onHeightChanged() { Qt.callLater(gutter.updateRows) }
        }
        Repeater {
            model: gutter.rows.length
            delegate: Text {
                required property int index
                readonly property var entry: gutter.rows[index]
                readonly property rect line: file.positionToRectangle(entry?.position ?? 0)
                text: entry?.number ?? ""
                textFormat: Text.PlainText
                font: metrics.font
                readonly property bool selected: !!entry && file.selectionStart < entry.end
                                                 && file.selectionEnd > entry.position
                                                 && file.selectionStart !== file.selectionEnd
                color: numberMouse.containsMouse || selected ? Theme.emphasis
                     : entry?.number === file.targetLine ? Theme.activityInk : Theme.lineNumber
                horizontalAlignment: Text.AlignRight
                verticalAlignment: Text.AlignVCenter
                width: gutter.width
                y: line.y
                height: line.height
                Accessible.ignored: true
                MouseArea {
                    id: numberMouse
                    anchors.fill: parent
                    anchors.rightMargin: -Theme.spaceSmall
                    cursorShape: Qt.PointingHandCursor
                    hoverEnabled: true
                    onClicked: mouse => gutter.selectLine(entry, mouse.modifiers & Qt.ShiftModifier)
                }
            }
        }
    }
}
