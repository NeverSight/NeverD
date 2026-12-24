pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Two selectable text documents, one scroll position. File I/O, the index
// and all hunk actions stay in the original, reviewed unified diff.
FocusScope {
    id: split
    required property ProjectGit revision
    required property Menu textMenu
    required property string language
    required property font codeFont
    required property int patchRow
    signal rowActivated(int row)
    LayoutMirroring.enabled: false
    LayoutMirroring.childrenInherit: true
    readonly property var columns: revision.splitText()
    readonly property int gutter: Math.ceil(metrics.advanceWidth(
        String(Math.max(99, revision.lastLine)))) + 2 * Theme.spaceMedium
    readonly property real half: Math.floor((view.width - 1) / 2)
    readonly property int activeLine: revision.splitLine(patchRow)
    property bool movingCaret: false
    readonly property point selectedLines: before.selection.x ? before.selection : after.selection
    FontMetrics { id: metrics; font: split.codeFont }

    function alignRows() {
        before.document.alignReviewRows(after.document)
        before.updateRows()
        after.updateRows()
    }
    Timer {
        id: realign
        interval: 0
        onTriggered: split.alignRows()
    }
    Connections {
        target: split
        function onCodeFontChanged() { realign.start() }
    }
    function focusCode() {
        if (!before.input.activeFocus) after.input.forceActiveFocus(Qt.ShortcutFocusReason)
    }
    function moveTo(row) {
        const n = Math.max(1, revision.splitLine(row))
        movingCaret = true
        before.goTo(n)
        after.goTo(n)
        movingCaret = false
        pane.stopWheel()
        sideWheel.stop()
        view.cancelFlick()
        view.contentX = 0
        view.contentY = Math.max(0, Math.min(after.input.cursorRectangle.y - metrics.height,
                                             view.contentHeight - view.height))
    }
    function activate(side) {
        if (movingCaret || !side.input.activeFocus) return
        const pair = revision.splitRows(side.cursorLine)
        const row = side.original ? pair.x || pair.y : pair.y || pair.x
        if (!row) return
        rowActivated(row)
        const rect = side.input.cursorRectangle
        pane.stopWheel()
        sideWheel.stop()
        if (rect.y < view.contentY) view.contentY = rect.y
        else if (rect.y + rect.height > view.contentY + view.height) view.contentY = rect.y + rect.height - view.height
        const room = side.width - gutter - Theme.spaceSmall
        if (rect.x < view.contentX) view.contentX = rect.x
        else if (rect.x > view.contentX + room) view.contentX = rect.x - room
    }
    component Caption: Label {
        required property bool original
        required property string version
        font.pointSize: Theme.smallPointSize
        font.weight: Font.Medium
        color: Theme.text
        textFormat: Text.PlainText
        // Hashes don't identify the direction of a comparison. Keep the
        // sign in the number gutter and the caption on the code column.
        text: (original ? qsTranslate("ReviewView", "Before") : qsTranslate("ReviewView", "After"))
              + "  ·  " + version
        horizontalAlignment: Text.AlignLeft
        leftPadding: split.gutter
        Text {
            width: split.gutter - Theme.spaceMedium
            height: parent.height
            text: parent.original ? "−" : "+"
            textFormat: Text.PlainText
            font: split.codeFont
            color: parent.original ? Theme.replySyntax.removed : Theme.replySyntax.added
            horizontalAlignment: Text.AlignRight
            verticalAlignment: Text.AlignVCenter
        }
        rightPadding: Theme.spaceMedium
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        height: Theme.navigationHeight
    }
    component Side: Item {
        id: side
        required property bool original
        required property string caption
        readonly property alias input: code
        readonly property alias document: source
        readonly property point selection: code.selectionStart !== code.selectionEnd
            ? Qt.point(source.lineAt(code.selectionStart), source.lineAt(code.selectionEnd - 1))
            : Qt.point(0, 0)
        readonly property int cursorLine: code.cursorPosition ? source.lineAt(code.cursorPosition) : 1
        readonly property color mark: original ? Theme.replySyntax.removed : Theme.replySyntax.added
        readonly property var syntaxPalette: Theme.replySyntax
        property var rows: []
        width: split.half
        height: view.contentHeight
        function goTo(line) {
            code.deselect()
            code.cursorPosition = Math.max(0, source.lineStart(line))
        }
        function updateRows() {
            if (!visible || !view.height) return
            const first = Math.max(0, code.positionAt(0, view.contentY))
            const last = code.positionAt(0, view.contentY + view.height)
            rows = source.visibleLines(first, last < 0 ? code.length : last)
        }
        // Queue each gutter's own method. Closing split review can destroy
        // both sides before a pending scroll update reaches the next frame.
        Connections {
            target: view
            function onContentYChanged() { Qt.callLater(side.updateRows) }
            function onHeightChanged() { Qt.callLater(side.updateRows) }
        }
        onVisibleChanged: if (visible) Qt.callLater(updateRows)
        onSyntaxPaletteChanged: source.style(split.language, syntaxPalette)
        Component.onCompleted: {
            source.attach(code.textDocument)
            source.style(split.language, syntaxPalette)
            Qt.callLater(updateRows)
        }
        ProjectDocument { id: source }
        Repeater {
            model: side.rows.length
            delegate: Item {
                id: strip
                required property int index
                readonly property var entry: side.rows[index]
                readonly property rect rect: code.positionToRectangle(entry?.position ?? 0)
                readonly property point pair: split.revision.splitRows(entry?.number ?? 0)
                readonly property int row: side.original ? pair.x : pair.y
                readonly property point numbers: split.revision.lineNumbers(row)
                readonly property int number: side.original ? numbers.x : numbers.y
                readonly property bool changed: number !== 0 && pair.x !== pair.y
                readonly property bool picked: changed && split.revision.canStageHunk
                    && entry.number >= split.selectedLines.x && entry.number <= split.selectedLines.y
                readonly property point span: changed ? split.revision.splitSpan(row) : Qt.point(0, 0)
                width: side.width
                readonly property int next: source.lineStart((entry?.number ?? 0) + 1)
                height: next < 0 ? rect.height : code.positionToRectangle(next).y - rect.y
                y: rect.y
                Rectangle {
                    anchors.fill: parent
                    color: !strip.row || !strip.number ? Theme.replyHeader
                         : strip.changed && !Theme.highContrast ? Theme.diffPaper(side.mark, strip.picked)
                         : "transparent"
                }
                Rectangle {
                    visible: strip.changed
                    width: strip.picked ? 4 : 2
                    height: parent.height
                    color: side.mark
                }
                // The hunk under the caret is still apparent when both
                // changes fit above the fold and F7 does not scroll.
                Rectangle {
                    visible: strip.row && !strip.number && split.activeLine === strip.entry?.number
                    width: 2
                    height: parent.height
                    color: Theme.quiet
                }
                // A translucent word mark stays behind the syntax colours.
                // Keep it clipped to the text area, outside the gutter.
                Rectangle {
                    readonly property int start: strip.entry?.position ?? 0
                    readonly property real first: strip.span.y ? code.positionToRectangle(start + strip.span.x).x : 0
                    readonly property real last: strip.span.y ? code.positionToRectangle(start + strip.span.y).x : 0
                    visible: width > 0
                    x: split.gutter + Math.max(0, Math.min(first, last) - view.contentX)
                    width: Math.max(0, Math.min(side.width, split.gutter + Math.max(first, last) - view.contentX) - x)
                    height: strip.rect.height
                    y: strip.rect.y - strip.y
                    radius: 2
                    color: Theme.highContrast ? "transparent" : Theme.tint(side.mark, strip.picked ? 0.11 : 0.15)
                    border.width: Theme.highContrast ? 1 : 0
                    border.color: side.mark
                }
                Text {
                    width: split.gutter - Theme.spaceMedium
                    height: parent.height
                    text: strip.number || ""
                    textFormat: Text.PlainText
                    font: split.codeFont
                    horizontalAlignment: Text.AlignRight
                    verticalAlignment: Text.AlignVCenter
                    color: strip.changed ? side.mark
                         : split.activeLine === strip.entry?.number ? Theme.emphasis : Theme.lineNumber
                }
            }
        }
        Item {
            x: split.gutter
            width: Math.max(0, side.width - x)
            height: side.height
            clip: true
            TextEdit {
                id: code
                objectName: side.original ? "gitBeforeText" : "gitAfterText"
                x: -view.contentX
                width: Math.max(parent.width, Math.ceil(contentWidth))
                height: parent.height
                font: split.codeFont
                tabStopDistance: metrics.advanceWidth("    ")
                color: Theme.prose
                textFormat: TextEdit.PlainText
                text: split.columns[side.original ? 0 : 1] ?? ""
                wrapMode: TextEdit.NoWrap
                horizontalAlignment: Text.AlignLeft
                readOnly: true
                selectByMouse: true
                persistentSelection: true
                selectionColor: Theme.passageSelection
                selectedTextColor: Theme.passageSelectionText
                Accessible.name: side.caption
                ContextMenu.menu: split.textMenu
                onActiveFocusChanged: if (activeFocus) {
                    const peer = side.original ? after : before
                    peer.input.deselect()
                }
                onCursorPositionChanged: split.activate(side)
                onContentHeightChanged: Qt.callLater(side.updateRows)
            }
        }
    }
    Rectangle {
        id: header
        width: view.width
        height: Theme.navigationHeight
        color: Theme.replyHeader
        Caption {
            id: leftTitle
            objectName: "gitBeforeTitle"
            width: split.half
            original: true
            version: split.revision.diffBase ? split.revision.diffBase.slice(0, 8)
                 : split.revision.diffCommit ? qsTr("Parent") : split.revision.diffStaged ? "HEAD" : qsTr("Index")
        }
        Caption {
            id: rightTitle
            objectName: "gitAfterTitle"
            width: split.half
            x: split.half + 1
            original: false
            version: split.revision.diffCommit ? split.revision.diffCommit.slice(0, 8)
                 : split.revision.diffStaged ? qsTr("Index") : qsTr("Working tree")
        }
    }
    ScrollPane {
        id: pane
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        width: parent.width
        bottomPadding: horizontal.implicitHeight
        ScrollBar.horizontal: ThemedScrollBar {
            id: horizontal
            parent: pane
            y: pane.height - height
            width: pane.availableWidth
            active: pressed || hovered || view.moving || sideWheel.scrolling
            onPressedChanged: if (pressed) sideWheel.stop()
        }
        contentItem: Flickable {
            id: view
            objectName: "gitSplitViewport"
            clip: true
            contentHeight: Math.max(height, Math.max(before.input.contentHeight, after.input.contentHeight) + 2 * metrics.height)
            contentWidth: width + Math.max(0, Math.ceil(Math.max(before.input.contentWidth, after.input.contentWidth))
                                         + split.gutter + Theme.spaceMedium - split.half)
            onMovementStarted: sideWheel.stop()
            onContentWidthChanged: sideWheel.stop()
            WheelScroll {
                id: sideWheel
                viewport: view
                orientation: Qt.Horizontal
                step: Math.min(pane.wheelInput.step, split.half * 0.75)
            }
            VerticalWheel {
                enabled: sideWheel.enabled
                step: sideWheel.step
                acceptedModifiers: Qt.ShiftModifier
                onScroll: (distance, precise) => sideWheel.advance(distance, precise)
            }
            Side { id: before; original: true; caption: leftTitle.text; x: view.contentX }
            Side { id: after; original: false; caption: rightTitle.text; x: view.contentX + split.half + 1 }
        }
    }
    Rectangle {
        x: split.half
        width: 1
        height: parent.height
        color: Theme.navigationLine
    }
}
