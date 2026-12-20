import QtQuick
import NeverD.Harness

// Keep one native selection and one search coordinate space. Line numbers
// belong to the margin, never to the source or to the copied text.
MarkdownView {
    id: file
    required property string fileName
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
    wrapMode: longRun || previousLongRun ? TextEdit.WrapAnywhere : TextEdit.Wrap

    readonly property bool numbered: !!fileName && !markdown
    leftPadding: numbered ? gutter.width + Theme.spaceMedium : 0
    onRendered: {
        previousLongRun = longRun
        gutter.count = documentModel.sourceLineCount()
        Qt.callLater(gutter.updateRows)
    }
    onWidthChanged: Qt.callLater(gutter.updateRows)
    onHeightChanged: Qt.callLater(gutter.updateRows)
    onLeftPaddingChanged: Qt.callLater(gutter.updateRows)

    Item {
        id: gutter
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
                color: numberMouse.containsMouse || selected ? Theme.emphasis : Theme.lineNumber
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
