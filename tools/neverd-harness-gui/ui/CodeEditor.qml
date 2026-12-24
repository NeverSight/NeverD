pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness
import "SourceLocation.js" as SourceLocation

// A tab owns its native, plain-text document, selection, undo history and
// scroll position. Syntax colors are layout ranges, never rich-text edits.
FocusScope {
    id: page
    objectName: diff ? "gitDiffPage" : "editorPage"
    required property bool acceptShortcuts
    property var revision: null
    property var reviewed: null
    readonly property bool peeking: peek.active
    readonly property bool canPeek: !!reviewed && reviewed.hunkCount > 0 && !searching
    onCanPeekChanged: if (!canPeek) peek.active = false
    property bool mayStage: false
    signal leavingLocation()
    signal revealChange(int row)
    signal applyChange(int row)
    signal listChanges()
    readonly property var changeSet: canPeek ? reviewed : showHunks && !searching ? revision : null
    readonly property int markedBlock: canPeek ? reviewed.hunkAt(reviewed.changeAt(line).x) : currentHunk
    readonly property int currentHunk: showHunks ? revision.hunkAt(line) : 0
    readonly property bool diff: !!revision
    readonly property bool showHunks: diff && revision.hunkCount > 0
    // A selection ending at column one excludes the next line. Even a
    // selection containing only context disarms the whole-block action.
    readonly property point selectedLines: {
        if (!showHunks || !revision.canStageHunk) return Qt.point(0, 0)
        if (sideBySide) return split.view?.selectedLines ?? Qt.point(0, 0)
        if (editor.selectionStart === editor.selectionEnd) return Qt.point(0, 0)
        return Qt.point(buffer.lineAt(editor.selectionStart), buffer.lineAt(editor.selectionEnd - 1))
    }
    readonly property bool selecting: selectedLines.x > 0
    readonly property point counts: selecting
        ? revision.selectionCounts(selectedLines.x, selectedLines.y, sideBySide)
        : Qt.point(revision?.additions ?? 0, revision?.deletions ?? 0)
    property string diffTitle
    readonly property string revisionLabel: !revision?.diffCommit ? ""
        : (revision.diffBase ? revision.diffBase.slice(0, 8) + " → " : "") + revision.diffCommit.slice(0, 8)
    property bool sideBySide: false
    // Leave each side at least 24 columns plus its line-number gutter.
    readonly property bool splitAvailable: showHunks && width >= Math.max(500, 128 + metrics.advanceWidth("0") * 48)
    onSplitAvailableChanged: if (!splitAvailable && sideBySide) setSplit(false)
    property alias document: buffer
    readonly property alias input: editor
    readonly property bool dirty: !diff && buffer.modified
    readonly property bool searching: !!mode
    readonly property string title: diff ? diffTitle : buffer.relativePath
    readonly property string filename: title.split("/").pop()
    property bool wrapped: false
    property string mode
    property string note
    property bool ready: false
    property int line: 1
    property int column: 1
    property var rows: []
    readonly property var syntaxPalette: Theme.replySyntax
    readonly property string language: diff ? "diff" : buffer.language
    readonly property string languageTitle: {
        if (diff) return "Diff"
        if (language === "plain") return qsTranslate("FilePreview", "Plain text")
        const modes = tools.languages()
        return modes.find(mode => mode.id === language)?.name ?? qsTranslate("FilePreview", "Generic code")
    }
    ProjectDocument { id: buffer }
    MarkdownDocument { id: tools }
    Component.onCompleted: {
        buffer.attach(editor.textDocument)
        ready = true
        restyle()
    }
    function restyle() {
        if (ready) buffer.style(language, syntaxPalette)
    }
    onLanguageChanged: restyle()
    onSyntaxPaletteChanged: restyle()
    onVisibleChanged: {
        if (!visible && mode === "line") closeSearch()
        if (visible && ready) Qt.callLater(updateRows)
    }
    function showDiff(name, content) {
        const keepSplit = sideBySide
        sideBySide = false
        diffTitle = name
        editor.text = content
        // Open read-only history on the first hunk, not the patch preamble.
        // Keep staging an explicit choice for index and worktree reviews.
        reset(revision.diffCommit && revision.hunkCount ? revision.nextHunk(0, false) : 1)
        if (keepSplit && splitAvailable) setSplit(true)
    }
    function setSplit(enabled) {
        if (enabled && searching) closeSearch()
        editor.deselect()
        sideBySide = enabled
        if (visible) focusEditor()
        if (!enabled) Qt.callLater(reveal)
    }
    function reset(first = 1) {
        departure = null
        editor.cursorPosition = 0
        scroller.contentY = scroller.contentX = 0
        closeSearch()
        restyle()
        // Move the caret before accepting keys. Only the layout needs
        // another frame: a queued jump could undo the user's first F7.
        if (first !== 1) jump(first)
        Qt.callLater(reveal)
    }
    // A closed file leaves a location, not an undo stack, selection or
    // copy of its contents. Reopen always reads the project file afresh.
    function location() {
        return { path: buffer.path, line, column, wrapped, left: departure?.x ?? scroller.contentX,
                 top: departure?.y ?? scroller.contentY }
    }
    function restore(point) {
        wrapped = point.wrapped
        editor.cursorPosition = buffer.restorePosition(point.line, point.column)
        scroller.contentX = point.left
        scroller.contentY = point.top
        Qt.callLater(reveal)
    }
    // Keep a live selection, not offsets into a possibly edited document.
    // Do not rewind the user's wrap setting, search term or undo stack.
    property bool resuming: false
    function selectionAnchor() {
        return editor.selectionStart === editor.cursorPosition ? editor.selectionEnd : editor.selectionStart
    }
    function atVisit(point) {
        const range = buffer.resolveMark(point.mark)
        return range.x === selectionAnchor() && range.y === editor.cursorPosition
    }
    function visit() {
        const rect = editor.cursorRectangle
        const x = rect.x - (departure?.x ?? scroller.contentX)
        const y = rect.y - (departure?.y ?? scroller.contentY)
        const inView = x >= 0 && y >= 0 && x < scroller.width && y < scroller.height
        return { page, mark: buffer.mark(selectionAnchor(), editor.cursorPosition), x, y, inView }
    }
    function resumeVisit(point) {
        const range = buffer.resolveMark(point.mark)
        if (range.x < 0) return
        // Keep the caret in its old place on screen even after an insertion
        // above it. Do not force it back into view if the reader scrolled away.
        resuming = true
        editor.select(range.x, range.y)
        resuming = false
        const rect = editor.cursorRectangle
        const x = point.inView ? Math.min(point.x, scroller.width - rect.width) : point.x
        const y = point.inView ? Math.min(point.y, scroller.height - rect.height) : point.y
        pan(rect.x - x, rect.y - y)
    }
    function focusEditor() {
        if (split.view) split.view.focusCode()
        else editor.forceActiveFocus(Qt.ShortcutFocusReason)
    }
    function copyPath() { tools.copyText(title) }
    function copyLocation() {
        const start = editor.selectionStart
        const first = buffer.lineAt(start)
        const last = buffer.lineAt(Math.max(start, editor.selectionEnd - 1))
        const location = last > first ? first + "-" + last : first + ":" + (start - buffer.lineStart(first) + 1)
        tools.copyText(title + ":" + location)
    }
    function destination(address) {
        return SourceLocation.parse(address, buffer.lineAt(editor.length), editor.length, buffer)
    }
    function jump(address, remember = false) {
        const target = destination(address)
        note = target ? "" : qsTr("No such line or column")
        if (!target) return false
        const start = target.start
        const end = target.first === target.last ? start
            : target.last === buffer.lineAt(editor.length) ? editor.length : buffer.lineStart(target.last + 1) - 1
        if (remember && !diff && (editor.cursorPosition !== start || editor.selectionStart !== start
                                  || editor.selectionEnd !== end))
            leavingLocation()
        editor.select(end, start)
        reveal()
        return true
    }
    function updateRows() {
        if (!ready || !visible || sideBySide || scroller.width <= 0) return
        const top = Math.max(0, scroller.contentY)
        const first = Math.max(0, editor.positionAt(0, top))
        const last = editor.positionAt(0, Math.min(editor.height, top + scroller.height))
        rows = buffer.visibleLines(first, last < 0 ? editor.length : last)
        if (peek.card) peek.align()
    }
    function pan(left, top) {
        pane.stopWheel()
        sideWheel.stop()
        scroller.cancelFlick()
        scroller.contentY = Math.max(0, Math.min(top, scroller.contentHeight - scroller.height))
        scroller.contentX = wrapped ? 0 : Math.max(0, Math.min(left, scroller.contentWidth - scroller.width))
        updateRows()
    }
    function reveal() {
        if (!visible || !ready || sideBySide) return
        const rect = editor.cursorRectangle
        let top = scroller.contentY
        const margin = Math.min(2 * metrics.height, scroller.height / 4)
        if (rect.y < top) top = rect.y - margin
        else if (rect.y + rect.height > top + scroller.height) top = rect.y + rect.height + margin - scroller.height
        let left = scroller.contentX
        const edge = Theme.spaceMedium
        if (rect.x < left) left = rect.x - edge
        else if (rect.x + edge > left + scroller.width) left = rect.x + edge - scroller.width
        pan(left, top)
    }
    function trackCursor() {
        if (!ready) return
        line = buffer.lineAt(editor.cursorPosition)
        column = editor.cursorPosition - buffer.lineStart(line) + 1
        if (editor.activeFocus && !resuming) Qt.callLater(reveal)
    }
    readonly property bool finding: mode === "find" || mode === "replace"
    readonly property string optionKeys: Qt.platform.os === "osx" ? "Ctrl+Alt+" : "Alt+"
    property point matchInfo: Qt.point(0, 0)
    Timer {
        id: recount
        interval: 90
        onTriggered: {
            const at = editor.selectionEnd - editor.selectionStart === term.length ? editor.selectionStart : -1
            page.matchInfo = buffer.matchCount(term.text, at, exact.checked, whole.checked)
        }
    }
    function refreshMatches() {
        if (!ready || !finding) return
        note = ""
        if (term.length) recount.restart()
        else recount.stop()
    }
    function clearScope() {
        recount.stop()
        scoped.checked = false
        buffer.clearFind()
    }
    // A tentative location moves only the viewport. Keep even a backwards
    // selection live; a committed jump records the view before the preview.
    property var departure: null
    property var preview: null
    function leavePreview() {
        preview = null
        if (departure) pan(departure.x, departure.y)
        departure = null
    }
    // Resizing a wrapped document changes both the first displayed
    // baseline and the height of a preview, even without any edits.
    function textLayoutChanged() {
        if (preview) previewLine()
        else updateRows()
    }
    function previewLine() {
        if (!departure) return
        note = ""
        const target = destination(term.text)
        if (!target) {
            preview = null
            pan(departure.x, departure.y)
            return
        }
        const first = editor.positionToRectangle(target.start)
        const end = buffer.lineStart(target.last + 1)
        const last = editor.positionToRectangle(end < 0 ? editor.length : end - 1)
        const height = last.y + last.height - first.y
        preview = {top: first.y, height, first: target.first, last: target.last,
                   column: target.hasColumn ? first : null}
        const inset = Math.max(0, (scroller.height - height) / 2)
        pan(first.x - scroller.width / 2, first.y - inset)
    }
    function search(action) {
        if (!visible) return
        leavePreview()
        // Search the full patch, including headers and both sides.
        if (sideBySide) setSplit(false)
        note = ""
        mode = action
        if (action === "line") {
            clearScope()
            term.text = String(line)
            departure = Qt.point(scroller.contentX, scroller.contentY)
        } else if (!scoped.checked && editor.selectedText && !editor.selectedText.includes("\n")) {
            term.text = editor.selectedText
        } else if (term.lastMode === "line") {
            term.clear()
        }
        term.lastMode = action
        refreshMatches()
        term.forceActiveFocus(Qt.ShortcutFocusReason)
        term.selectAll()
    }
    function closeSearch() {
        leavePreview()
        mode = ""
        clearScope()
        note = ""
        if (visible) focusEditor()
    }
    function next(previous, from = -1) {
        if (mode === "line") {
            leavePreview()
            if (jump(term.text, true)) closeSearch()
            else departure = Qt.point(scroller.contentX, scroller.contentY)
            return
        }
        if (!term.length) return
        const start = from >= 0 ? from : previous ? editor.selectionStart : editor.selectionEnd
        const pos = buffer.findText(term.text, start, previous, exact.checked, whole.checked)
        note = pos < 0 ? qsTr("No matches") : ""
        if (pos >= 0) {
            editor.select(pos, pos + term.length)
            reveal()
        }
    }
    function replaceCurrent() {
        if (!term.length || diff) return
        const start = editor.selectionStart
        if (editor.selectionEnd - start !== term.length ||
            buffer.findText(term.text, start, false, exact.checked, whole.checked) !== start) {
            next(false)
            return
        }
        editor.cursorPosition = buffer.replace(start, editor.selectionEnd, replaceWith.text)
        next(false)
    }
    function replaceAll() {
        if (!term.length || diff) return
        const count = buffer.replaceAll(term.text, replaceWith.text, exact.checked, whole.checked)
        note = count < 0 ? qsTr("Replacement exceeds the file size limit.") : qsTr("Replaced: %1").arg(count)
        reveal()
    }
    // Show the reviewed change beside the working line. Scrolling to another
    // hunk must not move the insertion point or collapse a selection.
    function previewChange(row, atLine = 0) {
        if (!canPeek || !row) return
        const start = buffer.lineStart(atLine || Math.max(1, reviewed.workingLine(row)))
        if (start < 0 || frame.height < 2 * (Theme.rowHeight + 2 * metrics.height)) {
            revealChange(row)
            return
        }
        const rect = editor.positionToRectangle(start)
        if (!peek.active) peek.origin = scroller.contentY
        pane.stopWheel()
        scroller.cancelFlick()
        if (rect.y < scroller.contentY || rect.y + rect.height > scroller.contentY + scroller.height) {
            const top = rect.y - scroller.height / 4
            scroller.contentY = Math.max(0, Math.min(top, scroller.contentHeight - scroller.height))
        }
        peek.position = start
        peek.active = true
        peek.align()
        peek.card.present(row)
    }
    Loader {
        id: peek
        active: false
        readonly property GitHunkPreview card: item as GitHunkPreview
        property int position: 0
        property real origin: 0
        // Keep the card attached to its line on rewrap or wheel scrolling.
        function align() {
            const rect = editor.positionToRectangle(position)
            const top = rect.y - scroller.contentY
            if (top + rect.height <= 0 || top >= scroller.height) card.close()
            else card.anchor = Qt.rect(0, top, 0, rect.height)
        }
        sourceComponent: GitHunkPreview {
            parent: frame
            review: page.reviewed
            onNavigate: row => page.previewChange(row)
            onExpand: row => {
                close()
                page.revealChange(row)
            }
            onDismiss: {
                close()
                scroller.contentY = peek.origin
            }
            onClosed: peek.active = false
        }
    }
    function change(backward) {
        focusChange(revision.nextHunk(line, backward))
    }
    function focusChange(target) {
        if (!target) return
        focusEditor()
        jump(target)
        if (split.view) {
            split.view.moveTo(target)
            return
        }
        // Show the change even when the hunk header was near the bottom.
        scroller.contentX = 0
        scroller.contentY = Math.max(0, Math.min(editor.cursorRectangle.y - metrics.height,
                                                scroller.contentHeight - scroller.height))
    }
    function toggleWrap() {
        if (sideBySide) setSplit(false)
        wrapped = !wrapped
        if (preview) Qt.callLater(previewLine)
        else Qt.callLater(reveal)
    }
    // A selection ending at column one does not include the next line.
    // Replace one span so the operation has a single native undo step.
    function arrangeLines(down, duplicate) {
        const start = editor.selectionStart, end = editor.selectionEnd
        const backwards = editor.cursorPosition === start
        const first = buffer.lineAt(start)
        const last = buffer.lineAt(end > start ? end - 1 : end)
        const begin = buffer.lineStart(first)
        const next = buffer.lineStart(last + 1)
        const stop = next < 0 ? editor.length : next - 1
        const block = editor.getText(begin, stop)
        let offset = 0
        if (duplicate) {
            buffer.replace(begin, stop, block + "\n" + block)
            if (down) offset = block.length + 1
        } else if (down) {
            if (next < 0 || next === editor.length) return
            const following = buffer.lineStart(last + 2)
            const until = following < 0 ? editor.length : following - 1
            const neighbor = editor.getText(next, until)
            buffer.replace(begin, until, neighbor + "\n" + block)
            offset = neighbor.length + 1
        } else {
            if (first === 1 || begin === editor.length) return
            const previous = buffer.lineStart(first - 1)
            const neighbor = editor.getText(previous, begin - 1)
            buffer.replace(previous, stop, block + "\n" + neighbor)
            offset = previous - begin
        }
        const left = start + offset, right = Math.min(editor.length, end + offset)
        editor.select(backwards ? right : left, backwards ? left : right)
        reveal()
    }
    // Insert next to the caret's line, not into the selected text.
    function insertLine(above) {
        const n = buffer.lineAt(editor.cursorPosition)
        const begin = buffer.lineStart(n)
        const next = buffer.lineStart(n + 1)
        const end = next < 0 ? editor.length : next - 1
        const indent = editor.getText(begin, end).match(/^[ \t]*/)[0]
        if (above) {
            buffer.replace(begin, begin, indent + "\n")
            editor.cursorPosition = begin + indent.length
        } else {
            editor.cursorPosition = buffer.replace(end, end, "\n" + indent)
        }
        reveal()
    }
    function deleteLines() {
        const start = editor.selectionStart
        const first = buffer.lineStart(buffer.lineAt(start))
        const last = buffer.lineAt(Math.max(start, editor.selectionEnd - 1))
        const next = buffer.lineStart(last + 1)
        // At EOF the separator belongs to the preceding line.
        const begin = next < 0 && first ? first - 1 : first
        editor.cursorPosition = buffer.replace(begin, next < 0 ? editor.length : next, "")
        reveal()
    }
    function editKey(event) {
        if (diff || editor.inputMethodComposing) return
        const modifiers = event.modifiers & ~Qt.ShiftModifier
        if (modifiers === Qt.AltModifier && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)) {
            event.accepted = true
            arrangeLines(event.key === Qt.Key_Down, event.modifiers & Qt.ShiftModifier)
            return
        }
        if (modifiers) return
        const start = editor.selectionStart, end = editor.selectionEnd
        const first = buffer.lineStart(buffer.lineAt(start))
        if (event.key === Qt.Key_Enter || event.key === Qt.Key_Return) {
            const leading = editor.getText(first, start).match(/^[ \t]*/)[0]
            if (!leading) return
            editor.cursorPosition = buffer.replace(start, end, "\n" + leading)
        } else if (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab) {
            const undo = event.key === Qt.Key_Backtab || (event.modifiers & Qt.ShiftModifier)
            const indent = buffer.indentation
            if (start === end && !undo) {
                const insert = indent === "\t" ? indent : indent.slice((start - first) % indent.length)
                editor.cursorPosition = buffer.replace(start, end, insert)
            } else {
                // A selection ending on column one excludes that line.
                // Read complete lines so Backtab sees the whole indent.
                const last = buffer.lineAt(end > start ? end - 1 : end)
                const next = buffer.lineStart(last + 1)
                const stop = next < 0 ? editor.length : next - 1
                const original = editor.getText(first, stop)
                const remove = indent.length === 2 ? /^(?:\t| {1,2})/gm : /^(?:\t| {1,4})/gm
                const updated = undo ? original.replace(remove, "") : original.replace(/^/gm, indent)
                if (original !== updated) {
                    const until = buffer.replace(first, stop, updated)
                    if (start !== end) editor.select(first, until)
                    else editor.cursorPosition = Math.max(first, start + updated.length - original.length)
                }
            }
        } else return
        event.accepted = true
    }
    FontMetrics { id: metrics; font: editor.font }
    readonly property bool lineKeys: acceptShortcuts && editor.activeFocus && !diff && !editor.inputMethodComposing
    Shortcut {
        id: belowKey
        enabled: page.lineKeys
        sequences: ["Ctrl+Return", "Ctrl+Enter"]
        onActivated: page.insertLine(false)
    }
    Shortcut {
        id: aboveKey
        enabled: page.lineKeys
        sequences: ["Ctrl+Shift+Return", "Ctrl+Shift+Enter"]
        onActivated: page.insertLine(true)
    }
    Shortcut {
        id: deleteKey
        enabled: page.lineKeys && editor.length > 0
        sequence: "Ctrl+Shift+K"
        onActivated: page.deleteLines()
    }
    Shortcut {
        enabled: page.acceptShortcuts && editor.activeFocus && !page.diff
        sequence: "Ctrl+Shift+C"
        autoRepeat: false
        onActivated: page.copyLocation()
    }
    Shortcut { enabled: page.visible && page.acceptShortcuts; sequence: "Ctrl+F"; onActivated: page.search("find") }
    Shortcut { enabled: page.visible && page.acceptShortcuts && !page.diff; sequence: "Ctrl+H"; onActivated: page.search("replace") }
    Shortcut {
        enabled: page.visible && page.acceptShortcuts
        sequences: ["Ctrl+L", Qt.platform.os === "osx" ? "Meta+G" : "Ctrl+G"]
        onActivated: page.search("line")
    }
    Shortcut { enabled: page.visible && page.acceptShortcuts; sequence: "Alt+Z"; onActivated: page.toggleWrap() }
    Shortcut {
        enabled: page.visible && page.acceptShortcuts && page.finding
        id: wholeKey
        sequence: page.optionKeys + "W"
        onActivated: whole.click()
    }
    Shortcut {
        enabled: page.visible && page.acceptShortcuts && page.finding && scoped.enabled
        id: selectionKey
        sequence: page.optionKeys + "L"
        onActivated: scoped.click()
    }
    Shortcut { enabled: page.visible && page.acceptShortcuts && page.searching; sequence: "F3"; onActivated: page.next(false) }
    Shortcut { enabled: page.visible && page.acceptShortcuts && page.searching; sequence: "Shift+F3"; onActivated: page.next(true) }
    Shortcut {
        id: listChangesKey
        enabled: page.visible && page.acceptShortcuts && changes.visible && changes.enabled
        sequence: "Ctrl+Shift+J"
        autoRepeat: false
        onActivated: page.listChanges()
    }
    Shortcut {
        enabled: page.acceptShortcuts && editor.activeFocus && page.canPeek
        sequence: "Alt+F5"
        onActivated: page.previewChange(page.reviewed.workingHunk(page.line, false))
    }
    Shortcut {
        enabled: page.acceptShortcuts && editor.activeFocus && page.canPeek
        sequence: "Shift+Alt+F5"
        onActivated: page.previewChange(page.reviewed.workingHunk(page.line, true))
    }
    Shortcut { enabled: page.visible && page.acceptShortcuts && page.showHunks; sequence: "F7"; onActivated: page.change(false) }
    Shortcut { enabled: page.visible && page.acceptShortcuts && page.showHunks; sequence: "Shift+F7"; onActivated: page.change(true) }
    Shortcut {
        id: stageKey
        sequences: ["Ctrl+Return", "Ctrl+Enter"]
        enabled: page.acceptShortcuts && (editor.activeFocus || split.activeFocus) && stageBlock.visible && stageBlock.enabled
        autoRepeat: false
        onActivated: stageBlock.click()
    }
    Keys.onEscapePressed: event => {
        event.accepted = searching
        if (searching) closeSearch()
    }

    component FindTool: ActionButton {
        implicitWidth: Theme.navigationHeight
        implicitHeight: Theme.navigationHeight
    }
    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        GridLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.spaceSmall
            visible: page.searching
            columns: page.finding && width < options.implicitWidth + 210 ? 1 : 2
            rowSpacing: Theme.spaceTiny
            columnSpacing: Theme.spaceSmall
            QueryField {
                id: term
                objectName: "editorFind"
                property string lastMode
                Layout.fillWidth: true
                Layout.minimumWidth: 60
                implicitHeight: Theme.navigationHeight
                glyph: page.mode === "line" ? "go_to" : "search"
                placeholderText: page.mode === "line"
                    ? qsTranslate("SourceBar", "Line, line:column or range, e.g. 12, 12:4 or 12-18") : qsTr("Find")
                onTextChanged: {
                    if (page.mode === "line") page.previewLine()
                    else page.refreshMatches()
                }
                onAccepted: page.next(false)
                Keys.onPressed: event => {
                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) &&
                            (event.modifiers & Qt.ShiftModifier) && !inputMethodComposing) {
                        page.next(true)
                        event.accepted = true
                    }
                }
            }
            RowLayout {
                id: options
                spacing: 0
                Layout.alignment: Qt.AlignRight
                Label {
                    visible: page.mode === "line" && page.width > 470
                    Layout.maximumWidth: page.width / 3
                    Layout.rightMargin: Theme.spaceSmall
                    elide: Text.ElideMiddle
                    textFormat: Text.PlainText
                    color: Theme.secondary
                    font.pointSize: Theme.smallPointSize
                    text: {
                        if (!visible) return ""
                        const count = buffer.lineAt(editor.length)
                        if (!page.preview) return "1 – " + count
                        const {first, last} = page.preview
                        return qsTranslate("SourceBar", "Line %1 / %2").arg(first === last ? first : first + "–" + last).arg(count)
                    }
                }
                Label {
                    objectName: "editorMatches"
                    textFormat: Text.PlainText
                    visible: page.finding && page.width >= 310
                    Layout.preferredWidth: Math.ceil(Theme.baseMetrics.advanceWidth("99 / 99")) + Theme.spaceSmall
                    Layout.maximumWidth: page.width / 4
                    horizontalAlignment: Text.AlignHCenter
                    text: term.length ? page.matchInfo.x + " / " + page.matchInfo.y : ""
                    color: page.matchInfo.y ? Theme.secondary : Theme.attention
                    font.pointSize: Theme.smallPointSize
                    elide: Text.ElideLeft
                    ThemedToolTip { visible: matchesHover.hovered && parent.truncated; text: parent.text }
                    HoverHandler { id: matchesHover }
                }
                FindTool {
                    id: exact
                    objectName: "editorMatchCase"
                    visible: page.finding
                    glyph: "case_sensitive"
                    hint: qsTr("Match case")
                    checkable: true
                    onClicked: page.refreshMatches()
                }
                FindTool {
                    id: whole
                    objectName: "editorWholeWord"
                    visible: page.finding
                    glyph: "whole_word"
                    hint: qsTr("Match whole word") + " · " + wholeKey.nativeText
                    checkable: true
                    onClicked: page.refreshMatches()
                }
                FindTool {
                    id: scoped
                    objectName: "editorFindSelection"
                    visible: page.finding
                    enabled: checked || editor.selectionStart !== editor.selectionEnd
                    glyph: "list_selection"
                    hint: qsTr("Find in selection") + " · " + selectionKey.nativeText
                    checkable: true
                    onClicked: {
                        if (checked) checked = buffer.limitFind(editor.selectionStart, editor.selectionEnd)
                        else buffer.clearFind()
                        page.refreshMatches()
                    }
                }
                FindTool {
                    visible: page.finding
                    glyph: "parent_dir"
                    hint: qsTr("Previous match")
                    onClicked: page.next(true)
                }
                FindTool {
                    glyph: page.mode === "line" ? "enter" : "latest"
                    hint: page.mode === "line" ? qsTranslate("SourceBar", "Go to line") : qsTr("Next match")
                    onClicked: page.next(false)
                }
                FindTool {
                    visible: !page.diff && page.finding
                    glyph: "replace"
                    hint: qsTranslate("PathDialog", "Replace")
                    checked: page.mode === "replace"
                    onClicked: page.mode = checked ? "find" : "replace"
                }
                FindTool {
                    glyph: "close_small"
                    hint: qsTr("Close")
                    onClicked: page.closeSearch()
                }
            }
            Field {
                id: replaceWith
                objectName: "editorReplace"
                visible: page.mode === "replace"
                Layout.fillWidth: true
                Layout.minimumWidth: 60
                implicitHeight: Theme.navigationHeight
                placeholderText: qsTranslate("PathDialog", "Replace")
                Accessible.name: placeholderText
                onAccepted: page.replaceCurrent()
            }
            RowLayout {
                visible: page.mode === "replace"
                Layout.alignment: Qt.AlignRight
                spacing: Theme.spaceTiny
                ActionButton {
                    glyph: "replace"
                    hint: qsTranslate("PathDialog", "Replace")
                    text: parent.replacementsFit ? hint : ""
                    implicitHeight: Theme.navigationHeight
                    enabled: !!term.length
                    onClicked: page.replaceCurrent()
                }
                ActionButton {
                    glyph: "replace_all"
                    objectName: "replaceAll"
                    hint: qsTr("Replace all")
                    text: parent.replacementsFit ? hint : ""
                    implicitHeight: Theme.navigationHeight
                    enabled: !!term.length
                    onClicked: page.replaceAll()
                }
                readonly property bool replacementsFit: Theme.baseMetrics.advanceWidth(
                    qsTranslate("PathDialog", "Replace") + qsTr("Replace all")) + 100 <= options.implicitWidth
            }
        }
        Loader {
            id: split
            readonly property GitSplitView view: item as GitSplitView
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.topMargin: Theme.spaceSmall
            active: page.sideBySide && !!page.diffTitle
            visible: active
            sourceComponent: GitSplitView {
                textMenu: editMenu
                revision: page.revision
                patchRow: page.line
                language: tools.fileLanguage(page.title, "")
                codeFont: editor.font
                onRowActivated: row => {
                    const start = buffer.lineStart(row)
                    if (start >= 0) editor.cursorPosition = start
                }
            }
            // Wait for both read-only documents to attach before measuring.
            onLoaded: {
                view.alignRows()
                view.moveTo(page.line)
            }
        }
        RowLayout {
            id: frame
            visible: !page.sideBySide
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.topMargin: Theme.spaceSmall
            // The pinned gutter owns both the row numbers and the diff tint.
            // Clip to the entire editor, not just to the narrow number strip.
            clip: true
            LayoutMirroring.enabled: false
            LayoutMirroring.childrenInherit: true
            spacing: Theme.spaceMedium
            Item {
                id: gutter
                objectName: "editorGutter"
                Layout.fillHeight: true
                readonly property real digitsWidth: Math.ceil(metrics.advanceWidth(
                    String(Math.max(99, page.diff ? page.revision.lastLine : editor.lineCount))))
                Layout.preferredWidth: Theme.spaceMedium + digitsWidth + (page.diff ? digitsWidth + Theme.spaceSmall : 0)
                Rectangle {
                    objectName: "editorLinePreview"
                    visible: !!page.preview
                    y: (page.preview?.top ?? 0) - scroller.contentY
                    width: gutter.width + Theme.spaceMedium + pane.availableWidth
                    height: page.preview?.height ?? 0
                    color: Theme.highContrast ? "transparent" : Theme.tint(Theme.emphasis, Theme.light ? 0.06 : 0.075)
                    border.width: Theme.highContrast ? 1 : 0
                    border.color: Theme.focusBorder
                }
                Repeater {
                    model: page.rows.length
                    delegate: Text {
                        id: numberCell
                        required property int index
                        readonly property var entry: page.rows[index]
                        readonly property rect rect: editor.positionToRectangle(entry?.position ?? 0)
                        width: gutter.width
                        height: rect.height
                        y: rect.y - scroller.contentY
                        readonly property point pair: page.diff && entry ? page.revision.lineNumbers(entry.number) : Qt.point(0, 0)
                        readonly property bool changed: (pair.x === 0) !== (pair.y === 0)
                        readonly property bool picked: changed && page.selecting && !page.sideBySide
                            && (page.counts.x > 0 || page.counts.y > 0)
                            && page.revision.inSelection(entry.number, page.selectedLines.x, page.selectedLines.y, false)
                        readonly property color changeInk: pair.y ? Theme.replySyntax.added : Theme.replySyntax.removed
                        readonly property real bandHeight: !page.wrapped || !entry || (!changed && !page.reviewed) ? height
                            : Math.max(height, editor.positionToRectangle(entry.end).y - rect.y + height)
                        text: page.diff ? (pair.y || "") : entry?.number ?? ""
                        textFormat: Text.PlainText
                        font: editor.font
                        readonly property bool destination: page.preview
                            ? entry?.number >= page.preview.first && entry.number <= page.preview.last
                            : entry?.number === page.line
                        color: changed ? Theme.replySyntax.added : destination ? Theme.emphasis : Theme.lineNumber
                        Text {
                            visible: page.diff
                            width: gutter.digitsWidth
                            height: parent.height
                            x: Theme.spaceMedium
                            text: parent.pair.x || ""
                            textFormat: Text.PlainText
                            font: editor.font
                            color: parent.changed ? Theme.replySyntax.removed : parent.color
                            horizontalAlignment: Text.AlignRight
                            verticalAlignment: Text.AlignVCenter
                        }
                        Rectangle {
                            visible: parent.changed
                            width: parent.picked ? 4 : 2; height: parent.bandHeight
                            color: parent.changeInk
                        }
                        Rectangle {
                            visible: parent.changed && !Theme.highContrast
                            z: -1
                            width: gutter.width + Theme.spaceMedium + pane.availableWidth
                            height: parent.bandHeight
                            color: Theme.diffPaper(parent.changeInk, parent.picked)
                        }
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                page.focusEditor()
                                editor.select(parent.entry.position, parent.entry.end)
                            }
                        }
                        MouseArea {
                            id: changeMark
                            readonly property point mark: page.reviewed && numberCell.entry
                                ? page.reviewed.changeAt(numberCell.entry.number) : Qt.point(0, 0)
                            objectName: visible ? "editorChange:" + numberCell.entry.number : ""
                            visible: mark.x > 0
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            width: Theme.spaceMedium
                            height: numberCell.bandHeight
                            onClicked: mouse => {
                                if ((mouse.modifiers & Qt.ShiftModifier) || page.searching)
                                    page.revealChange(mark.x)
                                else page.previewChange(mark.x, numberCell.entry.number)
                            }
                            Rectangle {
                                x: Theme.spaceTiny
                                width: changeMark.mark.y < 0 ? 9 : changeMark.containsMouse ? 5 : 3
                                height: changeMark.mark.y < 0 ? 3 : parent.height
                                color: changeMark.mark.y < 0 ? Theme.replySyntax.removed
                                     : changeMark.mark.y > 0 ? Theme.replySyntax.added : Theme.activityInk
                            }
                            ThemedToolTip {
                                visible: changeMark.containsMouse && !page.peeking
                                text: qsTr("Preview change") + " · Alt+F5"
                            }
                        }
                    }
                }
            }
            ScrollPane {
                id: pane
                // The viewport is sized by the layout, never by the document.
                implicitHeight: 0
                implicitWidth: 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                bottomPadding: page.wrapped ? 0 : horizontal.implicitHeight
                ScrollBar.horizontal: ThemedScrollBar {
                    id: horizontal
                    parent: pane
                    y: pane.height - height
                    width: pane.availableWidth
                    active: pressed || hovered || scroller.moving || sideWheel.scrolling
                    onPressedChanged: if (pressed) sideWheel.stop()
                }
                contentItem: Flickable {
                    id: scroller
                    objectName: "editorViewport"
                    clip: true
                    contentHeight: Math.max(height, editor.contentHeight + metrics.height * 2)
                    contentWidth: page.wrapped ? width : Math.max(width, Math.ceil(editor.contentWidth) + Theme.spaceMedium)
                    onContentYChanged: Qt.callLater(page.updateRows)
                    onContentWidthChanged: sideWheel.stop()
                    onHeightChanged: Qt.callLater(page.updateRows)
                    onMovementStarted: sideWheel.stop()
                    WheelScroll {
                        id: sideWheel
                        viewport: scroller
                        orientation: Qt.Horizontal
                        step: Math.min(pane.wheelInput.step, scroller.width * 0.75)
                    }
                    VerticalWheel {
                        enabled: sideWheel.enabled
                        step: sideWheel.step
                        acceptedModifiers: Qt.ShiftModifier
                        onScroll: (distance, precise) => sideWheel.advance(distance, precise)
                    }
                    TextEdit {
                        id: editor
                        objectName: page.diff ? "gitDiffText" : "editorText"
                        width: scroller.contentWidth
                        height: scroller.contentHeight
                        textFormat: TextEdit.PlainText
                        font.family: "JetBrains Mono NL"
                        font.pointSize: Theme.codePointSize
                        font.hintingPreference: Theme.baseFont.hintingPreference
                        tabStopDistance: metrics.advanceWidth(buffer.indentation.length === 2 ? "  " : "    ")
                        color: Theme.prose
                        wrapMode: page.wrapped ? TextEdit.WrapAnywhere : TextEdit.NoWrap
                        horizontalAlignment: Text.AlignLeft
                        readOnly: page.diff
                        selectByMouse: true
                        persistentSelection: true
                        selectionColor: Theme.passageSelection
                        selectedTextColor: Theme.passageSelectionText
                        Accessible.name: page.title
                        // Qt reparents the menu to the invoking text item.
                        // Copy and Select all must target that column, not
                        // the unified document behind the split.
                        ContextMenu.menu: EditMenu {
                            id: editMenu
                            editor: (parent as TextEdit) ?? page.input
                            ThemedSeparator { visible: !page.diff || stageFromMenu.visible }
                            ThemedMenuItem {
                                id: stageFromMenu
                                objectName: "gitSelectedLinesMenu"
                                visible: page.selecting && stageBlock.visible && editMenu.selection
                                enabled: visible && stageBlock.enabled
                                text: stageBlock.label
                                keyHint: stageKey.nativeText
                                onTriggered: if (page.selecting) stageBlock.click()
                            }
                            ThemedMenuItem {
                                visible: !page.diff
                                text: qsTr("Insert line above")
                                keyHint: aboveKey.nativeText
                                onTriggered: page.insertLine(true)
                            }
                            ThemedMenuItem {
                                visible: !page.diff
                                text: qsTr("Insert line below")
                                keyHint: belowKey.nativeText
                                onTriggered: page.insertLine(false)
                            }
                            ThemedMenuItem {
                                visible: !page.diff
                                enabled: page.input.length > 0
                                text: qsTr("Delete line")
                                keyHint: deleteKey.nativeText
                                onTriggered: page.deleteLines()
                            }
                        }
                        // Clicking into the preview commits the click, not the typed
                        // address. Don't pull the viewport back out from under it.
                        onActiveFocusChanged: if (activeFocus && page.mode === "line") {
                            page.departure = null
                            page.closeSearch()
                        }
                        Keys.onPressed: event => page.editKey(event)
                        onSelectionStartChanged: if (page.finding) recount.restart()
                        onSelectionEndChanged: if (page.finding) recount.restart()
                        onTextChanged: if (page.ready) {
                            if (page.finding) recount.restart()
                            page.trackCursor()
                            Qt.callLater(page.updateRows)
                        }
                        onCursorPositionChanged: page.trackCursor()
                        onWidthChanged: Qt.callLater(page.textLayoutChanged)
                        onHeightChanged: Qt.callLater(page.textLayoutChanged)
                        Rectangle {
                            visible: !!page.preview?.column
                            x: page.preview?.column?.x ?? 0
                            y: page.preview?.column?.y ?? 0
                            width: 2
                            height: page.preview?.column?.height ?? 0
                            color: Theme.activityInk
                        }
                        Rectangle {
                            // The active line is quieter than a real selection.
                            visible: editor.activeFocus && !page.diff && editor.selectionStart === editor.selectionEnd
                            z: -1
                            x: scroller.contentX
                            y: editor.cursorRectangle.y
                            width: scroller.width
                            height: editor.cursorRectangle.height
                            color: Theme.highContrast ? "transparent" : Theme.ink(0.035)
                            border.width: Theme.highContrast ? 1 : 0
                            border.color: Theme.focusBorder
                        }
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceSmall
            spacing: Theme.spaceSmall
            Row {
                visible: page.showHunks
                spacing: Theme.spaceSmall
                LayoutMirroring.enabled: false
                Label {
                    objectName: "gitAdditions"
                    text: "+" + page.counts.x
                    textFormat: Text.PlainText
                    color: Theme.replySyntax.added
                    font.pointSize: Theme.smallPointSize
                }
                Label {
                    objectName: "gitDeletions"
                    text: "−" + page.counts.y
                    textFormat: Text.PlainText
                    color: Theme.replySyntax.removed
                    font.pointSize: Theme.smallPointSize
                }
            }
            ActionButton {
                visible: page.showHunks
                objectName: "gitPrevious"
                glyph: "parent_dir"; hint: qsTr("Previous change") + " · Shift+F7"
                onClicked: page.change(true)
            }
            ActionButton {
                visible: page.showHunks
                objectName: "gitNext"
                glyph: "latest"; hint: qsTr("Next change") + " · F7"
                onClicked: page.change(false)
            }
            ActionButton {
                id: changes
                objectName: "gitChangeList"
                visible: !!page.changeSet
                enabled: visible && !page.changeSet.busy && !page.peeking
                readonly property int total: page.changeSet?.hunkCount ?? 0
                readonly property string position: (page.markedBlock ? page.markedBlock + " / " : "") + total
                compactFace: true
                glyph: "outline"
                text: page.width > 440 && !page.selecting ? position : ""
                font.pointSize: Theme.smallPointSize
                hint: qsTr("Search changes in this file") + " · " + position + " · " + listChangesKey.nativeText
                onClicked: page.listChanges()
            }
            ActionButton {
                id: stageBlock
                readonly property bool staged: page.revision?.diffStaged ?? false
                readonly property string label: page.selecting
                    ? (staged ? qsTr("Unstage selected lines") : qsTr("Stage selected lines"))
                    : (staged ? qsTr("Unstage block") : qsTr("Stage block"))
                objectName: page.selecting ? (staged ? "gitUnstageLines" : "gitStageLines")
                          : staged ? "gitUnstageHunk" : "gitStageHunk"
                visible: page.showHunks && page.revision.canStageHunk
                enabled: page.mayStage && (page.selecting ? page.counts.x + page.counts.y > 0 : page.currentHunk > 0)
                quiet: true
                glyph: staged ? "remove" : "plus"
                glyphColor: Theme.activityInk
                text: page.selecting || page.width > 520 ? label : ""
                font.pointSize: Theme.smallPointSize
                Layout.maximumWidth: Math.max(Theme.rowHeight, page.width * (page.selecting ? 0.46 : 0.37))
                hint: label + " · " + stageKey.nativeText
                    + (page.selecting ? "\n" + qsTr("Both sides of a replacement are included.") : "")
                onClicked: page.applyChange(page.line)
            }
            Label {
                id: noteText
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: page.selecting && !page.counts.x && !page.counts.y ? qsTr("No changes selected")
                    : page.note || (page.revisionLabel ? page.revisionLabel + "  ·  " + page.title
                                    : page.diff ? page.title : buffer.encoding)
                textFormat: Text.PlainText
                color: page.note ? Theme.attention : Theme.secondary
                font.pointSize: Theme.smallPointSize
                elide: Text.ElideMiddle
                HoverHandler { id: noteHover }
                ThemedToolTip { visible: noteHover.hovered && noteText.truncated; text: noteText.text }
            }
            Label {
                visible: page.width > 470 && !page.diff
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
                text: page.languageTitle
                textFormat: Text.PlainText
            }
            ActionButton {
                quiet: true
                font.pointSize: Theme.smallPointSize
                visible: !page.diff
                text: qsTr("Ln %1, Col %2").arg(page.line).arg(page.column)
                hint: qsTranslate("SourceBar", "Go to line")
                onClicked: page.search("line")
            }
            ActionButton {
                objectName: "gitSplitButton"
                visible: page.splitAvailable
                glyph: page.sideBySide ? "diff_single" : "split_horizontal"
                text: page.width > 720 ? hint : ""
                font.pointSize: Theme.smallPointSize
                Layout.maximumWidth: Math.max(Theme.rowHeight, page.width * 0.23)
                hint: page.sideBySide ? qsTr("Unified diff") : qsTr("Compare side by side")
                onClicked: page.setSplit(!page.sideBySide)
            }
            ActionButton {
                objectName: "editorWrap"
                visible: !page.sideBySide
                checked: page.wrapped
                glyph: "wrap"
                hint: qsTranslate("SourceBar", "Word wrap")
                onClicked: page.toggleWrap()
            }
        }
    }
}
