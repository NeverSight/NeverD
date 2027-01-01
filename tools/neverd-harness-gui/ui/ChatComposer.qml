import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

TextArea {
    id: composer
    // Size both viewports from the laid-out text. Fallback fonts in a
    // mixed-script draft need not have the metrics of the UI font.
    topPadding: 4
    bottomPadding: 4
    leftPadding: 6
    rightPadding: 6
    function heightForLines(lines: int): int {
        return Math.ceil(contentHeight * lines / Math.max(1, lineCount)) + topPadding + bottomPadding
    }
    ThemedToolTip { id: feedback; delay: 0 }
    selectionColor: Theme.passageSelection
    selectedTextColor: Theme.passageSelectionText
    property var commands: []
    property ShortcutGuide shortcutGuide
    readonly property var helpCommand: ({
        key: "help", aliases: ["shortcuts"], icon: "keyboard",
        label: qsTranslate("ShortcutGuide", "Keyboard shortcuts"), run: () => composer.shortcutGuide.open()
    })
    property Item commandAnchor: composer
    readonly property var exportCommand: ({
        key: "export", icon: "file_produce", acceptsText: true,
        label: qsTr("Export conversation · clipboard or [file]"),
        run: fileName => composer.exportRequested(fileName)
    })
    readonly property var copyCommand: ({
        key: "copy", icon: "copy", acceptsText: true,
        label: qsTr("Copy reply or block · [N]"),
        run: value => composer.copyReply(value)
    })
    readonly property var rewindCommand: ({
        key: "rewind", aliases: ["undo"], icon: "clock", acceptsText: true,
        label: qsTr("Rewind to a question"), run: query => composer.rewind(query)
    })
    readonly property var advisorCommand: ({
        key: "advisor", icon: "comment", acceptsText: true,
        label: qsTr("Ask for a second opinion"), run: question => advisor.openWith(question)
    })
    readonly property var renameCommand: ({
        key: "rename", icon: "edit", acceptsText: true,
        label: qsTranslate("Main", "Rename conversation"),
        run: name => composer.renameRequested(name)
    })
    // onTextChanged also handles pasted commands. Read the new text here:
    // the command menu's bindings may still describe the previous draft.
    function editingCommandArgument() {
        const match = /^\/([^\s]+)[ \t]+[^\n]*$/.exec(commandMenu.trigger(text))
        return match && commands.some(command => command.acceptsText && command.key === match[1].toLowerCase())
    }
    function copyReply(value, wholeOnly = false) {
        const index = value.trim() || "1"
        const parts = transcript && /^[1-9][0-9]*$/.test(index) ? transcript.replyForCopy(Number(index), wholeOnly) : []
        if (!parts.length) {
            feedback.show(qsTr("No matching completed reply in this chat."), 2400)
            return
        }
        if (wholeOnly) copyText(parts[0].text)
        else replyPicker.show(parts, index)
    }
    function copyText(value) {
        clipboard.copyText(value)
        feedback.show(qsTranslate("ChatTranscript", "Copied"), 1500)
    }
    MarkdownDocument { id: clipboard }
    readonly property var compactCommand: ({
        key: "compact", icon: "archive", label: qsTr("Compact conversation"),
        run: () => {
            if (chatRunning && !intent) composer.compactionAction(runId, "defer")
            else composer.showCompaction()
        }
    })
    property var contextUsage: ({})
    // Commands depend on this value, not on the backend's shared runChanged
    // notification, which also fires for progress and token usage.
    property bool chatRunning: false
    readonly property string intent: contextUsage.compactionIntent || ""
    readonly property string preview: contextUsage.backgroundSummary || ""
    readonly property string previewStatus: preview === "preparing" ? qsTr("Preparing a summary…")
        : preview === "ready" ? qsTr("Summary ready for this history.")
        : preview === "failed" ? qsTr("No summary prepared. The original history is unchanged.") : ""
    readonly property string runId: contextUsage.run?.id || ""
    readonly property string pendingHint: qsTr("We’ll ask after this reply. Use /compact again to cancel. Switching chats or closing the app clears the request.")
    function showCompaction() {
        compactDialog.run = runId
        compactDialog.stage = intent
        const backend = transcript?.backend
        compactSelection.reset(intent === "waiting" || typeof backend?.compactSelected !== "function"
                               ? null : backend.previewNextContext(transcript.sideContext))
        compactDialog.open()
    }
    onIntentChanged: {
        if (intent === "waiting" && visible) feedback.show(pendingHint, 6000)
        else feedback.hide()
        if (intent === "confirm") {
            Qt.callLater(() => {
                if (visible && intent === "confirm") showCompaction()
            })
        } else if (!intent && compactDialog.stage) compactDialog.close()
    }
    onPreviewStatusChanged: if (visible && previewStatus && !compactDialog.visible)
        feedback.show(previewStatus, 4000)
    onRunIdChanged: if (compactDialog.run !== runId) compactDialog.close()
    property ChatTranscript transcript: null
    property string conversationKey: ""
    readonly property bool stashed: transcript?.owner?.stashedCursor >= 0
    readonly property bool occupied: length > 0 || !!transcript?.owner?.draftContext?.length
    readonly property bool hasImages: !!transcript?.owner?.draftContext?.some(ref => ref.kind === "image")
    readonly property bool imageBlocked: hasImages && (transcript?.sideContext
        ? transcript.backend?.sideSessionModel : transcript?.backend?.sessionModel)?.supportsImages === false
    Component.onCompleted: {
        if (typeof imageInput !== "undefined" && transcript)
            imageInput.watch(commandAnchor, transcript.sideContext)
    }
    function pasteImage() {
        return !readOnly && !!transcript && typeof imageInput !== "undefined"
               && imageInput.paste(transcript.sideContext)
    }
    readonly property string draftAction: !stashed ? qsTr("Stash draft")
                                          : occupied ? qsTr("Swap drafts") : qsTr("Restore draft")
    readonly property string draftHint: draftAction + (Qt.platform.os === "osx" ? " · ⌘S" : " · Ctrl+S")
    function swapDraft() {
        if (sending || !transcript?.owner || inputMethodComposing || !(occupied || stashed)) return
        // The CLI commits both halves before publishing the new editor.
        // Apply its reply before the next keystroke, not on a later timer.
        const cursor = transcript.owner.stashedCursor
        if (!transcript.backend.swapDraft(transcript.sideContext, cursorPosition)) return
        restoreDraft(transcript.owner.draft)
        if (cursor >= 0) cursorPosition = cursor
        forceActiveFocus()
    }
    property bool insertingPrompt: false
    readonly property bool localCommand: commandMenu.local
    // Stage input only until the local CLI acknowledges its own ticket.
    // Never hold the editor open for the provider or send the visual clear
    // as a second draft edit.
    property var posting: null
    readonly property bool sending: posting !== null
    readOnly: sending
    function postInput(steer = steerOnEnter) {
        if (!canSubmit) return
        const run = steer && canSteer ? runId : ""
        // The CLI owns dispatch. A queued draft belongs in the queue,
        // never in the live transcript, even while waiting for its receipt.
        const queued = !run && (chatRunning || transcript.owner.pendingInputs.length)
        const ticket = transcript.backend.postInput(targetObjectId, run, transcript.sideContext)
        if (!ticket) return
        posting = {ticket, text, cursor: cursorPosition,
                   anchor: cursorPosition === selectionStart ? selectionEnd : selectionStart}
        if (!queued) transcript.stage(ticket, posting.text.trim(), run, transcript.owner?.draftContext || [])
        text = ""
    }
    function finishPosting(accepted = true) {
        if (!sending) return
        const attempt = posting
        transcript.outgoing = null
        posting = null
        // The CLI publishes the transcript and editor before the receipt.
        // On rejection the draft is intact; on a chat switch it belongs to
        // the new chat, never to the old request.
        restoreDraft(transcript.owner?.draft ?? "")
        if (!accepted && text === attempt.text) {
            cursorPosition = attempt.cursor
            if (attempt.anchor !== attempt.cursor) select(attempt.anchor, attempt.cursor)
        }
    }
    Connections {
        target: composer.sending ? composer.transcript.backend : null
        function onInputSettled(ticket, accepted) {
            if (ticket === composer.posting?.ticket) composer.finishPosting(accepted)
        }
    }
    readonly property bool hasPrompt: !localCommand && (text.trim().length > 0 || hasImages)
    readonly property bool canSubmit: enabled && !sending && !inputMethodComposing && !history.visible && !replyPicker.visible
                                      && hasPrompt && !imageBlocked
    property string targetObjectId: ""
    readonly property bool canSteer: !hasImages && chatRunning && !!contextUsage.run?.canSteer
                                     && contextUsage.run.objectId === targetObjectId
    readonly property bool steerOnEnter: canSteer && appearance.preferences.followUp === "steer"
    textFormat: TextEdit.PlainText
    CommandMenu { id: commandMenu; editor: composer }
    onTextEdited: commandMenu.edited()
    PromptHistory { id: history; editor: composer }
    Loader {
        id: advisor
        active: false
        function openWith(question) {
            active = true
            item.openWith(question)
        }
        function close() { if (item) item.close() }
        sourceComponent: AdvisorDialog {
            editor: composer
            onClosed: Qt.callLater(() => { if (!visible) advisor.active = false })
        }
    }
    Timer { id: escapePair; interval: 800 }
    onActiveFocusChanged: if (!activeFocus) escapePair.stop()
    onLengthChanged: escapePair.stop()
    ReplyPicker { id: replyPicker; editor: composer }
    ContextMenu.menu: EditMenu {
        editor: composer
        ThemedSeparator { visible: !!composer.transcript }
        ThemedMenuItem {
            objectName: "searchCommands"
            visible: composer.commands.length > 0
            text: qsTr("Search commands")
            keyHint: Qt.platform.os === "osx" ? "⇧⌘P" : "Ctrl+Shift+P"
            onTriggered: commandMenu.browse()
        }
        ThemedMenuItem {
            visible: !!composer.transcript
            enabled: composer.occupied || composer.stashed
            text: composer.draftAction
            keyHint: Qt.platform.os === "osx" ? "⌘S" : "Ctrl+S"
            onTriggered: composer.swapDraft()
        }
        ThemedMenuItem {
            visible: !!composer.transcript
            text: qsTr("Copy latest reply")
            keyHint: Qt.platform.os === "osx" ? "⇧⌘C" : "Ctrl+Shift+C"
            onTriggered: composer.copyReply("", true)
        }
        ThemedMenuItem {
            visible: !!composer.transcript && composer.transcript.count > 0 && !composer.length
            text: qsTr("Restore last prompt")
            keyHint: Qt.platform.os === "osx" ? "⌘↑" : "Ctrl+↑"
            onTriggered: composer.restoreLastPrompt()
        }
        ThemedMenuItem {
            visible: !!composer.transcript
            text: qsTranslate("PromptHistory", "Search prompts in this chat")
            keyHint: Qt.platform.os === "osx" ? "⌘R" : "Ctrl+R"
            onTriggered: composer.searchPrompts()
        }
    }
    signal submitRequested()
    signal exportRequested(string fileName)
    signal renameRequested(string suggestion)
    signal compactRequested()
    signal branchBeforeRequested()
    signal compactionAction(string run, string action)
    onConversationKeyChanged: { finishPosting(); compactSelection.reset(null); commandMenu.searching = false; history.close(); replyPicker.close(); compactDialog.close(); advisor.close(); escapePair.stop() }
    onVisibleChanged: {
        if (!visible) { history.close(); replyPicker.close(); compactDialog.close(); advisor.close(); escapePair.stop() }
        else if (intent === "confirm") showCompaction()
    }

    SheetDialog {
        id: compactDialog
        property string run: ""
        property string stage: ""
        objectName: "compactConversationDialog"
        parent: Overlay.overlay
        moveHandle: compactHeading
        implicitWidth: Math.max(550, Math.ceil(Theme.baseMetrics.height * 22))
        width: Math.min(implicitWidth, parent ? parent.width - 48 : implicitWidth)
        height: Math.min(implicitHeight, parent ? parent.height - 2 * Theme.spaceMedium : implicitHeight)
        modal: true
        focus: true
        horizontalPadding: 0
        topPadding: Theme.spaceSmall
        bottomPadding: Theme.spaceMedium
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        onAccepted: {
            if (compactSelection.customized) {
                const transcript = composer.transcript
                transcript.backend.compactSelected(transcript.sideContext, compactSelection.options(stage === "confirm" ? run : ""))
            } else if (stage === "confirm") composer.compactionAction(run, "confirm")
            else composer.compactRequested()
        }
        onRejected: if (stage === "confirm") composer.compactionAction(run, "cancel")
        onOpened: {
            compactBody.scrollToStart()
            if (compactSelection.visible) compactSelection.focusSummary()
        }
        header: RowLayout {
            spacing: 0
            SheetHeading {
                id: compactHeading
                glyph: composer.compactCommand.icon
                ink: Theme.workspaceInk(glyph)
                text: composer.compactCommand.label
                Layout.fillWidth: true
            }
            Label {
                textFormat: Text.PlainText
                visible: composer.contextUsage.tokens !== undefined
                text: qsTranslate("ContextMeter", "%1 / %2 tokens").arg(composer.contextUsage.tokens || 0).arg(composer.contextUsage.trigger || 0)
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
                Layout.maximumWidth: compactBody.availableWidth / 2
                Layout.rightMargin: Theme.dialogPadding
                Layout.topMargin: Theme.spaceMedium
                Layout.bottomMargin: Theme.spaceSmall
                wrapMode: Text.Wrap
            }
        }
        contentItem: FormScrollView {
            id: compactBody
            ColumnLayout {
                width: compactBody.availableWidth
                spacing: Theme.spaceMedium
                Label {
                    textFormat: Text.PlainText
                    text: compactDialog.stage === "waiting" ? composer.pendingHint
                        : qsTr("Summarize earlier messages with the model? This uses tokens. The original conversation stays intact.")
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                    color: Theme.text
                }
                Label {
                    textFormat: Text.PlainText
                    visible: !!composer.preview
                    text: composer.previewStatus
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                    color: Theme.secondary
                }
                CompactSelection {
                    id: compactSelection
                    Layout.fillWidth: true
                    transcript: composer.transcript
                    outerWheel: compactBody.wheelInput
                }
                ActionButton {
                    Layout.maximumWidth: compactBody.availableWidth
                    wrapLabel: true
                    objectName: "branchBeforeCompaction"
                    visible: !!composer.contextUsage.beforeTurnId && !composer.intent
                    text: qsTranslate("ChatTranscript", "Branch before last compaction")
                    glyph: "graph"
                    onClicked: {
                        compactDialog.close()
                        composer.branchBeforeRequested()
                    }
                }
                ActionButton {
                    Layout.maximumWidth: compactBody.availableWidth
                    wrapLabel: true
                    visible: !compactSelection.customized && !!composer.contextUsage.canPrepare && !composer.intent
                        && (!composer.preview || composer.preview === "failed")
                    text: qsTr("Prepare in background (experimental)")
                    onClicked: {
                        compactDialog.close()
                        composer.compactionAction(compactDialog.run, "prepare")
                    }
                }
            }
        }
        footer: ColumnLayout {
            GridLayout {
                Layout.fillWidth: false
                Layout.alignment: Qt.AlignRight
                Layout.rightMargin: Theme.dialogPadding
                Layout.bottomMargin: Theme.dialogPadding - Theme.spaceTiny
                columnSpacing: Theme.spaceSmall
                rowSpacing: Theme.spaceTiny
                columns: (dismiss.visible ? dismiss.implicitWidth : 0)
                         + (cancelRequest.visible ? cancelRequest.implicitWidth : 0)
                         + (confirm.visible ? confirm.implicitWidth : 0)
                         + columnSpacing <= compactBody.availableWidth ? 2 : 1
                ActionButton {
                    id: dismiss
                    Layout.alignment: Qt.AlignRight
                    compactFace: true
                    visible: compactSelection.customized || composer.preview !== "ready"
                    text: compactDialog.stage === "waiting" || composer.preview === "preparing"
                        ? qsTranslate("WindowControl", "Close") : qsTranslate("Main", "Cancel")
                    onClicked: compactDialog.reject()
                }
                ActionButton {
                    id: cancelRequest
                    Layout.alignment: Qt.AlignRight
                    compactFace: true
                    visible: compactDialog.stage === "waiting" || composer.preview === "preparing" || (!compactSelection.customized && composer.preview === "ready")
                    text: qsTr("Cancel request")
                    onClicked: {
                        compactDialog.close()
                        composer.compactionAction(compactDialog.run, "cancel")
                    }
                }
                ActionButton {
                    id: confirm
                    Layout.alignment: Qt.AlignRight
                    compactFace: true
                    visible: compactDialog.stage !== "waiting" && composer.preview !== "preparing"
                    text: composer.compactCommand.label; primary: true; onClicked: compactDialog.accept()
                }
            }
        }
    }

    function rewind(query = "") {
        if (!transcript || inputMethodComposing) return
        if (!transcript.canEdit || transcript.editingId) {
            feedback.show(qsTranslate("neverd::harness::HarnessController", "Rewind requires an idle, standalone conversation."), 2800)
            return
        }
        history.showPrompts(transcript.promptHistory(true, true), query, true, true)
    }
    function browseQuestions() {
        if (!transcript || !enabled || inputMethodComposing || transcript.editingId) return
        history.showPrompts(transcript.promptHistory(true), "", true)
    }
    function searchPrompts(query = "") {
        if (!transcript || !enabled || inputMethodComposing) return
        history.showPrompts(transcript.promptHistory(), query)
    }
    function restoreLastPrompt() {
        if (!transcript || !enabled || inputMethodComposing || length) return
        const prompt = transcript.latestPrompt()
        if (prompt) insertPrompt(prompt)
        else feedback.show(qsTranslate("PromptHistory", "No previous prompts"), 2400)
    }
    function restoreDraft(value) {
        // Progress can repeat the current draft. Keep its selection intact.
        if (sending || value === text) return
        // Like a recalled prompt, a saved draft may end with a literal @.
        insertingPrompt = true
        text = value
        cursorPosition = length
        insertingPrompt = false
        // Reopening a saved chat is not another slash keystroke. Leave
        // the lone trigger ready for an explicit retry, not a second "/".
        if (commandMenu.trigger(value) === "/") commandMenu.dismiss()
    }
    function insertPrompt(prompt) {
        // Insert once for Undo. Never replace a draft or replay a previous
        // turn's context, even when the old question ends with an @.
        forceActiveFocus()
        insertingPrompt = true
        insert(length, (length && !text.endsWith("\n") ? "\n" : "") + prompt)
        cursorPosition = length
        insertingPrompt = false
        if (commandMenu.local) commandMenu.dismiss()
    }

    // Only the position changes for an empty draft. Keep the same desktop
    // blink cadence beside the placeholder and in typed text.
    cursorDelegate: Rectangle {
        id: caret
        objectName: "composerCaret"
        width: 2
        color: composer.color
        readonly property bool empty: !composer.length && !composer.inputMethodComposing
        visible: composer.activeFocus && composer.cursorVisible && !composer.readOnly
                 && composer.selectionStart === composer.selectionEnd
        transform: Translate {
            x: !caret.empty ? 0 : composer.effectiveHorizontalAlignment === TextEdit.AlignRight ? 4 : -4
        }
        Timer {
            id: flash
            interval: Math.max(0, Qt.styleHints.cursorFlashTime / 2)
            running: caret.visible && interval > 0
            repeat: true
            onTriggered: caret.opacity = 1 - caret.opacity
            onRunningChanged: caret.opacity = 1
        }
        Connections {
            target: composer
            function onCursorPositionChanged() {
                if (flash.running) flash.restart()
            }
        }
    }

    Keys.onPressed: event => {
        if (event.matches(StandardKey.Paste) && pasteImage()) {
            event.accepted = true
            return
        }
        if (event.key !== Qt.Key_Escape || inputMethodComposing) escapePair.stop()
        if (inputMethodComposing) return
        if (chatRunning && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
            const modifiers = event.modifiers & ~Qt.KeypadModifier
            const steer = modifiers === Qt.AltModifier
            if (steer || modifiers === (Qt.ControlModifier | Qt.ShiftModifier)) {
                event.accepted = true
                if (!event.isAutoRepeat && (!steer || canSteer)) postInput(steer)
                return
            }
        }
        if (commands.length && event.key === Qt.Key_P && event.modifiers === (Qt.ControlModifier | Qt.ShiftModifier)) {
            event.accepted = true
            if (!event.isAutoRepeat) commandMenu.browse()
            return
        }
        if (transcript && event.matches(StandardKey.Save)) {
            event.accepted = true
            if (!event.isAutoRepeat) swapDraft()
            return
        }
        if (transcript && event.key === Qt.Key_C && event.modifiers === (Qt.ControlModifier | Qt.ShiftModifier)) {
            event.accepted = true
            if (!event.isAutoRepeat) copyReply("", true)
            return
        }
        if (transcript?.canOpenMap && event.key === Qt.Key_L && event.modifiers === (Qt.ControlModifier | Qt.ShiftModifier)) {
            event.accepted = true
            if (!event.isAutoRepeat) transcript.openMap()
            return
        }
        if (transcript?.longReply && event.key === Qt.Key_J && event.modifiers === (Qt.ControlModifier | Qt.ShiftModifier)) {
            event.accepted = true
            if (!event.isAutoRepeat) transcript.openOutline()
            return
        }
        if (transcript && event.key === Qt.Key_O && event.modifiers === (Qt.ControlModifier | Qt.ShiftModifier)) {
            event.accepted = true
            if (!event.isAutoRepeat) browseQuestions()
            return
        }
        if (transcript && event.key === Qt.Key_R && event.modifiers === (Qt.ControlModifier | Qt.AltModifier)) {
            if (!event.isAutoRepeat) renameRequested("")
            event.accepted = true
            return
        }
        if (transcript && event.key === Qt.Key_R && event.modifiers === Qt.ControlModifier) {
            searchPrompts()
            event.accepted = true
            return
        }
        if (transcript && !length && event.key === Qt.Key_Up
                && (event.modifiers & ~Qt.KeypadModifier) === Qt.ControlModifier) {
            event.accepted = true
            if (!event.isAutoRepeat) restoreLastPrompt()
            return
        }
        // Some keyboard layouts type "/" with Shift and a number key.
        if ((event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier &&
            !(event.modifiers === Qt.ShiftModifier && event.text === "/")) return
        if (event.key === Qt.Key_Escape && !length && transcript && transcript.count && !chatRunning) {
            event.accepted = true
            if (!event.isAutoRepeat) {
                if (escapePair.running) {
                    escapePair.stop()
                    rewind()
                } else escapePair.start()
            }
            return
        }
        if (event.key === Qt.Key_Up && length === 0 && transcript && transcript.count) {
            searchPrompts()
            event.accepted = true
            return
        }
        if (commandMenu.handleKey(event)) {
            event.accepted = true
            return
        }
        // Preserve selection, IME and cursor navigation in a non-empty draft.
        if (!length && transcript?.count && transcript.readPage(event.key)) {
            event.accepted = true
            return
        }
        if (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter)
            return
        event.accepted = true
        if (!event.isAutoRepeat && canSubmit)
            submitRequested()
    }
}
