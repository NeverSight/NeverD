import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Find reads the displayed chat or project file. It never inserts, queues or edits
// text, unlike prompt history. Keep one independent cursor per open pane.
FocusScope {
    id: bar
    objectName: "chatFindBar"
    required property ChatTranscript transcript
    required property Item editor
    required property string sessionKey
    property MarkdownView preview: null
    readonly property bool inFile: !!preview && preview.visible
    property real departure: 0
    signal seekingFile()
    readonly property bool available: inFile || (transcript.visible && transcript.count > 0 && !transcript.editingId)
    property bool opened: false
    property var pages: []
    property var matches: []
    readonly property int matchCount: matches.length
    property int current: -1
    property bool jumped: false
    property bool opening: false
    readonly property string role: inFile ? "" : questions.checked ? "user" : replies.checked ? "assistant" : ""
    readonly property bool filtered: !!role || matchCase.checked

    function resetOptions() {
        all.checked = true
        matchCase.checked = false
    }
    visible: opened
    implicitHeight: Theme.controlHeight
    Layout.maximumWidth: 440
    Layout.alignment: Qt.AlignRight

    function open() {
        if (!available) return
        if (inFile && !opened) departure = preview.viewport.contentY
        const selection = inFile ? preview.findSelection(0) : transcript.findSelection()
        opened = true
        query.forceActiveFocus()
        if (selection) {
            // A new selection takes precedence over a previous speaker filter.
            if (role && transcript.messages[selection.row].role !== role) {
                all.checked = true
                if (query.text === selection.text) search(false)
            }
            query.text = selection.text
            // Keep the occurrence the reader chose, even when the same
            // literal appears earlier in the same reply or its code.
            const index = matches.findIndex(hit => hit.row === selection.row && hit.start === selection.start)
            if (index >= 0) {
                clearHighlight()
                current = index
                Qt.callLater(reveal)
            }
        }
        query.selectAll()
    }
    function dismiss(cancel = false) {
        opened = false
        if (inFile && cancel) moveTo(departure)
        if (!inFile && transcript.atYEnd) transcript.followTail = true
        editor.forceActiveFocus()
    }
    onInFileChanged: opened = false
    onSessionKeyChanged: opened = false
    onAvailableChanged: if (!available) opened = false
    onOpenedChanged: {
        opening = opened
        if (opened) return
        refresh.stop()
        options.close()
        resetOptions()
        clearHighlight()
        jumped = false
        pages = []
        matches = []
        current = -1
        query.clear()
    }
    // A selection can start Find before the layout has made room for
    // the bar. Judge line visibility against the new viewport, otherwise
    // even a short reply can end up behind a spurious Jump to latest.
    Connections {
        target: bar.opening ? bar.Window.window : null
        function onFrameSwapped() {
            bar.opening = false
            if (bar.matchCount) bar.reveal()
        }
    }
    // Delegates outside the ListView cache may not exist. Only then use
    // a spare renderer; its document has the same Markdown/fence offsets.
    Component { id: spare; MarkdownView { visible: false } }
    function search(updating, keepOccurrence = false) {
        if (!opened) return
        if (!updating) clearHighlight()
        const hits = []
        const nextPages = []
        if (query.text) {
            const pattern = new RegExp(query.text.replace(/[.*+?^{}()|[\]\\$]/g, "\\$&"), matchCase.checked ? "g" : "gi")
            const entries = inFile ? [preview] : transcript.messages
            let reader = null
            for (let i = 0; i < entries.length; ++i) {
                if (role && entries[i].role !== role) continue
                const source = inFile ? preview.source : entries[i].text
                let page = pages[i]
                if (!page || page.source !== source) {
                    let body = inFile ? preview : transcript.itemAtIndex(i)?.messageBody
                    if (!body || body.source !== source) {
                        if (!reader) reader = spare.createObject(bar)
                        body = reader
                        body.source = source
                    }
                    page = {source: source, text: body.getText(0, body.length)}
                }
                nextPages[i] = page
                let match
                while ((match = pattern.exec(page.text)) !== null)
                    hits.push({row: i, start: match.index, end: pattern.lastIndex})
            }
            if (reader) reader.destroy()
        }
        pages = nextPages
        // A streaming delta may add hits. Don't yank the viewport back
        // while the reader is looking elsewhere.
        const old = matches[current]
        matches = hits
        const hit = matches[current]
        if (updating && hit && old && hit.row === old.row && hit.start === old.start) return
        if (updating) clearHighlight()
        // Filtering may renumber the same occurrence. Stay at that exact
        // location when possible, not at its old ordinal in the new list.
        const kept = keepOccurrence && old
                   ? hits.findIndex(h => h.row === old.row && h.start === old.start) : -1
        current = kept >= 0 ? kept : hits.length ? 0 : -1
        if (current >= 0) Qt.callLater(reveal)
    }
    Connections {
        target: bar.transcript
        enabled: bar.opened && !bar.inFile && !!query.text
        function onMessagesChanged() { if (!refresh.running) refresh.start() }
    }
    Timer { id: refresh; interval: 120; onTriggered: bar.search(true) }

    property var highlight: null
    readonly property bool marked: !!highlight?.body && highlight.body.selectionStart === highlight.start
                                   && highlight.body.selectionEnd === highlight.end
    // Restore the native colors as soon as the user changes the selection.
    Binding {
        when: bar.marked
        target: bar.highlight?.body ?? null
        property: "selectionColor"
        value: Theme.findMark
    }
    Binding {
        when: bar.marked
        target: bar.highlight?.body ?? null
        property: "selectedTextColor"
        value: Theme.findText
    }
    function clearHighlight() {
        if (marked) highlight.body.deselect()
        highlight = null
    }
    function moveBy(step) {
        if (!matchCount) return
        clearHighlight()
        current = (current + step + matchCount) % matchCount
        Qt.callLater(reveal)
    }
    function moveTo(y) {
        seekingFile()
        const pane = preview.viewport
        pane.cancelFlick()
        pane.contentY = Math.max(pane.originY, Math.min(pane.originY + pane.contentHeight - pane.height, y))
    }
    function mark(body, hit) {
        body.select(hit.start, hit.end)
        highlight = {body: body, start: hit.start, end: hit.end}
    }
    function reveal() {
        const hit = matches[current]
        if (!hit || opening) return
        if (inFile) {
            mark(preview, hit)
            const pane = preview.viewport
            const line = preview.positionToRectangle(hit.start)
            if (line.y < pane.contentY || line.y + line.height > pane.contentY + pane.height)
                moveTo(line.y - pane.height / 3)
            return
        }
        transcript.forceLayout()
        transcript.stopReadingMotion()
        if (transcript.followTail && !transcript.atYEnd) transcript.positionViewAtEnd()
        const body = transcript.itemAtIndex(hit.row)?.messageBody
        if (!body || !inView(body, hit.start)) {
            // A reader at the live end already has Jump to latest. Else keep
            // the first departure line, not a trail of intermediate matches.
            if (!jumped && !transcript.followTail && !transcript.atYEnd) transcript.rememberReading()
            jumped = true
        }
        transcript.followTail = false
        if (body) selectMatch()
        else {
            transcript.positionViewAtIndex(hit.row, ListView.Contain)
            Qt.callLater(selectMatch)
        }
    }
    function inView(body, start) {
        const y = transcript.lineY(body, start)
        return y >= 0 && y + body.positionToRectangle(start).height <= transcript.height
    }
    function selectMatch() {
        const hit = matches[current]
        if (!hit || inFile) return
        transcript.forceLayout()
        const row = transcript.itemAtIndex(hit.row)
        const body = row?.messageBody
        if (!body || hit.end > body.length) return
        mark(body, hit)
        if (inView(body, hit.start)) return
        // Keep the whole reply for context when it fits. Otherwise expose
        // the matching line, which may be pages below the start of the row.
        if (row.height <= transcript.height)
            transcript.positionViewAtIndex(hit.row, ListView.Contain)
        else transcript.alignLine(body, hit.start, transcript.height / 3)
    }

    // Shortcuts belong only to the open pane that has focus. In particular,
    // stepping from the draft must not take the caret away from it.
    readonly property bool canStep: opened && matchCount > 0
                                    && (activeFocus || transcript.activeFocus || editor.activeFocus)
                                    && !Window.activeFocusItem?.inputMethodComposing
    Shortcut {
        sequences: ["Ctrl+G", "F3"]
        enabled: bar.canStep
        onActivated: bar.moveBy(1)
    }
    Shortcut {
        sequences: ["Ctrl+Shift+G", "Shift+F3"]
        enabled: bar.canStep
        onActivated: bar.moveBy(-1)
    }
    Keys.onEscapePressed: event => {
        event.accepted = !query.inputMethodComposing
        if (event.accepted) dismiss(true)
    }
    ButtonGroup { id: speakers }
    ThemedMenu {
        id: options
        parent: filterButton
        y: filterButton.height + Theme.spaceTiny
        function apply() {
            bar.search(false, true)
            query.forceActiveFocus()
        }
        ThemedMenuItem {
            id: all
            visible: !bar.inFile
            objectName: "findEveryone"
            checkable: true
            checked: true
            ButtonGroup.group: speakers
            text: qsTr("All messages")
            onTriggered: options.apply()
        }
        ThemedMenuItem {
            id: questions
            visible: !bar.inFile
            objectName: "findQuestions"
            checkable: true
            ButtonGroup.group: speakers
            text: qsTr("Questions only")
            onTriggered: options.apply()
        }
        ThemedMenuItem {
            id: replies
            visible: !bar.inFile
            objectName: "findReplies"
            checkable: true
            ButtonGroup.group: speakers
            text: qsTr("Replies only")
            onTriggered: options.apply()
        }
        ThemedSeparator { visible: !bar.inFile }
        ThemedMenuItem {
            id: matchCase
            objectName: "findMatchCase"
            checkable: true
            text: qsTr("Match case")
            onTriggered: options.apply()
        }
    }
    Rectangle {
        anchors.fill: parent
        radius: Theme.controlRadius
        color: Theme.raised
        border.color: Theme.fieldEdge(bar.activeFocus || options.visible, query.hovered)
    }
    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.spaceTiny
        anchors.rightMargin: Theme.spaceTiny
        spacing: 0
        ActionButton {
            id: filterButton
            objectName: "findOptions"
            glyph: "filter"
            checked: bar.filtered || options.visible
            hint: qsTr("Search options") + (!bar.inFile && bar.filtered ? " · " + speakers.checkedButton.text : "")
                  + (matchCase.checked ? " · " + matchCase.text : "")
            onClicked: options.open()
        }
        QueryField {
            id: query
            objectName: bar.inFile ? "findInFile" : "findInChat"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.rightMargin: Theme.spaceTiny
            glyph: ""
            inset: 0
            background: null
            selectionColor: Theme.passageSelection
            selectedTextColor: Theme.passageSelectionText
            placeholderText: bar.inFile ? qsTr("Find in file") : qsTr("Find in chat")
            Accessible.description: !text ? "" : bar.matchCount ? counter.text : noResults.text
            Keys.onPressed: event => {
                if (inputMethodComposing) return
                const mods = event.modifiers & ~Qt.KeypadModifier
                if (mods === Qt.AltModifier && event.key === Qt.Key_Down)
                    options.open()
                else if (mods === Qt.NoModifier && (event.key === Qt.Key_Up || event.key === Qt.Key_Down))
                    bar.moveBy(event.key === Qt.Key_Up ? -1 : 1)
                else if ((mods === Qt.NoModifier || mods === Qt.ShiftModifier)
                         && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter))
                    bar.moveBy(mods === Qt.ShiftModifier ? -1 : 1)
                else return
                event.accepted = true
            }
            onTextChanged: bar.search(false)
        }
        TextMetrics {
            id: noResults
            font.family: Theme.baseFont.family
            font.pointSize: Theme.smallPointSize
            text: qsTranslate("WorkspaceSettings", "No matches")
        }
        Label {
            id: counter
            readonly property real limit: bar.width / 4
            textFormat: Text.PlainText
            visible: !!query.text
            Layout.maximumWidth: limit
            Layout.rightMargin: Theme.spaceSmall
            elide: Text.ElideMiddle
            // Use 0 / 0 rather than clipping a translation or the query.
            text: !query.text ? "" : !bar.matchCount && noResults.advanceWidth <= limit
                  ? noResults.text : (bar.current + 1) + " / " + bar.matchCount
            color: bar.matchCount ? Theme.activityInk : Theme.secondary
            font.pointSize: Theme.smallPointSize
        }
        Rectangle {
            implicitWidth: 1
            implicitHeight: Theme.iconSize
            color: Theme.highContrast ? Theme.borderStrong : Theme.inputLine
            Layout.rightMargin: Theme.spaceTiny
        }
        ActionButton {
            glyph: "chevron_down"
            rotation: 180
            hint: qsTr("Previous match")
            enabled: bar.matchCount > 0
            onClicked: { bar.moveBy(-1); query.forceActiveFocus() }
        }
        ActionButton {
            glyph: "chevron_down"
            hint: qsTr("Next match")
            enabled: bar.matchCount > 0
            onClicked: { bar.moveBy(1); query.forceActiveFocus() }
        }
        ActionButton {
            glyph: "close_small"
            hint: qsTr("Close search")
            onClicked: bar.dismiss()
        }
    }
}
