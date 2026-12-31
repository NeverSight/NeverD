pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A single reusable sidebar tab. The CLI owns the version-specific history,
// draft and request; hiding the tab never stops a pending question.
ColumnLayout {
    id: pane
    required property var backend
    required property var transcript
    property Item origin
    signal dismissed()
    signal sourceLocated()
    readonly property bool composing: question.inputMethodComposing
    property var thread: null
    property var turns: []
    property var pendingQuote: null
    property string error: ""
    readonly property bool busy: !!thread?.busy
    readonly property var anchor: thread?.anchor
    readonly property bool dirty: !!thread?.id && !busy && question.text !== (thread.draft || "")
    spacing: Theme.spaceSmall

    function clear() {
        saveLater.stop()
        thread = null
        origin = null
        turns = []
        pendingQuote = null
        error = ""
        question.clear()
    }
    function openFor(passage, control) {
        if (!flush()) return false
        const result = backend.passageThread({action: "open", anchor: passage})
        if (!result.id) {
            error = result.error || qsTr("Could not save this draft.")
            return false
        }
        origin = control
        // A draft already belongs to its quote. Never silently retarget
        // the question; offer the new selection as an explicit replacement.
        pendingQuote = !result.busy && passage.text && (passage.text !== result.anchor.text
                       || passage.start !== result.anchor.start) ? passage : null
        apply(result, true)
        log.follow = true
        Qt.callLater(log.revealEnd)
        return true
    }
    function focusQuestion() { question.forceActiveFocus() }
    function apply(result, opening = false) {
        saveLater.stop()
        error = result.error || ""
        if (opening || (result.history?.length || 0) !== turns.length)
            turns = result.history || []
        thread = result
        if (question.text !== (result.draft || "")) {
            question.text = result.draft || ""
            question.cursorPosition = question.length
        }
    }
    function request(action, source = anchor) {
        saveLater.stop()
        const result = backend.passageThread({action, id: thread.id, anchor: source, draft: question.text})
        if (!result.id || result.id !== thread.id || (action === "save" && result.error)) {
            error = result.error || qsTr("Could not save this draft.")
            return false
        }
        apply(result)
        return true
    }
    function flush() { return !dirty || request("save") }
    function submit() {
        if (!send.enabled || busy || composing) return
        log.follow = true
        if (request("send")) pendingQuote = null
        focusQuestion()
    }
    function reference(source) {
        const passage = Object.assign({}, source)
        delete passage.text
        return {kind: "selection", title: qsTranslate("ChatTranscript", "Conversation selection"),
                text: source.text, passage}
    }
    function locate(source) {
        const ref = reference(source)
        if (transcript.goToPassage(ref)) sourceLocated()
        else transcript.archivedQuoteRequested(ref)
    }
    Timer { id: saveLater; interval: 300; onTriggered: pane.flush() }
    Connections {
        target: pane.thread ? pane.backend : null
        function onPassageUpdated(result) {
            if (pane.busy && result.id === pane.thread?.id) pane.apply(result)
        }
    }
    Keys.onEscapePressed: event => {
        event.accepted = !pane.composing
        if (event.accepted && !event.isAutoRepeat) pane.dismissed()
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spaceTiny
        Icon {
            name: "quote"
            color: Theme.highContrast ? Theme.text : Theme.chrome("RowIconLibrary")
            Layout.alignment: Qt.AlignTop
            Layout.topMargin: Theme.spaceSmall
        }
        ScrollPane {
            id: excerpt
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.preferredHeight: Math.min(quote.implicitHeight, 4 * Theme.navigationHeight)
            contentWidth: availableWidth
            TextArea {
                id: quote
                objectName: "passageQuote"
                Accessible.name: qsTranslate("ChatTranscript", "Conversation selection")
                textFormat: TextEdit.PlainText
                text: pane.anchor?.text || ""
                onTextChanged: excerpt.scrollToStart()
                readOnly: true
                selectByMouse: true
                wrapMode: TextEdit.Wrap
                color: Theme.prose
                selectionColor: Theme.passageSelection
                selectedTextColor: Theme.passageSelectionText
                padding: Theme.spaceTiny
                background: null
                ContextMenu.menu: EditMenu { editor: quote }
            }
        }
        ActionButton {
            objectName: "passageSource"
            glyph: "back"
            groupedTool: true
            Layout.alignment: Qt.AlignTop
            hint: qsTranslate("MemoryView", "Show source")
            onClicked: pane.locate(pane.anchor)
        }
    }
    ActionButton {
        objectName: "replacePassage"
        visible: !!pane.pendingQuote
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        glyph: "reuse"
        glyphColor: Theme.draftInk
        font.pointSize: Theme.smallPointSize
        text: qsTr("Use this selection") + " · " + (pane.pendingQuote?.text || "").trim().replace(/\s+/g, " ")
        onClicked: {
            if (pane.request("save", pane.pendingQuote)) pane.pendingQuote = null
            pane.focusQuestion()
        }
    }
    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
    ScrollPane {
        id: log
        objectName: "passageHistory"
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumHeight: 0
        contentWidth: availableWidth
        contentHeight: exchanges.implicitHeight
        property bool follow: true
        function revealEnd() {
            if (follow) contentItem.contentY = Math.max(0, contentHeight - availableHeight)
        }
        onContentHeightChanged: Qt.callLater(revealEnd)
        onAvailableHeightChanged: Qt.callLater(revealEnd)
        Connections {
            target: log.wheelInput
            function onStarting() { log.follow = false }
            function onSettled() { log.follow = log.contentItem.atYEnd }
        }
        Connections {
            target: log.bar
            function onPressedChanged() { log.follow = !log.bar.pressed && log.contentItem.atYEnd }
        }
        Connections {
            target: log.contentItem
            function onMovementStarted() { log.follow = false }
            function onMovementEnded() { log.follow = log.contentItem.atYEnd }
        }
        ColumnLayout {
            id: exchanges
            width: log.availableWidth
            spacing: Theme.spaceSmall
            Repeater {
                model: pane.turns
                delegate: ColumnLayout {
                    id: exchange
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: Theme.spaceTiny
                    ActionButton {
                        visible: !!exchange.modelData.anchor?.text && (exchange.modelData.anchor.text !== pane.anchor?.text
                                 || exchange.modelData.anchor.start !== pane.anchor?.start)
                        Layout.maximumWidth: log.availableWidth
                        glyph: "quote"
                        glyphColor: Theme.chrome("RowIconLibrary")
                        text: (exchange.modelData.anchor?.text || "").trim().replace(/\s+/g, " ")
                        hint: qsTranslate("MemoryView", "Show source") + " · " + text
                        font.pointSize: Theme.smallPointSize
                        onClicked: pane.locate(exchange.modelData.anchor)
                    }
                    QuestionText { text: exchange.modelData.question }
                    MarkdownView {
                        id: answer
                        viewport: log.contentItem
                        Layout.fillWidth: true
                        source: exchange.modelData.answer
                        onLinkRequested: link => pane.backend.openTextLink(link)
                    }
                    Row {
                        spacing: 0
                        ActionButton {
                            groupedTool: true
                            glyph: copied.running ? "check" : "copy"
                            glyphColor: copied.running ? Theme.resultInk : commandInk
                            hint: copied.running ? qsTranslate("ChatTranscript", "Copied") : qsTranslate("ChatTranscript", "Copy")
                            onClicked: { answer.copyMessage(); copied.restart() }
                            Timer { id: copied; interval: 1400 }
                        }
                        ActionButton {
                            objectName: "quoteFollowUp"
                            groupedTool: true
                            glyph: attached.running ? "check" : "quote"
                            glyphColor: attached.running ? Theme.resultInk : commandInk
                            hint: qsTranslate("ChatTranscript", "Quote in the main conversation draft")
                            onClicked: {
                                pane.backend.attachSelection(answer.source, qsTranslate("ChatTranscript", "Follow-ups"), false)
                                attached.restart()
                            }
                            Timer { id: attached; interval: 1400 }
                        }
                    }
                }
            }
            QuestionText { visible: pane.busy; text: pane.thread?.question || "" }
            MarkdownView {
                visible: pane.busy && !!source
                viewport: log.contentItem
                Layout.fillWidth: true
                source: pane.thread?.partial || ""
                streaming: pane.busy
            }
            Label {
                visible: pane.busy && !pane.thread?.partial
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTranslate("ChatTranscript", "Analyzing…")
                color: Theme.secondary
            }
        }
    }
    Label {
        visible: !!text
        Layout.fillWidth: true
        textFormat: Text.PlainText
        text: pane.error
        color: Theme.error
        font.pointSize: Theme.smallPointSize
        wrapMode: Text.Wrap
        maximumLineCount: 3
        elide: Text.ElideRight
        HoverHandler { id: errorHover }
        ThemedToolTip { visible: errorHover.hovered && parent.truncated; text: pane.error }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spaceSmall
        ScrollPane {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.preferredHeight: Math.max(Theme.controlHeight, Math.min(question.implicitHeight, 4 * Theme.navigationHeight))
            contentWidth: availableWidth
            NoteField {
                id: question
                objectName: "passageQuestion"
                readOnly: pane.busy
                placeholderText: qsTr("Ask about this passage")
                onTextChanged: if (pane.dirty) saveLater.restart()
                onActiveFocusChanged: if (!activeFocus) pane.flush()
                Keys.onPressed: event => {
                    if (inputMethodComposing || (event.modifiers & ~Qt.KeypadModifier)) return
                    if (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter) return
                    event.accepted = true
                    if (!event.isAutoRepeat) pane.submit()
                }
            }
        }
        ActionButton {
            id: send
            objectName: "passageSend"
            visible: !pane.busy
            enabled: !!pane.thread?.id && !!question.text.trim()
            glyph: "send"
            primary: true
            round: true
            hint: qsTranslate("Conversation", "Send · Enter")
            onClicked: pane.submit()
        }
        ActionButton {
            objectName: "passageStop"
            visible: pane.busy
            glyph: "stop"
            primary: true
            round: true
            hint: qsTr("Stop follow-up")
            onClicked: { pane.request("cancel"); pane.focusQuestion() }
        }
    }
    Label {
        Layout.fillWidth: true
        color: Theme.secondary
        textFormat: Text.PlainText
        text: qsTr("Only this quote and its follow-ups are sent. No tools.")
        font.pointSize: Theme.smallPointSize
        wrapMode: Text.Wrap
    }
    component QuestionText: Label {
        Layout.alignment: Qt.AlignRight
        Layout.maximumWidth: log.availableWidth * 0.9
        textFormat: Text.PlainText
        color: Theme.text
        wrapMode: Text.Wrap
        font.pointSize: Theme.bodyPointSize
        padding: Theme.spaceSmall
        background: Rectangle {
            color: Theme.userBubble
            radius: Theme.radius
            border.color: Theme.bubbleBorder
        }
    }
}
