import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ListView {
    id: messageList
    // Storage keeps each original question/reply pair together for editing
    // and replay. In the view, the live reply belongs below its corrections.
    property var sourceMessages: []
    property var outgoing: null
    function stage(ticket, text, run, context = []) {
        outgoing = {id: "sending:" + ticket, role: "user", text: text, status: "sending",
                    context, inputKind: run ? "steer" : "", target: run, base: sourceMessages.length}
    }
    property var messages: {
        const entries = sourceMessages
        const first = entries.findIndex(entry => entry.inputKind === "steer")
        // State can arrive before the receipt. Once storage advances it
        // owns the tail; never display the same user message twice.
        const staged = outgoing?.base === entries.length ? outgoing : null
        if (first < 0 && !staged) return entries
        const start = first < 0 ? entries.length : first
        const ordered = entries.slice(0, start)
        for (let i = start; i < entries.length; ++i) {
            const entry = entries[i]
            if (entry.inputKind === "steer" && ordered[ordered.length - 1]?.role === "assistant") {
                const reply = ordered.pop()
                ordered.push(entry, reply)
            } else ordered.push(entry)
        }
        if (staged) {
            const last = ordered[ordered.length - 1]
            if (!staged.target) ordered.push(staged)
            else if (last?.status === "running" && last.runId === staged.target) {
                ordered.pop()
                ordered.push(staged, Object.assign({}, last, {text: ""}))
            }
        }
        return ordered
    }
    // Keep the reading measure while accepting wheel input in both
    // gutters. This also moves the desktop scrollbar off the last column.
    property real readingInset: 0
    property bool compact: false
    property bool allowQuote: false
    property var backend: null
    property bool sideContext: false
    // Use the space next to inherited context (side) or keyboard hints
    // (main). Floating over the last table row can hide a value, or even
    // intercept clicks on Copy. Neither dock affects the viewport height.
    property Item navigationDock: null
    readonly property real navigationWidth: visible ? jumpStrip.implicitWidth : 0
    // Keep unsaved text outside virtualized rows and separate from the composer.
    property string editingId: ""
    onEditingIdChanged: readingWheel.stop()
    property string editBuffer: ""
    readonly property var owner: sideContext ? backend?.sideChat : backend
    // One clock per visible pane. The reply, not the delegate lifetime,
    // dates the run even after navigating away and back.
    readonly property var liveRun: {
        const last = messages[messages.length - 1]
        if (last?.role !== "assistant" || last.status !== "running" || !last.runId) return null
        const run = owner?.contextUsage?.run
        return run?.id === last.runId ? run : null
    }
    readonly property double started: liveRun ? Date.parse(messages[messages.length - 1].createdAt) : NaN
    readonly property string elapsed: Number.isFinite(started) && clock.now >= started
                                      ? Theme.duration(clock.now - started) : ""
    readonly property double quietCutoff: liveRun?.quietAfterMs ? Math.max(0, clock.now - liveRun.quietAfterMs) : 0
    readonly property string quiet: liveRun?.lastActivityAtMs && liveRun.lastActivityAtMs <= quietCutoff
                                    ? qsTr("No update for %1").arg(Theme.duration(clock.now - liveRun.lastActivityAtMs)) : ""
    // A receipt isn't model output. Tell the reader which one we have,
    // without masking a tool, context preparation or a stalled request.
    readonly property string steerPhase: {
        if (!liveRun || liveRun.activeTools || quiet || messages[messages.length - 1].text) return ""
        const input = messages[messages.length - 2]
        if (input?.inputKind !== "steer") return ""
        if (input.status === "sending") return qsTr("Sending…")
        const usage = owner.contextUsage
        if (usage.preflighting || usage.compacting || usage.judgingEffort) return ""
        if (input.status !== "pending" && input.status !== "saved") return ""
        // Keep the same line across the local receipt and the applied
        // event. While pending, progress can still be from the old stream.
        return input.status === "saved" && liveRun.receiving
            ? qsTr("Model responding to update…") : qsTr("Update received")
    }
    Timer {
        id: clock
        property double now: 0
        running: messageList.visible && Number.isFinite(messageList.started)
        interval: 1000
        repeat: true
        triggeredOnStart: true
        onTriggered: now = Date.now()
    }
    readonly property bool canEdit: !!owner && !owner.running && !backend.reviewBusy
    readonly property bool canChangeAnswer: canEdit && !outgoing && !backend.running
                                            && !backend.sideChats?.some(chat => chat.running)
                                            && !backend.pendingInputs?.length && !owner.pendingInputs?.length
                                            && typeof backend?.regenerateAnswer === "function"
    function resendable(entry) {
        return !!entry?.canResend && !entry.inherited && typeof backend?.editAndResend === "function"
    }
    function beginEdit(entry) {
        followTail = false
        editBuffer = entry.text
        editingId = entry.id
    }
    function editQuestion(entry) {
        if (!entry || !canChangeAnswer || editingId) return
        if (!entry.replyQuestionId) {
            if (resendable(entry)) beginEdit(entry)
            return
        }
        // The reply points to the first question. Editing from the answer
        // should keep any later updates that shaped that answer.
        let row = messages.findIndex(item => item.id === entry.replyQuestionId)
        if (row < 0) return
        for (let i = row + 1; messages[i]?.inputKind === "steer"; ++i)
            if (resendable(messages[i])) row = i
        if (!resendable(messages[row])) return
        moveToRow(row)
        beginEdit(messages[row])
    }
    // The CLI updates its state before the view receives the notification.
    // Resolve the new row during refresh, never against the outgoing model.
    property var versionJump: null
    function anchorQuestion(id) {
        if (versionJump) return false
        let row = messages.findIndex(item => item.id === id)
        // Even when resending an update, the whole turn gets new IDs.
        while (messages[row]?.inputKind === "steer") --row
        if (messages[row]?.role !== "user") return false
        versionJump = {row, id: messages[row].id}
        return true
    }
    function changeVersion(entry, step) {
        if (!canChangeAnswer || editingId || !entry.replyQuestionId || !anchorQuestion(entry.replyQuestionId)) return
        if (!backend.selectReplyVersion(entry.id, entry.replyVersion - 1 + step, sideContext))
            versionJump = null
    }
    function closeEditor() {
        editingId = ""
        editBuffer = ""
        followTail = !versionJump && atYEnd
    }
    signal linkRequested(string link)
    signal focusComposerRequested()
    signal quoteRequested(string messageId)
    signal passageRequested(var anchor, Item origin)
    signal archivedQuoteRequested(var reference)
    signal researchRequested()
    readonly property bool canOpenMap: !sideContext && count > 0 && !editingId
                                       && typeof backend?.passageThread === "function"
    function openMap() { if (canOpenMap) conversationMap.browse() }
    signal reuseRequested(string prompt)
    function previewBranch(id, rewind = false, thread = false) {
        const preview = thread ? backend.previewThread(id, sideContext) : backend.previewBranch(id, sideContext)
        if (!preview?.revision || (rewind && !preview.canRewind)) return
        branch.rewinding = rewind
        branch.thread = thread
        branch.selector = id
        branch.preview = preview
        branch.open()
    }
    SheetDialog {
        id: branch
        objectName: "branchPreview"
        property string selector: ""
        property bool rewinding: false
        property bool thread: false
        property var preview: ({})
        parent: Overlay.overlay
        implicitWidth: Math.max(460, Math.ceil(Theme.baseMetrics.height * 20))
        width: Math.min(implicitWidth, parent ? parent.width - 48 : implicitWidth)
        height: Math.min(implicitHeight, parent ? parent.height - 48 : implicitHeight)
        modal: true
        focus: true
        horizontalPadding: 0
        topPadding: Theme.spaceSmall
        bottomPadding: Theme.spaceMedium
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        onAccepted: {
            if (rewinding) messageList.backend.rewindSession(selector, messageList.sideContext, preview.revision)
            else if (thread) messageList.backend.forkThread(selector, messageList.sideContext, preview.revision)
            else messageList.backend.branchFromMessage(selector, messageList.sideContext, preview.revision)
        }
        onOpened: branchBody.scrollToStart()
        header: SheetHeading {
            readonly property MessageCommand sourceCommand: branch.rewinding ? rewindCommand
                                                           : branch.thread ? threadCommand : branchCommand
            glyph: sourceCommand.glyph
            ink: branch.rewinding ? Theme.draftInk : branch.thread ? Theme.activityInk : Theme.resultInk
            text: branch.rewinding ? qsTranslate("ChatComposer", "Rewind to a question")
                 : branch.thread ? qsTr("Fork into a new chat")
                 : branch.selector ? qsTr("Branch from this message")
                                  : qsTr("Branch before last compaction")
        }
        contentItem: FormScrollView {
            id: branchBody
            ColumnLayout {
                width: branchBody.availableWidth
                spacing: Theme.spaceMedium
                Label {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    visible: !!text
                    color: Theme.text; wrapMode: Text.Wrap
                    maximumLineCount: 3; elide: Text.ElideRight
                    text: branch.preview.excerpt || ""
                    padding: Theme.spaceSmall + Theme.spaceTiny
                    background: Rectangle {
                        radius: Theme.controlRadius
                        color: Theme.toolPaper
                        border.width: Theme.highContrast ? 1 : 0
                        border.color: Theme.borderStrong
                    }
                }
                Label {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    color: Theme.text; wrapMode: Text.Wrap
                    text: branch.rewinding ? qsTr("Earlier messages: %1 · Later messages: %2")
                        .arg((branch.preview.kept || 1) - 1).arg(branch.preview.later || 0)
                        : branch.thread ? qsTr("Completed turns: %1 · Messages not copied: %2")
                        .arg(branch.preview.turns || 0).arg(branch.preview.omitted || 0)
                        : qsTr("Original messages: %1 · Summarized: %2 · Omitted: %3 (%4 later)")
                        .arg(branch.preview.kept || 0).arg(branch.preview.summarized || 0).arg(branch.preview.omitted || 0)
                        .arg(branch.preview.later || 0)
                }
                Label {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    color: Theme.secondary; wrapMode: Text.Wrap
                    text: branch.rewinding
                          ? qsTr("Only earlier public text is copied. This question becomes an unsent draft in a new chat. The original chat and project files stay unchanged.")
                          : branch.thread ? qsTr("Copy completed exchanges into an independent chat. No jobs or approvals are copied. Nothing is sent.")
                          : qsTr("Only public text through this message is copied. No model request is sent and no actions are undone.")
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
                columns: rejectButton.implicitWidth + acceptButton.implicitWidth + columnSpacing <= branchBody.availableWidth ? 2 : 1
                ActionButton {
                    id: rejectButton
                    compactFace: true
                    Layout.alignment: Qt.AlignRight
                    text: qsTranslate("Main", "Cancel")
                    onClicked: branch.reject()
                }
                ActionButton {
                    id: acceptButton
                    compactFace: true
                    objectName: "confirmBranch"
                    text: branch.rewinding ? qsTr("Rewind") : branch.thread ? qsTr("Fork chat") : qsTr("Create branch")
                    primary: true
                    onClicked: branch.accept()
                }
            }
        }
    }
    // One menu for the transcript. Keep an ID, not a delegate or index
    // that may be recycled while the user is reading the commands.
    component MessageTool: ActionButton {
        groupedTool: true
        implicitHeight: implicitWidth
    }

    component MessageCommand: ThemedMenuItem {
        font.pointSize: Theme.smallPointSize
        enabled: visible
    }
    ThemedMenu {
        id: messageMenu
        parent: Overlay.overlay
        property string messageId: ""
        property string questionId: ""
        readonly property var entry: messageId ? messageList.messages.find(item => item.id === messageId) : null
        readonly property bool assistant: entry?.role === "assistant"
        function showFor(button, row) {
            messageId = row.entry.id
            questionId = ""
            if (assistant) {
                for (let i = row.index - 1; i >= 0; --i) {
                    const prompt = messageList.messages[i]
                    if (prompt.role !== "user" || prompt.inputKind === "steer") continue
                    if (messageList.isPrompt(prompt)) questionId = prompt.id
                    break
                }
            }
            const point = button.mapToItem(parent, 0, button.height)
            fit()
            width = Math.min(width, parent.width - 2 * margins)
            x = point.x
            y = point.y
            open()
        }
        function reset() {
            if (visible) close()
            messageId = ""
            questionId = ""
        }
        // MenuItem can close its popup before delivering triggered.
        onClosed: Qt.callLater(() => { if (!visible) reset() })
        MessageCommand {
            objectName: "reuseReply"
            visible: messageMenu.assistant
            text: qsTr("Add to draft")
            glyph: "reuse"
            onTriggered: if (messageMenu.entry) messageList.reuseRequested(messageMenu.entry.text)
        }
        MessageCommand {
            objectName: "editReplyQuestion"
            visible: messageList.canChangeAnswer
                     && (!!messageMenu.entry?.replyQuestionId || messageList.resendable(messageMenu.entry))
            text: messageMenu.assistant ? qsTr("Edit and resend") : qsTr("Send from here")
            glyph: messageMenu.assistant ? "edit" : "reuse"
            onTriggered: messageList.editQuestion(messageMenu.entry)
        }
        MessageCommand {
            objectName: "sourceQuestion"
            visible: !!messageMenu.questionId
            text: qsTranslate("PromptHistory", "Jump to question")
            glyph: "back"
            onTriggered: messageList.jumpToPrompt(messageMenu.questionId)
        }
        MessageCommand {
            id: branchCommand
            objectName: "branchMessage:" + messageMenu.messageId
            text: qsTr("Branch from this message")
            glyph: "graph"
            onTriggered: if (messageMenu.entry) messageList.previewBranch(messageMenu.messageId)
        }
        MessageCommand {
            id: threadCommand
            objectName: "forkThread:" + messageMenu.messageId
            visible: messageMenu.assistant && messageMenu.entry.status === "succeeded"
            text: qsTr("Fork into a new chat")
            glyph: "comment"
            onTriggered: if (messageMenu.entry) messageList.previewBranch(messageMenu.messageId, false, true)
        }
        MessageCommand {
            id: rewindCommand
            objectName: "rewindMessage"
            visible: !!messageMenu.entry && messageList.isPrompt(messageMenu.entry)
            text: qsTr("Rewind to this question")
            glyph: "clock"
            onTriggered: if (messageMenu.entry) messageList.previewBranch(messageMenu.messageId, true)
        }
    }
    function isPrompt(entry) {
        return entry.role === "user" && !entry.inherited && !entry.goalId
               && entry.status !== "sending" && entry.status !== "pending"
               && entry.status !== "save_pending" && entry.text.trim().length > 0
    }
    function latestPrompt() {
        const items = messages
        for (let i = items.length - 1; i >= 0; --i) {
            if (isPrompt(items[i])) return items[i].text
        }
        return ""
    }
    // Take a snapshot only on opening the picker, not on every stream update.
    function promptHistory(navigating = false, savedOnly = false) {
        const result = [], seen = new Set()
        const items = messages
        for (let i = items.length - 1; i >= 0; --i) {
            const entry = items[i]
            if (!isPrompt(entry) || (savedOnly && entry.status !== "saved")
                    || (!navigating && seen.has(entry.text))) continue
            if (!navigating) seen.add(entry.text)
            result.push({id: entry.id, text: entry.text, folded: entry.text.toLowerCase(), createdAt: entry.createdAt})
        }
        if (navigating)
            result.forEach((prompt, index) => prompt.number = result.length - index)
        return result
    }
    // Keep a single departure point through a series of jumps. Delegates
    // can be recycled, and originY depends on estimated heights, so retain
    // a message ID, a text position and its offset in this viewport.
    property string sessionKey: ""
    property var readingPoint: null
    property var destination: null
    // A virtualized delegate starts with a single line. Align only after
    // Qt has measured the full column and updated the ListView's extents.
    Connections {
        target: messageList.destination ? messageList.Window.window : null
        function onFrameSwapped() { messageList.settleJump() }
    }
    onSessionKeyChanged: {
        versionJump = null
        messageMenu.reset()
        outlinePicker.close()
        conversationMap.close()
        dockPoint = null
        readingPoint = null
        destination = null
        flash.clear()
    }
    function visibleLine() {
        if (count === 0 || !visible) return null
        const y = Math.min(bodyMetrics.lineSpacing, height / 2)
        const row = itemAt(width / 2, contentY + y) || itemAt(width / 2, contentY + y + spacing)
        if (!row) return null
        const body = row.messageBody
        const start = body.positionAt(0, Math.max(0, body.mapFromItem(messageList, 0, y).y))
        return {id: row.entry.id, row: row.index, start: start, y: lineY(body, start)}
    }
    function rememberReading() {
        if (!readingPoint) readingPoint = visibleLine()
    }
    // Docking a follow-up changes the line breaks, not the reading location.
    // This temporary alignment is independent of Back to reading.
    property var dockPoint: null
    function keepReadingLine(closing = false) {
        const previous = dockPoint
        dockPoint = null
        if (editingId || !visible) return
        stopReadingMotion()
        let point = visibleLine()
        if (closing && previous && messages[previous.row]?.id === previous.id) {
            // Reuse the original character across both reflows unless the
            // reader deliberately navigated away in the meantime.
            const body = itemAtIndex(previous.row)?.messageBody
            if (body && previous.start <= body.length
                    && Math.abs(lineY(body, previous.start) - previous.y) < bodyMetrics.lineSpacing)
                point = previous
        }
        if (!point || (destination && !destination.docking)) return
        if (!closing) dockPoint = point
        followTail = false
        destination = {row: point.row, point, docking: true, returning: closing}
    }
    // Persistent selections can outlive focus. Only a passage in this
    // pane's focused message (or its selection toolbar) belongs to Find.
    function findSelection() {
        for (const row of contentItem.children) {
            const body = row.messageBody
            if (!body || (!body.activeFocus && body !== selection.source)) continue
            return body.findSelection(row.index)
        }
        return null
    }
    function lineY(body, start) {
        return body.mapToItem(messageList, 0, body.positionToRectangle(start).y).y
    }
    function alignLine(body, start, y) {
        const top = originY
        const end = top + Math.max(0, contentHeight - height)
        contentY = Math.max(top, Math.min(end, contentY + lineY(body, start) - y))
    }
    function jumpToPrompt(id) {
        const row = messages.findIndex(entry => entry.id === id)
        if (row < 0) return
        rememberReading()
        moveToRow(row)
        // A recycled question can still have its one-line height here.
        // Following the provisional end would scroll past the first line
        // once Qt measures the question and the replies below it.
        destination = {row, point: {id}, prompt: true}
    }
    function moveToRow(row) {
        dockPoint = null
        stopReadingMotion()
        flash.clear()
        selection.dismiss()
        destination = null
        followTail = false
        positionViewAtIndex(row, ListView.Beginning)
    }
    function returnToReading() {
        const point = readingPoint
        if (!point) return
        readingPoint = null
        const row = messages.findIndex(entry => entry.id === point.id)
        if (row < 0) return
        moveToRow(row)
        destination = {row: row, point: point, returning: true}
    }

    // Compare the rendered range, not a substring search of raw Markdown.
    // Old snapshots and edits must never redirect to a similar sentence.
    Component { id: reader; MarkdownView { visible: false } }
    // Count only completed replies in this conversation. Reuse a rendered
    // body when possible; older rows need not be scrolled into view.
    function replyForCopy(number, wholeOnly) {
        const entries = messages
        for (let i = entries.length - 1; i >= 0; --i) {
            const item = entries[i]
            if (item.role !== "assistant" || item.inherited || item.status !== "succeeded" || !item.text.trim()) continue
            if (--number) continue
            const whole = {kind: "copy", text: item.text}
            if (wholeOnly) return [whole]
            const cached = itemAtIndex(i)?.messageBody
            if (cached && cached.source === item.text) return [whole, ...cached.copyParts()]
            const probe = reader.createObject(messageList, {source: item.text})
            const parts = probe.copyParts()
            probe.destroy()
            return [whole, ...parts]
        }
        return []
    }
    // Reuse the rendered answer where possible. An offscreen candidate
    // needs a probe only while building the map, not on every keystroke.
    // The renderer decides what is a heading or link (never code samples).
    function navigationParts(index, entry) {
        const cached = itemAtIndex(index)?.messageBody
        if (!cached && !/(?:nd-evidence:|^[ \t]*(?:#|[=-]+[ \t]*$))/im.test(entry.text)) return []
        const probe = cached?.source === entry.text ? cached : reader.createObject(messageList, {source: entry.text})
        const parts = probe.outline().filter(item => item.level)
        for (const ref of probe.documentModel.evidenceLinks())
            parts.push({text: ref.context || ref.title || ref.link, link: ref.link, label: ref.title,
                        position: ref.start, end: ref.start + ref.title.length})
        if (probe !== cached) probe.destroy()
        return parts.sort((a, b) => a.position - b.position)
    }
    function goToPassage(reference) {
        const anchor = Object.assign({}, reference.passage, {text: reference.text})
        const id = anchor.messageId
        const row = messages.findIndex(entry => entry.id === id)
        if (row < 0 || !visible || editingId === id) return false
        const entry = messages[row]
        if (anchor.version && anchor.version !== (entry.replyVersion || 1)) return false
        const cached = itemAtIndex(row)?.messageBody
        const probe = cached?.source === entry.text ? cached : reader.createObject(messageList, {source: entry.text})
        const range = probe.documentModel.locatePassage(anchor)
        if (probe !== cached) probe.destroy()
        if (range.start === undefined) return false
        rememberReading()
        moveToRow(row)
        destination = {row, point: {id, start: range.start, y: height / 3}, end: range.end,
                       source: entry.text, version: entry.replyVersion}
        if (probe === cached) settleJump()
        return true
    }
    function settleJump() {
        const target = destination
        destination = null
        if (!target || messages[target.row]?.id !== target.point.id) return
        forceLayout()
        if (target.prompt) {
            positionViewAtIndex(target.row, ListView.Beginning)
            followTail = atYEnd
            return
        }
        const body = itemAtIndex(target.row)?.messageBody
        if (!body) return
        if (target.source !== undefined && (body.source !== target.source
                || messages[target.row].replyVersion !== target.version)) return
        const start = Math.min(body.length, target.point.start)
        followTail = false
        alignLine(body, start, target.point.y)
        if (target.end !== undefined) flash.show(body, start, target.end)
        else if (target.returning) followTail = atYEnd
    }
    Timer {
        id: flash
        interval: 1800
        property var body: null
        property int first: 0
        property int last: 0
        readonly property bool marked: !!body && body.selectionStart === first && body.selectionEnd === last
        function show(item, start, end) {
            body = item
            first = start
            last = end
            item.select(start, end)
            restart()
        }
        function clear() {
            stop()
            if (marked) body.deselect()
            body = null
        }
        onTriggered: clear()
    }
    Binding { target: flash.body; when: flash.marked; property: "selectionColor"; value: Theme.findMark }
    Binding { target: flash.body; when: flash.marked; property: "selectedTextColor"; value: Theme.findText }

    ListModel { id: messageModel }
    // One view-local excerpt, never a message, a selectable answer or
    // model input. A burst before new text arrives keeps the same excerpt.
    property var interruptedDraft: null
    function refreshMessages() {
        const items = messages
        const last = items[items.length - 1]
        if (interruptedDraft && (last?.id !== interruptedDraft.reply || last.status !== "running"))
            interruptedDraft = null
        // Insert in front of the open reply rather than resetting the list,
        // losing the reader's place and recreating every visible delegate.
        const tail = messageModel.count - 1
        if (tail >= 0 && items.length > messageModel.count && items[tail].inputKind === "steer") {
            let end = tail + 1
            while (items[end]?.inputKind === "steer") ++end
            const previous = messageModel.get(tail).entry
            if (items[end]?.id === previous.id) {
                const body = itemAtIndex(tail)?.messageBody
                if (previous.status === "running" && previous.text && body?.length && items[end].status === "running") {
                    const excerpt = body.getText(0, Math.min(body.length, 240)).trim()
                    if (excerpt) interruptedDraft = {reply: previous.id, before: items[tail].id, text: excerpt}
                }
                messageModel.insert(tail, items.slice(tail, end).map(entry => ({entry: entry})))
            }
        }
        // Rebind the temporary row in place, including the excerpt of
        // the interrupted stream. A rejected send retracts only that row.
        const staged = tail >= 0 && messageModel.get(tail).entry.status === "sending" ? tail : tail - 1
        if (staged >= 0 && messageModel.get(staged).entry.status === "sending") {
            const id = messageModel.get(staged).entry.id
            const next = items[staged]
            if (next?.id !== id) {
                const accepted = next?.role === "user"
                if (interruptedDraft?.before === id)
                    interruptedDraft = accepted ? Object.assign({}, interruptedDraft, {before: next.id}) : null
                if (accepted) messageModel.setProperty(staged, "entry", next)
                else messageModel.remove(staged)
            }
        }
        let reset = messageModel.count > items.length
        for (let i = 0; !reset && i < messageModel.count; ++i)
            reset = messageModel.get(i).entry.id !== items[i].id
        // Switching an earlier answer can restore a long continuation. Keep
        // the chosen question in view instead of jumping to its last reply.
        const jump = reset && versionJump && items[versionJump.row]?.role === "user"
                     && items[versionJump.row].id !== versionJump.id ? versionJump.row : -1
        if (reset) {
            dockPoint = null
            versionJump = null
            readingWheel.stop()
            messageMenu.reset()
            conversationMap.close()
            destination = null
            flash.clear()
            if (readingPoint && !items.some(item => item.id === readingPoint.id)) readingPoint = null
            if (editingId && !items.some(item => item.id === editingId)) closeEditor()
            tailMotion.stop()
            messageList.followTail = jump < 0
            messageModel.clear()
        }
        // Insert new messages in one batch so the view lays out once, not once per row.
        const known = messageModel.count
        if (items.length > known) {
            const added = items.slice(known)
            if (jump < 0 && !followTail && added.some(entry => entry.role === "assistant" && entry.text))
                newReply = true
            messageModel.append(added.map(entry => ({entry: entry})))
        }
        for (let i = 0; i < known; ++i) {
            const old = messageModel.get(i).entry
            // A status change, a local edit or an updated usage count isn't
            // new answer text. Count a streaming tail only while paused.
            if (!followTail && old.status === "running" && items[i].role === "assistant"
                    && items[i].text && old.text !== items[i].text)
                newReply = true
            if (old.text !== items[i].text || old.edited !== items[i].edited || old.status !== items[i].status || old.runId !== items[i].runId
                    || old.steerReply !== items[i].steerReply
                    || old.canResend !== items[i].canResend
                    || old.replyQuestionId !== items[i].replyQuestionId
                    || old.replyVersion !== items[i].replyVersion
                    || old.replyVersionCount !== items[i].replyVersionCount
                    || old.followUpCount !== items[i].followUpCount
                    || old.hasFollowUpDraft !== items[i].hasFollowUpDraft
                    || old.turnUsage?.elapsedMs !== items[i].turnUsage?.elapsedMs
                    || old.turnUsage?.effort?.level !== items[i].turnUsage?.effort?.level
                    || old.turnUsage?.effort?.reason !== items[i].turnUsage?.effort?.reason
                    || old.turnUsage?.delivery !== items[i].turnUsage?.delivery
                    || old.turnUsage?.recovery !== items[i].turnUsage?.recovery
                    || old.turnUsage?.savedCharacters !== items[i].turnUsage?.savedCharacters)
                messageModel.setProperty(i, "entry", items[i])
        }
        if (jump >= 0) {
            newReply = false
            moveToRow(jump)
            destination = {row: jump, point: {id: items[jump].id}, prompt: true}
        }
        scheduleFollow()
    }
    Component.onCompleted: refreshMessages()
    onMessagesChanged: refreshMessages()
    onHeightChanged: { readingWheel.stop(); selection.dismiss(); scheduleFollow() }
    // A conversation of several turns is laid out from its first message, so
    // the end is found by going there again as the content is measured.
    // The messages near the end have to outlive those moves: one created
    // anew starts short, the estimated content height collapses with it, and
    // the view chases an end that keeps moving.
    cacheBuffer: 20000
    onContentHeightChanged: scheduleFollow()

    property bool followTail: true
    property bool newReply: false
    function scheduleFollow() {
        if (!editingId && followTail && !followTimer.running) followTimer.start()
    }
    onFollowTailChanged: {
        if (followTail) {
            newReply = false
            destination = null
        } else {
            followTimer.stop()
            tailMotion.stop()
        }
    }
    // Ease a few newly wrapped lines into view. Never animate a history
    // jump or fight wheel, trackpad, scrollbar or touch input.
    NumberAnimation {
        id: tailMotion
        target: messageList
        property: "contentY"
        duration: 90
        easing.type: Easing.OutCubic
        onFinished: messageList.scheduleFollow()
    }
    Timer {
        id: followTimer
        interval: 0
        onTriggered: {
            if (!messageList.followTail || messageList.atYEnd) return
            const end = messageList.originY + messageList.contentHeight - messageList.height
            // Expanding a long log at the live edge should reveal its
            // beginning, not scroll the disclosure and first failures away.
            const log = messageList.itemAtIndex(messageList.count - 1)?.executionView
            if (log?.expanded && log.height + 2 * Theme.rowHeight > messageList.height) {
                messageList.followTail = false
                const y = log.mapToItem(messageList, 0, 0).y
                messageList.contentY += Math.max(0, y - Theme.spaceSmall)
                return
            }
            const distance = end - messageList.contentY
            const last = messageList.messages[messageList.messages.length - 1]
            if (Theme.motionAllowed && !messageList.steerPhase && last?.status === "running"
                    && distance > 1 && distance < messageList.height / 3) {
                if (tailMotion.running && tailMotion.to === end) return
                tailMotion.to = end
                tailMotion.restart()
            } else {
                tailMotion.stop()
                messageList.positionViewAtEnd()
            }
        }
    }
    FontMetrics { id: bodyMetrics; font.pointSize: Theme.bodyPointSize }
    FontMetrics { id: effortMetrics; font.pointSize: Theme.smallPointSize }
    TextMetrics { id: updateReceipt; font: effortMetrics.font; text: qsTr("Update · Edited") }
    // Zoom keeps the same reading line without changing the back target.
    Connections {
        target: appearance
        function onReadingSizeAboutToChange() {
            if (messageList.followTail || messageList.editingId || messageList.destination) return
            // Don't let the next wheel frame restore a pre-zoom pixel offset.
            messageList.stopReadingMotion()
            const point = messageList.visibleLine()
            if (point) messageList.destination = {row: point.row, point: point}
        }
    }
    function stopReadingMotion() {
        readingWheel.stop()
        cancelFlick()
    }
    function readPage(key) {
        if (editingId || !visible || contentHeight <= height) return false
        const half = height / 2
        if (key === Qt.Key_PageUp || key === Qt.Key_PageDown) {
            readingWheel.advance(key === Qt.Key_PageUp ? -half : half, false)
        } else if (key === Qt.Key_Home || key === Qt.Key_End) {
            stopReadingMotion()
            destination = null
            followTail = key === Qt.Key_End
            if (followTail) positionViewAtEnd()
            else positionViewAtBeginning()
        } else return false
        return true
    }
    WheelScroll {
        id: readingWheel
        viewport: messageList
        // Two lines of prose per system scroll line, with overlap on short panes.
        step: Math.min(messageList.height * 0.75,
                       2 * bodyMetrics.lineSpacing * Math.max(4, Qt.styleHints.wheelScrollLines))
        onStarting: {
            messageList.destination = null
            messageList.followTail = false
        }
        onSettled: messageList.followTail = messageList.atYEnd
    }
    readonly property bool wheelGliding: readingWheel.gliding
    onMovementStarted: { readingWheel.stop(); destination = null; followTail = false }
    onMovementEnded: if (!destination) followTail = atYEnd
    clip: true
    spacing: Theme.spaceSmall
    onWidthChanged: { readingWheel.stop(); selection.dismiss(); scheduleFollow() }
    onVisibleChanged: if (!visible) readingWheel.stop()
    model: messageModel
    ScrollBar.vertical: ThemedScrollBar {
        active: readingWheel.scrolling || pressed || hovered || messageList.moving
        onPressedChanged: {
            if (pressed) { readingWheel.stop(); messageList.destination = null }
            messageList.followTail = !pressed && messageList.atYEnd
        }
    }
    // Track only the row under the viewport, never parse offscreen answers
    // or rebuild a table of contents while streaming or scrolling.
    readonly property Item longReply: {
        if (!visible || editingId || height <= 0 || contentHeight <= height) return null
        const row = itemAt(width / 2, contentY + height / 2)
        return row && !row.fromUser && !row.messageBody.streaming
               && row.messageBody.height > height ? row : null
    }
    function openOutline() {
        const row = longReply
        if (!row) return
        stopReadingMotion()
        const body = row.messageBody
        const entries = []
        let code = 0, depth = 0
        for (const part of body.outline()) {
            if (part.level) depth = part.level
            const indent = "  ".repeat(part.level ? depth - 1 : depth)
            const title = part.level ? part.text : qsTranslate("MarkdownView", "Code") + " " + (++code)
            entries.push({title: indent + title, detail: part.language || "", position: part.position,
                          inset: part.headerHeight || 0})
        }
        if (!entries.length || entries[0].position > 0)
            entries.unshift({title: qsTr("Start of reply"), position: 0})
        entries.push({title: qsTr("End of reply"), position: body.length})
        outlinePicker.source = body.source
        outlinePicker.messageId = row.entry.id
        outlinePicker.entries = entries
        const top = body.positionAt(0, Math.max(0, body.mapFromItem(messageList, 0, Theme.spaceMedium).y))
        outlinePicker.current = Math.max(0, entries.filter(entry => entry.position <= top).length - 1)
        outlinePicker.show()
    }
    SearchPicker {
        id: outlinePicker
        parent: messageList
        x: (parent.width - width) / 2
        y: messageList.sideContext ? Theme.spaceTiny : parent.height - height - Theme.spaceSmall
        width: Math.min(440, parent.width - 2 * Theme.spaceSmall)
        maximumRows: Math.max(1, Math.min(7, Math.floor((parent.height - 88) / results.rowHeight)))
        results.rowHeight: Theme.navigationHeight
        filterName: "replyOutlineSearch"
        listName: "replyOutlineResults"
        placeholder: qsTr("Reply outline")
        emptyMessage: qsTranslate("WorkspaceSettings", "No matches")
        titleRole: "title"
        detailRole: "detail"
        property string source: ""
        property string messageId: ""
        property var entries: []
        property int current: -1
        matches: query ? entries.filter(entry => (entry.title + " " + (entry.detail || "")).toLowerCase().includes(query)) : entries
        checkedIndex: query ? matches.indexOf(entries[current]) : current
        // SearchPicker closes before delivering the choice. Release the
        // snapshot once the selected range has been checked.
        onClosed: Qt.callLater(() => {
            if (visible) return
            source = messageId = ""
            entries = []
        })
        onChosen: entry => {
            const row = messageList.longReply
            if (!row || row.entry.id !== messageId || row.messageBody.source !== source) return
            messageList.rememberReading()
            messageList.stopReadingMotion()
            messageList.destination = null
            messageList.followTail = false
            flash.clear()
            selection.dismiss()
            messageList.alignLine(row.messageBody, entry.position, Theme.spaceMedium + (entry.inset || 0))
            messageList.focusComposerRequested()
        }
    }
    ConversationMap {
        id: conversationMap
        transcript: messageList
    }
    Row {
        id: jumpStrip
        parent: messageList.navigationDock || messageList
        visible: messageList.visible
        anchors.right: parent.right
        anchors.verticalCenter: messageList.navigationDock ? parent.verticalCenter : undefined
        anchors.bottom: messageList.navigationDock ? undefined : parent.bottom
        z: 2
        spacing: Theme.spaceTiny
        readonly property bool compact: !!messageList.navigationDock
                                       && (messageList.sideContext || parent.width < 520)
        readonly property real available: (compact ? 0 : messageList.navigationDock ? parent.width / 2 : messageList.width)
                                          - 2 * spacing - (outlineButton.visible ? outlineButton.width + spacing : 0)
                                          - (mapButton.visible ? mapButton.width + spacing : 0)
        ActionButton {
            id: mapButton
            objectName: "conversationMap"
            visible: !!messageList.navigationDock && messageList.canOpenMap
            glyph: "link"
            glyphColor: Theme.workbenchInk
            hint: qsTr("Conversation map") + (Qt.platform.os === "osx" ? " · ⇧⌘L" : " · Ctrl+Shift+L")
            implicitHeight: Theme.navigationHeight
            focusPolicy: Qt.TabFocus
            onClicked: messageList.openMap()
        }
        ActionButton {
            id: outlineButton
            objectName: "replyOutline"
            visible: !!messageList.longReply
            glyph: "outline"
            glyphColor: Theme.activityInk
            text: jumpStrip.compact || !messageList.navigationDock || backButton.visible || latest.update ? "" : qsTr("Reply outline")
            font.pointSize: Theme.smallPointSize
            width: jumpStrip.compact ? height : Math.min(implicitWidth, Math.max(height, jumpStrip.parent.width / 2))
            hint: qsTr("Reply outline") + (Qt.platform.os === "osx" ? " · ⇧⌘J" : " · Ctrl+Shift+J")
            implicitHeight: Theme.navigationHeight
            focusPolicy: Qt.TabFocus
            onClicked: messageList.openOutline()
        }
        ActionButton {
            id: backButton
            objectName: "returnToReading"
            visible: !messageList.editingId && !!messageList.readingPoint
            glyph: "back"
            implicitHeight: Theme.navigationHeight
            text: !jumpStrip.compact && messageList.width >= 400 ? qsTr("Back to reading") : ""
            hint: qsTr("Back to reading")
            font.pointSize: Theme.smallPointSize
            width: Math.min(implicitWidth, Math.max(height, jumpStrip.available / 2 - Theme.spaceSmall))
            focusPolicy: Qt.TabFocus
            onClicked: {
                messageList.returnToReading()
                messageList.focusComposerRequested()
            }
        }
        ActionButton {
            id: latest
            objectName: "jumpToLatest"
            visible: !messageList.editingId && !messageList.followTail && !messageList.atYEnd && messageList.contentHeight > messageList.height
            glyph: "latest"
            implicitHeight: Theme.navigationHeight
            font.pointSize: Theme.smallPointSize
            readonly property string activity: {
                const run = messageList.liveRun
                if (!run) return ""
                const parts = []
                if (messageList.steerPhase) parts.push(messageList.steerPhase)
                if (messageList.elapsed) parts.push(messageList.elapsed)
                if (run.steps > 0) parts.push(qsTranslate("ExecutionView", "Steps: %1").arg(run.steps))
                if (run.failedTools) parts.push(qsTranslate("ExecutionView", "Failed") + ": " + run.failedTools)
                if (messageList.quiet) parts.push(messageList.quiet)
                return parts.join(" · ")
            }
            glyphColor: messageList.liveRun || messageList.newReply ? Theme.activityInk : Theme.secondary
            readonly property string update: activity || (messageList.newReply ? qsTr("New reply") : "")
            text: jumpStrip.compact ? "" : update
            leftPadding: labelled ? Theme.spaceSmall + Theme.spaceTiny : 7
            rightPadding: labelled ? Theme.spaceMedium : 7
            width: Math.min(implicitWidth, Math.max(height, jumpStrip.available - (backButton.visible ? backButton.width + Theme.spaceSmall : 0)))
            hint: (jumpStrip.compact || messageList.quiet) && update ? qsTr("Jump to latest") + " · " + update : qsTr("Jump to latest")
            Accessible.description: update
            onClicked: {
                messageList.destination = null
                if (messageList.liveRun) messageList.rememberReading()
                else messageList.readingPoint = null
                messageList.stopReadingMotion()
                messageList.followTail = true
                messageList.positionViewAtEnd()
                messageList.scheduleFollow()
            }
        }
    }
    SelectionActions {
        id: selection
        parent: messageList
    }
    onContentYChanged: {
        if (selection.visible) selection.dismiss()
        if (messageMenu.visible) messageMenu.close()
    }
    delegate: Item {
        id: messageRow
        readonly property alias messageBody: messageText
        readonly property alias executionView: execution
        required property var entry
        required property int index
        readonly property bool editing: !!messageList.editingId && messageList.editingId === entry.id
        function finishEdit() {
            messageList.closeEditor()
            if (editButton.visible) editButton.forceActiveFocus()
        }
        readonly property bool fromUser: entry.role === "user"
        readonly property bool savedUpdate: fromUser && entry.inputKind === "steer" && entry.status === "saved"
        readonly property bool retryable: !!entry.replyQuestionId && messageList.canChangeAnswer && !messageList.editingId
        readonly property bool errorAnswer: !fromUser && !!entry.replyQuestionId
                                            && (entry.status === "failed" || entry.status === "interrupted"
                                                || entry.status === "cancelled")
        // Sign replies consistently across clients. An ordinary question
        // already has a distinct bubble at the trailing edge.
        readonly property string speaker: (entry.inherited ? qsTr("%1 · Main conversation") : "%1").arg(
            fromUser ? (entry.goalId ? qsTr("Goal") : qsTr("You"))
                     : entry.goalRound > 0 ? qsTr("NeverD · Goal round %1").arg(entry.goalRound) : "NeverD")
        readonly property bool named: !fromUser || !!entry.inherited || !!entry.goalId
        readonly property string recovery: !fromUser && !entry.inherited && !entry.contextSkipped
            && !entry.edited && (entry.status === "interrupted" || entry.status === "failed")
            ? entry.turnUsage?.recovery || "" : ""
        readonly property string recoveryText: {
            switch (recovery) {
            case "prefix": return qsTr("%1 characters saved. Continue in a new reply or repair a copy. Review the draft before sending.").arg(entry.turnUsage.savedCharacters)
            case "format": return qsTr("%1 characters saved. Format not verified. Review the repair draft in a copy before sending.").arg(entry.turnUsage.savedCharacters)
            case "unsent": return qsTr("No answer request was sent. Check the question before resending.")
            case "empty": return qsTr("No visible answer. Review the question before resending.")
            case "rejected": return qsTr("The provider rejected the request. Check the error before retrying.")
            default: return ""
            }
        }
        readonly property string interruptionText: entry.contextSkipped
            ? qsTr("Interrupted. This draft was not added to the model context. Copy any text you want to reuse.")
            : qsTr("Interrupted. This turn will not resume automatically.")
        readonly property string delivery: !fromUser && !entry.edited && entry.status === "succeeded"
            ? entry.turnUsage?.delivery || "" : ""
        readonly property string deliveryText: delivery === "verified" ? qsTr("Output constraints verified")
            : delivery === "unverified" ? qsTr("Generated · not verified") : ""
        readonly property string statusText: ({sending: qsTr("Sending…"), succeeded: deliveryText, running: execution.visible ? "" : qsTr("Analyzing…"), partial: qsTr("Partially completed"), failed: qsTr("Not completed"), cancelled: qsTr("Stopped"), interrupted: interruptionText, save_pending: qsTr("Save pending. Reopen the project to recover this reply without resending."), snapshot: qsTr("Partial reply captured when the side chat was created"), pending: qsTr("Will be added to the task when the current call finishes")}[entry.status] || (entry.inputKind === "steer" ? qsTr("Added to the current task") : ""))
        width: messageList.width
        // Rich text can finish measuring before the nested layouts do.
        // Don't let the view pack several long replies into one screen and
        // evict the tail again when those rows grow on the next frame.
        height: Math.max(messageColumn.implicitHeight, messageText.visible ? messageText.contentHeight : 0)
        onHeightChanged: {
            if (index === messageList.count - 1) messageList.scheduleFollow()
        }
        Accessible.role: Accessible.Paragraph
        Accessible.name: speaker
        HoverHandler { id: messageHover }
        ColumnLayout {
            id: messageColumn
            // Leave room for both ends of a code span at a wrapped line edge.
            x: Math.max(messageList.readingInset, messageRow.fromUser ? 0 : Theme.spaceTiny)
            width: Math.max(0, parent.width - 2 * x)
            spacing: Theme.spaceTiny
            Loader {
                Layout.fillWidth: true
                Layout.bottomMargin: Theme.spaceSmall
                active: messageRow.entry.inputKind === "steer" && messageList.interruptedDraft?.before === messageRow.entry.id
                visible: active
                sourceComponent: Label {
                    objectName: "steerPreview"
                    textFormat: Text.PlainText
                    text: qsTr("Earlier draft: %1").arg(messageList.interruptedDraft?.text || "")
                    color: Theme.secondary
                    font.pointSize: Theme.basePointSize
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
            }
            RowLayout {
                visible: messageRow.named
                Layout.alignment: messageRow.fromUser ? Qt.AlignRight : Qt.AlignLeft
                Layout.leftMargin: messageRow.fromUser ? 0 : 2
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                spacing: Theme.spaceSmall
                Label {
                    textFormat: Text.PlainText
                    text: messageRow.speaker
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                }
                // Keep navigation near the start of the answer, separate
                // from elapsed time, copy and the execution controls.
                Loader {
                    active: messageRow.entry.replyVersionCount > 1
                    visible: active
                    sourceComponent: RowLayout {
                        id: pager
                        spacing: 0
                        readonly property int current: messageRow.entry.replyVersion || 1
                        readonly property int total: messageRow.entry.replyVersionCount || 1
                        MessageTool {
                            objectName: "previousAnswer:" + messageRow.entry.id
                            glyphColor: Theme.text
                            glyph: "chevron_right"
                            LayoutMirroring.enabled: !appearance.rightToLeft
                            LayoutMirroring.childrenInherit: true
                            hint: qsTr("Previous answer")
                            clipGlyph: actions.clipped
                            enabled: messageRow.retryable && pager.current > 1
                            onClicked: messageList.changeVersion(messageRow.entry, -1)
                        }
                        Label {
                            objectName: "answerVersion:" + messageRow.entry.id
                            textFormat: Text.PlainText
                            text: pager.current + "/" + pager.total
                            color: Theme.secondary
                            font.pointSize: Theme.smallPointSize
                            Accessible.name: qsTr("Answer %1 of %2").arg(pager.current).arg(pager.total)
                        }
                        MessageTool {
                            objectName: "nextAnswer:" + messageRow.entry.id
                            glyphColor: Theme.text
                            glyph: "chevron_right"
                            hint: qsTr("Next answer")
                            clipGlyph: actions.clipped
                            enabled: messageRow.retryable && pager.current < pager.total
                            onClicked: messageList.changeVersion(messageRow.entry, 1)
                        }
                    }
                }
            }
            Loader {
                id: sentImages
                Layout.fillWidth: true
                active: messageRow.fromUser && !!messageRow.entry.context?.some(ref => ref.kind === "image")
                visible: active
                sourceComponent: ImageStrip {
                    references: messageRow.entry.context
                    rootPath: messageList.backend?.activeProject?.imageRoot || ""
                    onReuseRequested: ref => imageInput.reuse(rootPath, ref, messageList.sideContext)
                }
            }
            Loader {
                id: sentQuotes
                Layout.fillWidth: true
                // Only instantiate a strip for messages with anchored quotes.
                // Read the immutable snapshot rather than an item delegate.
                readonly property var quotes: messageRow.fromUser && messageRow.entry.context
                    ? messageRow.entry.context.filter(ref => ref.kind === "selection" && ref.passage) : []
                active: quotes.length > 0
                visible: active
                sourceComponent: ContextChips {
                    removable: false
                    transcript: messageList
                    references: sentQuotes.quotes
                }
            }
            Loader {
                Layout.fillWidth: true
                active: messageRow.editing
                visible: active
                sourceComponent: Pane {
                    id: editPanel
                    objectName: "messageEditPanel"
                    padding: Theme.spaceSmall + Theme.spaceTiny
                    // Include the button's lower hit inset in the visible gutter.
                    bottomPadding: padding - Theme.spaceTiny
                    background: Rectangle {
                        radius: Theme.largeRadius
                        color: Theme.userBubble
                        border.width: Theme.highContrast ? 1 : 0
                        border.color: body.activeFocus ? Theme.emphasis : Theme.bubbleBorder
                    }
                    property bool failed: false
                    readonly property bool canResend: messageList.canChangeAnswer && messageList.resendable(messageRow.entry)
                    property bool resendFailed: false
                    function resend() {
                        if (!resendButton.enabled) return
                        // Sending can synchronously replace this delegate.
                        // Keep the owning list, not a stale editor, on success.
                        const list = messageList
                        const question = messageRow.entry.id
                        if (!list.anchorQuestion(question)) return
                        if (list.backend.editAndResend(question, body.text, list.sideContext)) {
                            if (list.editingId === question) list.closeEditor()
                            return
                        }
                        list.versionJump = null
                        resendFailed = true
                        failed = true
                        body.forceActiveFocus()
                    }
                    function save() {
                        if (!saveButton.enabled) return
                        resendFailed = false
                        if (messageList.backend.editMessage(messageRow.entry.id, body.text, messageList.sideContext)) {
                            messageRow.finishEdit()
                            return
                        }
                        failed = true
                        body.forceActiveFocus()
                    }
                    contentItem: ColumnLayout {
                        spacing: 0
                        ScrollPane {
                            wheelInput.outerWheel: readingWheel
                            Layout.fillWidth: true
                            // Keep the scroll bar in the gutter and the actions outside the scroll area.
                            Layout.leftMargin: -editPanel.padding
                            Layout.rightMargin: -editPanel.padding
                            Layout.preferredHeight: Math.max(44, Math.min(Math.ceil(body.contentHeight),
                                                                        Math.floor(messageList.height * 0.45)))
                            clip: true
                            contentWidth: availableWidth
                            TextArea {
                                id: body
                                objectName: "messageEditor"
                                Accessible.name: qsTr("Edit message")
                                hoverEnabled: true
                                ContextMenu.menu: EditMenu { editor: body }
                                textFormat: TextEdit.PlainText
                                selectByMouse: true
                                wrapMode: TextEdit.Wrap
                                font.pointSize: Theme.bodyPointSize
                                color: Theme.text
                                selectionColor: Theme.passageSelection
                                selectedTextColor: Theme.passageSelectionText
                                padding: 0
                                leftPadding: editPanel.padding
                                rightPadding: editPanel.padding
                                background: null
                                Component.onCompleted: {
                                    text = messageList.editBuffer
                                    if (messageRow.fromUser) cursorPosition = length
                                    forceActiveFocus()
                                }
                                onTextChanged: {
                                    if (messageRow.editing) messageList.editBuffer = text
                                    editPanel.failed = false
                                }
                                Keys.onPressed: event => {
                                    if (inputMethodComposing) return
                                    if (event.key === Qt.Key_Escape) {
                                        event.accepted = true
                                        messageRow.finishEdit()
                                    } else if (event.key === Qt.Key_Enter || event.key === Qt.Key_Return) {
                                        const modifiers = event.modifiers & ~Qt.KeypadModifier
                                        const saveOnly = modifiers === Qt.ControlModifier
                                        // Keep newline editing for replies and Shift+Enter. Never
                                        // turn a held key or IME confirmation into a second send.
                                        if (!saveOnly && (modifiers !== Qt.NoModifier || !editPanel.canResend)) return
                                        event.accepted = true
                                        if (event.isAutoRepeat) return
                                        if (saveOnly) editPanel.save()
                                        else editPanel.resend()
                                    }
                                }
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: editPanel.failed
                            textFormat: Text.PlainText
                            text: editPanel.resendFailed ? qsTr("Could not resend this question.") : qsTr("Could not save this edit.")
                            wrapMode: Text.Wrap
                            color: Theme.error
                            font.pointSize: Theme.smallPointSize
                        }
                        GridLayout {
                            id: editActions
                            // The loader has the column width before the pane is polished.
                            readonly property real available: Math.max(0, messageColumn.width - 2 * editPanel.padding)
                            readonly property real buttonWidth: Math.max(cancelButton.implicitWidth, saveButton.implicitWidth)
                            columns: {
                                // For a plain edit the two faces stay equal, even when stacked.
                                if (!resendButton.visible)
                                    return 2 * buttonWidth + columnSpacing <= available ? 2 : 1
                                // With a third action, let the shorter caption give up space
                                // before stacking three full rows in a narrow side chat.
                                const pair = cancelButton.implicitWidth + saveButton.implicitWidth + columnSpacing
                                if (pair + columnSpacing + resendButton.implicitWidth <= available) return 3
                                return pair <= available ? 2 : 1
                            }
                            columnSpacing: 6
                            rowSpacing: 0 // The two vertical insets already leave a small gap.
                            Layout.alignment: Qt.AlignRight
                            Layout.fillWidth: false
                            Layout.maximumWidth: available
                            Keys.onEscapePressed: messageRow.finishEdit()
                            ActionButton {
                                id: cancelButton
                                compactFace: true
                                font.pointSize: Theme.smallPointSize
                                objectName: "cancelMessageEdit"
                                Layout.minimumWidth: implicitWidth
                                Layout.preferredWidth: editActions.buttonWidth
                                Layout.fillWidth: true
                                text: qsTranslate("Main", "Cancel")
                                hint: text + " · Esc"
                                onClicked: messageRow.finishEdit()
                            }
                            ActionButton {
                                id: saveButton
                                compactFace: true
                                font.pointSize: Theme.smallPointSize
                                objectName: "saveMessage"
                                Layout.minimumWidth: implicitWidth
                                Layout.preferredWidth: editActions.buttonWidth
                                Layout.fillWidth: true
                                text: qsTranslate("FunctionModesEditor", "Save")
                                hint: text + " · " + (Qt.platform.os === "osx" ? "⌘↵" : "Ctrl+↵")
                                primary: !resendButton.visible
                                enabled: messageList.canEdit && body.text.trim().length > 0
                                onClicked: editPanel.save()
                            }
                            ActionButton {
                                id: resendButton
                                objectName: "resendMessage"
                                compactFace: true
                                wrapLabel: true
                                font.pointSize: Theme.smallPointSize
                                visible: editPanel.canResend
                                enabled: visible && saveButton.enabled
                                Layout.columnSpan: editActions.columns === 2 ? 2 : 1
                                Layout.fillWidth: true
                                Layout.minimumWidth: Math.min(implicitWidth, editActions.available)
                                text: qsTr("Send from here")
                                hint: text + " · ↵"
                                primary: true
                                onClicked: editPanel.resend()
                            }
                        }
                    }
                }
                onLoaded: {
                    messageList.forceLayout()
                    messageList.positionViewAtIndex(messageRow.index, ListView.Contain)
                }
            }
            Rectangle {
                id: bubble
                visible: !messageRow.editing && (!sentImages.active || !!messageRow.entry.text)
                TextMetrics { id: userMetrics; text: messageRow.fromUser ? messageRow.entry.text : ""; font: messageText.font }
                // The person's words are as wide as they are, within four
                // fifths of the column; an answer takes the column.
                Layout.preferredWidth: messageRow.fromUser
                    ? Math.min(messageColumn.width * 0.8, Math.max(64, Math.ceil(userMetrics.advanceWidth) + 2 * Theme.spaceMedium + 2))
                    : messageColumn.width
                Layout.alignment: messageRow.fromUser ? Qt.AlignRight : Qt.AlignLeft
                implicitHeight: bubbleContent.implicitHeight + (messageRow.fromUser ? 2 * Theme.spaceSmall : 0)
                radius: messageRow.fromUser ? Math.min(Theme.chatRadius, height / 2) : 0
                color: messageRow.fromUser ? Theme.userBubble : Theme.assistantBubble
                // High contrast, whose fills are one, outlines the bubble.
                border.width: messageRow.fromUser ? 1 : 0
                border.color: Theme.bubbleBorder
                antialiasing: true
                ColumnLayout {
                    id: bubbleContent
                    anchors.left: parent.left; anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.leftMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                    anchors.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                    // The last line of the rich text already carries leading below the baseline.
                    anchors.topMargin: messageRow.fromUser ? Theme.spaceSmall + 2 : 0
                    MarkdownView {
                        id: messageText
                        objectName: "messageText:" + messageRow.entry.id
                        viewport: messageList
                        Layout.fillWidth: true
                        source: messageRow.entry.text
                        visible: messageRow.fromUser || source.length > 0
                        canReference: messageList.backend !== null
                        canAskSide: messageList.backend !== null && !messageList.sideContext
                        canFollowUp: canAskSide && !messageList.editingId && !messageRow.entry.inherited
                                     && !!messageRow.entry.id && typeof messageList.backend.passageThread === "function"
                                     && (messageRow.entry.status === "saved" || messageRow.entry.status === "succeeded"
                                         || messageRow.entry.status === "partial")
                        function passage(text, start) {
                            return documentModel.selectPassage(messageRow.entry.id, messageRow.entry.replyVersion || 1,
                                                               start, text)
                        }
                        onFollowUpRequested: (text, start) => {
                            const anchor = passage(text, start)
                            if (canFollowUp && anchor.text) messageList.passageRequested(anchor, messageText)
                        }
                        onReferenceRequested: (text, start) => {
                            const title = qsTr("Conversation selection")
                            const client = messageList.backend
                            if (typeof client.attachAnchoredPassage === "function") {
                                const anchor = passage(text, start)
                                if (anchor.text) client.attachAnchoredPassage(anchor, title, messageList.sideContext)
                                else client.attachSelection(text, title, messageList.sideContext)
                            } else client.attachPassage(text, title, messageList.sideContext, messageRow.entry.id, start)
                            messageList.focusComposerRequested()
                        }
                        // TextEdit finalizes the selection on release. Wait for it,
                        // and never treat a find hit or stream reflow as a gesture.
                        PointHandler {
                            acceptedButtons: Qt.LeftButton
                            onActiveChanged: {
                                if (active) { flash.clear(); selection.dismiss() }
                                else Qt.callLater(selection.showFor, messageText)
                            }
                        }
                        Keys.onReleased: event => {
                            if (event.modifiers & Qt.ShiftModifier || event.matches(StandardKey.SelectAll))
                                Qt.callLater(selection.showFor, messageText)
                        }
                        Keys.onTabPressed: event => {
                            event.accepted = selection.source === messageText
                            if (event.accepted) selection.focusFirst()
                        }
                        Keys.onEscapePressed: event => {
                            event.accepted = selection.source === messageText
                            if (event.accepted) selection.dismiss()
                        }
                        onSideQuestionRequested: text => messageList.backend.createSideChatFromSelection(text)
                        streaming: messageRow.entry.status === "running"
                        fileLinkClient: messageList.backend
                        onLinkRequested: link => messageList.linkRequested(link)
                        onContentHeightChanged: {
                            if (messageRow.index === messageList.count - 1) messageList.scheduleFollow()
                        }
                    }
                }
            }
            // A long interruption notice needs the full width, especially
            // next to elapsed time and the three actions in a side chat.
            Label {
                objectName: "messageStatus"
                Layout.fillWidth: true
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                textFormat: Text.PlainText
                // A burst needs one acknowledgement. After a local edit
                // only the footer applies: the new text was not sent.
                visible: !messageRow.editing && messageRow.statusText.length > 0 && !brief.active
                         && !(messageRow.savedUpdate && messageRow.entry.edited)
                         && !(messageRow.entry.inputKind === "steer"
                              && ((messageRow.index === messageList.count - 2
                                   && (messageList.steerPhase || (messageList.liveRun && messageRow.entry.status === "saved")))
                                  || (messageRow.entry.status === "saved"
                                      && messageList.messages[messageRow.index + 1]?.inputKind === "steer")))
                text: messageRow.recoveryText || messageRow.statusText
                color: messageRow.entry.status === "save_pending" ? Theme.error
                     : messageRow.entry.status === "failed" || messageRow.entry.status === "partial"
                       ? Theme.attention : Theme.secondary
                font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap
                horizontalAlignment: messageRow.fromUser ? Text.AlignRight : Text.AlignLeft
            }
            Loader {
                Layout.fillWidth: true
                visible: active
                active: messageRow.index === messageList.count - 1
                        && (messageRow.recovery === "prefix" || messageRow.recovery === "format")
                        && messageList.canEdit && !messageList.editingId
                        && !messageList.owner?.draft && !messageList.owner?.draftContext?.length
                        && !messageList.owner?.pendingInputs?.length
                sourceComponent: Flow {
                    spacing: Theme.spaceTiny
                    ActionButton {
                        objectName: "continueReply"
                        visible: messageRow.recovery === "prefix"
                        chip: true
                        width: Math.min(implicitWidth, parent.width)
                        text: qsTr("Draft continuation")
                        onClicked: {
                            if (messageList.backend.prepareReplyRecovery(messageRow.entry.id, messageList.sideContext, false))
                                messageList.focusComposerRequested()
                        }
                    }
                    ActionButton {
                        objectName: "repairReply"
                        chip: true
                        width: Math.min(implicitWidth, parent.width)
                        text: qsTr("Repair in a copy")
                        onClicked: messageList.backend.prepareReplyRecovery(messageRow.entry.id, messageList.sideContext, true)
                    }
                }
            }
            // Keep the log, time and controls together at the reading edge.
            // Measure all actions even before hover: a reveal must not reflow
            // the document or move the target out from under the pointer.
            GridLayout {
                id: footer
                visible: !messageRow.editing
                Layout.fillWidth: true
                // Only the controls overhang the reading column, not the effort text.
                readonly property real toolOverhang: messageRow.fromUser || execution.active ? 0 : Math.min(6, messageColumn.x)
                Layout.leftMargin: -toolOverhang
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceSmall : 0
                columnSpacing: Theme.spaceTiny
                rowSpacing: Theme.spaceTiny
                // A narrow reply owns its tools, not the execution log.
                // While streaming the only action is Copy, so it can sit
                // beside the effort receipt without reserving a third row.
                readonly property bool sideReply: messageList.sideContext && messageRow.entry.role === "assistant"
                readonly property bool sideLive: sideReply && execution.active
                readonly property bool beside: execution.visible && !execution.active && !execution.expanded
                    && execution.implicitWidth + columnSpacing + actions.implicitWidth <= messageColumn.width
                readonly property bool toolsFirst: sideLive || (sideReply && execution.expanded)
                readonly property bool alignTools: sideReply && !beside
                columns: sideLive || beside ? 2 : 1
                // Show the posted request, not the setting for the next message.
                // A live receipt belongs to just one run in this conversation.
                Label {
                    objectName: "answerEffort"
                    Layout.leftMargin: footer.toolOverhang
                    Layout.row: 0
                    Layout.column: 0
                    Layout.columnSpan: footer.sideLive ? 1 : footer.columns
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    visible: !messageRow.editing && !execution.steerPhase && text.length > 0
                    textFormat: Text.PlainText
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                    wrapMode: Text.Wrap
                    text: {
                        const entry = messageRow.entry
                        if (entry.role !== "assistant" || entry.edited || entry.inherited) return ""
                        const room = messageColumn.width - (footer.sideLive ? actions.implicitWidth + footer.columnSpacing : 0)
                        if (entry.status !== "running") return stats.effortText(entry.turnUsage?.effort, room, effortMetrics)
                        const run = messageList.liveRun
                        if (!run || run.id !== entry.runId) return ""
                        if (messageList.owner?.contextUsage?.judgingEffort) return qsTr("Choosing reasoning effort…")
                        return stats.effortText(run.effort, room, effortMetrics)
                    }
                }
                ExecutionView {
                    id: execution
                    columnWidth: messageColumn.width
                    Layout.row: footer.toolsFirst ? 2 : 1
                    Layout.column: 0
                    Layout.columnSpan: footer.sideLive ? 2 : 1
                    onCopyRequested: text => messageText.documentModel.copyText(text)
                    onFollowupRequested: text => messageList.reuseRequested(text)
                    viewport: messageList
                    // Old conversations predate hasExecution. Keep their
                    // logs accessible without opening each one to count it.
                    visible: !!runId && !messageRow.fromUser && backend !== null
                             && (active || messageRow.entry.turnUsage?.hasExecution !== false)
                    summary: messageRow.entry.turnUsage || ({})
                    hasReply: messageText.source.length > 0
                    Layout.fillWidth: !footer.beside
                    backend: messageList.backend
                    runId: messageRow.entry.runId || ""
                    active: messageRow.entry.status === "running"
                    steerPhase: active && runId === messageList.liveRun?.id ? messageList.steerPhase : ""
                    elapsed: active && runId === messageList.liveRun?.id ? messageList.elapsed : ""
                    quiet: active && runId === messageList.liveRun?.id ? messageList.quiet : ""
                    quietCutoff: active && runId === messageList.liveRun?.id ? messageList.quietCutoff : 0
                    usage: active ? messageList.owner?.contextUsage || ({}) : ({})
                    progress: active ? messageList.owner?.progress || [] : []
                    sessionId: messageList.sideContext ? messageList.owner?.id : backend?.activeProject?.sessionId
                    onOpened: {
                        if (messageRow.index === messageList.count - 1) messageList.scheduleFollow()
                    }
                }
                // Replies have discoverable tools at rest. Keep timestamps and
                // question actions contextual, without changing the row's size.
                RowLayout {
                    id: actions
                    visible: !footer.sideLive || !!messageRow.entry.text
                    readonly property bool clipped: Theme.clipsGlyph(actions, messageList)
                    Layout.row: footer.sideLive ? 0 : footer.toolsFirst || footer.beside ? 1 : 2
                    Layout.column: footer.sideLive || footer.beside ? 1 : 0
                    Layout.alignment: footer.sideLive ? Qt.AlignRight : Qt.AlignLeft
                    Layout.fillWidth: !footer.sideLive
                    layoutDirection: messageRow.fromUser ? Qt.RightToLeft : Qt.LeftToRight
                    spacing: 0
                    readonly property bool shown: messageHover.hovered || copyButton.activeFocus || quoteButton.activeFocus
                                                  || copyButton.hovered || quoteButton.hovered || copyTimer.running
                                                  || editButton.hovered || editButton.activeFocus
                                                  || regenerate.hovered || regenerate.activeFocus
                                                  || moreButton.hovered || moreButton.activeFocus
                                                  || (messageMenu.visible && messageMenu.messageId === messageRow.entry.id)
                                                  || resendTool.hovered || resendTool.activeFocus
                    readonly property bool reply: messageRow.entry.role === "assistant"
                    readonly property bool showTools: shown || reply
                    // Keep timing visible, and the full accounting one click
                    // away. Reserve the whole column for it, even in side chat.
                    ActionButton {
                        id: usageToggle
                        glyphSize: Theme.iconSize - 2
                        clipGlyph: actions.clipped
                        objectName: "usageToggle"
                        visible: stats.elapsed.length > 0
                        implicitHeight: Math.max(28, implicitContentHeight + 2 * Theme.spaceTiny)
                        chip: true
                        checkable: true
                        glyph: "clock"
                        text: stats.elapsed
                        font.pointSize: Theme.smallPointSize
                        hint: checked ? qsTr("Hide token usage") : qsTr("Show token usage")
                        Accessible.description: stats.text
                    }
                    // Keep the actions beside the bubble, even after an edit.
                    Label {
                        objectName: "messageEdited"
                        visible: !!messageRow.entry.edited
                        textFormat: Text.PlainText
                        Accessible.name: messageRow.savedUpdate ? updateReceipt.text : text
                        text: messageRow.savedUpdate && Math.ceil(updateReceipt.advanceWidth) <= Layout.maximumWidth
                              ? updateReceipt.text : qsTr("Edited")
                        color: Theme.quiet
                        font.pointSize: Theme.smallPointSize
                        Layout.leftMargin: 6
                        Layout.rightMargin: 6
                        Layout.maximumWidth: {
                            if (!messageRow.savedUpdate) return messageColumn.width / 3
                            // Keep the four hover targets in place. Prefer a complete
                            // "Edited" to half a translated receipt in a narrow chat.
                            const tools = copyButton.implicitWidth + editButton.implicitWidth
                                        + (resendTool.visible ? resendTool.implicitWidth : 0) + moreButton.implicitWidth
                                    + (followUps.visible ? followUps.implicitWidth : 0)
                            const time = postedTime.visible ? postedTime.implicitWidth
                                + postedTime.Layout.leftMargin + postedTime.Layout.rightMargin : 0
                            return Math.max(0, messageColumn.width - footer.Layout.rightMargin
                                - Layout.leftMargin - Layout.rightMargin - tools - time)
                        }
                        elide: Text.ElideRight
                    }
                    Item { Layout.fillWidth: true; visible: footer.alignTools && !footer.sideLive }
                    MessageTool {
                        id: copyButton
                        objectName: "copyMessage:" + messageRow.entry.id
                        visible: !actions.reply || !!messageRow.entry.text
                        clipGlyph: actions.clipped
                        glyph: copyTimer.running ? "check" : "copy"
                        glyphColor: copyTimer.running ? Theme.resultInk : commandInk
                        hint: copyTimer.running ? qsTr("Copied") : qsTr("Copy")
                        opacity: actions.showTools ? 1 : 0
                        onClicked: { messageText.copyMessage(); copyTimer.restart() }
                        Timer { id: copyTimer; interval: 1500 }
                    }
                    MessageTool {
                        id: editButton
                        clipGlyph: actions.clipped
                        objectName: "editMessage:" + messageRow.entry.id
                        visible: !!messageRow.entry.id && !messageRow.entry.inherited && !messageRow.entry.goalId
                                 && (messageRow.entry.inputKind !== "steer" || messageRow.savedUpdate)
                                 && messageRow.entry.status !== "snapshot"
                                 && messageRow.entry.status !== "running" && messageRow.entry.status !== "pending"
                                 && messageRow.entry.status !== "sending" && messageRow.entry.status !== "save_pending"
                                 && messageList.canEdit && !messageList.editingId
                        glyph: "edit"
                        hint: messageRow.errorAnswer ? qsTr("Edit and resend") : qsTr("Edit message")
                        enabled: !messageRow.errorAnswer || messageRow.retryable
                        opacity: actions.showTools ? 1 : 0
                        onClicked: {
                            if (messageRow.errorAnswer) messageList.editQuestion(messageRow.entry)
                            else messageList.beginEdit(messageRow.entry)
                        }
                    }
                    MessageTool {
                        id: regenerate
                        objectName: "regenerateMessage:" + messageRow.entry.id
                        visible: !!messageRow.entry.replyQuestionId
                        enabled: messageRow.retryable
                        glyph: "refresh"
                        glyphColor: messageRow.errorAnswer ? Theme.activityInk : commandInk
                        clipGlyph: actions.clipped
                        hint: qsTr("Regenerate answer")
                        onClicked: messageList.backend.regenerateAnswer(messageRow.entry.id, messageList.sideContext)
                    }
                    MessageTool {
                        id: resendTool
                        clipGlyph: actions.clipped
                        objectName: "sendFromHere:" + messageRow.entry.id
                        visible: messageList.resendable(messageRow.entry)
                        enabled: messageList.canChangeAnswer && !messageList.editingId
                        glyph: "reuse"
                        hint: qsTr("Send from here")
                        opacity: parent.shown ? 1 : 0
                        onClicked: messageList.editQuestion(messageRow.entry)
                    }
                    MessageTool {
                        id: quoteButton
                        clipGlyph: actions.clipped
                        visible: messageList.allowQuote && !messageRow.fromUser && messageRow.entry.status !== "running"
                        glyph: "quote"
                        hint: qsTr("Quote in the main conversation draft")
                        opacity: actions.showTools ? 1 : 0
                        onClicked: messageList.quoteRequested(messageRow.entry.id)
                    }
                    ActionButton {
                        id: followUps
                        objectName: "resumePassage:" + messageRow.entry.id
                        visible: messageText.canFollowUp && (!!messageRow.entry.followUpCount || !!messageRow.entry.hasFollowUpDraft)
                        glyph: "comment"
                        glyphSize: Theme.iconSize - 2
                        glyphColor: messageRow.entry.hasFollowUpDraft ? Theme.draftInk : Theme.activityInk
                        clipGlyph: actions.clipped
                        text: messageRow.entry.followUpCount ? String(messageRow.entry.followUpCount) : ""
                        hint: (text ? qsTr("Follow-ups: %1").arg(text) : qsTr("Follow-ups"))
                              + (messageRow.entry.hasFollowUpDraft ? " · " + qsTranslate("ConversationPicker", "Draft") : "")
                        font.pointSize: Theme.smallPointSize
                        implicitHeight: Theme.iconFaceSize + Theme.spaceTiny
                        onClicked: messageList.passageRequested({messageId: messageRow.entry.id,
                                                               version: messageRow.entry.replyVersion || 1}, followUps)
                    }
                    MessageTool {
                        id: moreButton
                        clipGlyph: actions.clipped
                        objectName: "messageActions:" + messageRow.entry.id
                        glyph: "more"
                        hint: qsTr("Message actions")
                        visible: !!messageList.backend && !!messageRow.entry.id && !messageList.editingId
                                 && messageRow.entry.text.trim().length > 0
                                 && (messageRow.fromUser ? messageRow.entry.status === "saved"
                                    : messageRow.entry.role === "assistant" &&
                                      (messageRow.entry.status === "succeeded" || messageRow.entry.status === "partial"))
                        opacity: actions.showTools ? 1 : 0
                        onClicked: messageMenu.showFor(moreButton, messageRow)
                    }
                    Label {
                        id: postedTime
                        textFormat: Text.PlainText
                        opacity: parent.shown ? 1 : 0
                        // A timestamp is part of the row's measured width. Hiding it
                        // based on "beside" can alternate single/double rows forever
                        // while the splitter crosses that exact width.
                        visible: !footer.sideLive && (messageColumn.width >= 360
                            || (!footer.sideReply && !messageRow.entry.edited && !usageToggle.visible))
                        elide: Text.ElideRight
                        text: new Date(messageRow.entry.createdAt).toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                        color: Theme.quiet
                        font.pointSize: Theme.smallPointSize
                        Layout.leftMargin: 6
                        Layout.rightMargin: 6
                    }
                    Item { Layout.fillWidth: true; visible: !footer.alignTools }
                }
            }
            // Keep legacy brief replies readable without treating them as answers.
            Loader {
                id: brief
                readonly property string reply: messageRow.entry.inputKind === "steer"
                    ? messageRow.entry.steerReply || "" : ""
                active: !messageRow.editing && reply.length > 0
                visible: active
                Layout.fillWidth: true
                sourceComponent: Label {
                    objectName: "steerReply:" + messageRow.entry.id
                    text: brief.reply
                    textFormat: Text.PlainText
                    color: Theme.prose
                    wrapMode: Text.Wrap
                    font.pointSize: Theme.bodyPointSize
                }
            }
            TurnUsageLabel {
                id: stats
                objectName: "turnUsage"
                visible: !messageRow.editing && usageToggle.checked && text.length > 0
                Layout.fillWidth: true
                lineWidth: messageColumn.width
                compact: messageList.compact
                usage: messageRow.fromUser || messageRow.entry.status === "running"
                       ? null : messageRow.entry.turnUsage || null
            }
        }
    }
}
