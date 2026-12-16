import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Find reads the displayed conversation. It never inserts, queues or edits
// text, unlike prompt history. Keep one independent cursor per open pane.
RowLayout {
    id: bar
    required property ChatTranscript transcript
    required property Item editor
    required property string sessionKey
    readonly property bool available: transcript.visible && transcript.count > 0 && !transcript.editingId
    property bool opened: false
    property var pages: []
    property var matches: []
    readonly property int matchCount: matches.length
    property int current: -1
    visible: opened
    spacing: Theme.spaceTiny
    Layout.maximumWidth: 440
    Layout.alignment: Qt.AlignRight

    function open() {
        if (!available) return
        opened = true
        query.forceActiveFocus()
        query.selectAll()
    }
    function dismiss() {
        opened = false
        if (transcript.atYEnd) transcript.followTail = true
        editor.forceActiveFocus()
    }
    onSessionKeyChanged: opened = false
    onAvailableChanged: if (!available) opened = false
    onOpenedChanged: {
        if (opened) return
        refresh.stop()
        clearHighlight()
        pages = []
        matches = []
        current = -1
        query.clear()
    }
    // Delegates outside the ListView cache may not exist. Only then use
    // a spare renderer; its document has the same Markdown/fence offsets.
    Component { id: spare; MarkdownView { visible: false } }
    function search(updating) {
        if (!opened) return
        if (!updating) clearHighlight()
        const hits = []
        const nextPages = []
        if (query.text) {
            const pattern = new RegExp(query.text.replace(/[.*+?^{}()|[\]\\$]/g, "\\$&"), "gi")
            const entries = transcript.messages
            let reader = null
            for (let i = 0; i < entries.length; ++i) {
                const source = entries[i].text
                let page = pages[i]
                if (!page || page.source !== source) {
                    let body = transcript.itemAtIndex(i)?.messageBody
                    if (!body || body.source !== source) {
                        if (!reader) reader = spare.createObject(bar)
                        body = reader
                        body.source = source
                    }
                    page = {source: source, text: body.getText(0, body.length)}
                }
                nextPages.push(page)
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
        current = hits.length ? 0 : -1
        if (current >= 0) reveal()
    }
    Connections {
        target: bar.transcript
        enabled: bar.opened && !!query.text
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
        reveal()
    }
    function reveal() {
        transcript.cancelFlick()
        transcript.followTail = false
        transcript.positionViewAtIndex(matches[current].row, ListView.Contain)
        Qt.callLater(selectMatch)
    }
    function selectMatch() {
        const hit = matches[current]
        if (!hit) return
        transcript.forceLayout()
        const body = transcript.itemAtIndex(hit.row)?.messageBody
        if (!body || hit.end > body.length) return
        body.select(hit.start, hit.end)
        highlight = {body: body, start: hit.start, end: hit.end}
        // A single reply can be taller than the viewport. Reveal the
        // matching line, not just the start of the message.
        const rect = body.positionToRectangle(hit.start)
        const y = body.mapToItem(transcript, rect.x, rect.y).y
        if (y < 0 || y + rect.height > transcript.height) {
            const top = transcript.originY
            const end = top + Math.max(0, transcript.contentHeight - transcript.height)
            transcript.contentY = Math.max(top, Math.min(end, transcript.contentY + y - transcript.height / 3))
        }
    }

    Keys.onEscapePressed: dismiss()
    Field {
        id: query
        objectName: "findInChat"
        Layout.fillWidth: true
        Layout.minimumWidth: 60
        placeholderText: qsTr("Find in chat")
        Accessible.name: placeholderText
        onTextChanged: bar.search(false)
        Keys.onPressed: event => {
            if (inputMethodComposing) return
            if (event.key === Qt.Key_Escape) bar.dismiss()
            else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_F3
                     || (event.key === Qt.Key_G && (event.modifiers & Qt.ControlModifier)))
                bar.moveBy(event.modifiers & Qt.ShiftModifier ? -1 : 1)
            else return
            event.accepted = true
        }
    }
    Label {
        textFormat: Text.PlainText
        visible: !!query.text
        Layout.maximumWidth: bar.width / 3
        elide: Text.ElideRight
        text: bar.matchCount ? (bar.current + 1) + " / " + bar.matchCount
                             : qsTranslate("WorkspaceSettings", "No matches")
        color: Theme.secondary
        font.pointSize: Theme.smallPointSize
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
