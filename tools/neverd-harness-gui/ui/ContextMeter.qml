import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ToolButton {
    id: meter
    property var usage: ({})
    property var sessionBackend: null
    property bool sideContext: false
    readonly property string receiptKey: (sessionBackend?.activeId || "") + "/"
        + (sideContext ? sessionBackend?.sideChat?.id || "" : sessionBackend?.activeProject?.sessionId || "")
    property var alerts: ({})
    readonly property double threshold: alerts[receiptKey] || 0
    readonly property bool reached: threshold > 0 && !usage.sessionTotals?.unavailable
        && Number(usage.sessionTotals?.input || 0) + Number(usage.sessionTotals?.output || 0) >= threshold
    readonly property string warning: qsTr("Reported usage reached %1 tokens.").arg(number(threshold))
    onReceiptKeyChanged: { details.close(); costReport.close(); review.close(); transfer.close() }
    onReachedChanged: {
        ring.requestPaint()
        if (reached) budgetAlert.show(warning, 6000)
        else budgetAlert.hide()
    }
    ThemedToolTip { id: budgetAlert; delay: 0 }
    CostReport {
        id: costReport
        backend: meter.sessionBackend
        side: meter.sideContext
        threshold: meter.threshold
        onSetThreshold: amount => {
            const updated = Object.assign({}, meter.alerts)
            if (amount) updated[meter.receiptKey] = amount
            else delete updated[meter.receiptKey]
            meter.alerts = updated
        }
    }
    signal branchRequested(string id)
    signal sourceRequested(string id)
    signal quoteRequested(string text)
    property bool compact: false
    property bool pinned: false
    readonly property bool known: usage.tokens !== undefined
    readonly property real fraction: known && usage.trigger > 0 ? usage.tokens / usage.trigger : 0
    readonly property real remaining: Math.max(0, (usage.trigger || 0) - (usage.tokens || 0))
    function number(value) { return Number(value || 0).toLocaleString(Qt.locale(), 'f', 0) }
    function reported(heading, totals) {
        const lines = [heading]
        if (totals.input !== undefined)
            lines.push(qsTr("Reported: %1 in / %2 out").arg(number(totals.input)).arg(number(totals.output)))
        if (totals.unknown)
            lines.push(qsTr("Unknown usage: %1").arg(number(totals.unknown)))
        return lines.join("\n")
    }
    function compactNumber(value) {
        const v = Number(value || 0)
        // Thousands and millions of tokens, with the language's own marks.
        return v >= 1e6 ? qsTr("%1M").arg(Number(v / 1e6).toLocaleString(Qt.locale(), "f", 2))
             : v >= 1e3 ? qsTr("%1k").arg(Number(v / 1e3).toLocaleString(Qt.locale(), "f", 1))
             : Number(v).toLocaleString(Qt.locale(), "f", 0)
    }
    implicitWidth: 32
    implicitHeight: 32
    hoverEnabled: true
    padding: 5
    text: usage.compacting ? qsTr("Compacting context") : known ? qsTr("Context: %1 tokens, %2 left before compaction").arg(number(usage.tokens)).arg(number(remaining)) : qsTr("Context · Not measured yet")
    Accessible.name: text
    font.pointSize: Theme.smallPointSize
    palette.buttonText: Theme.secondary
    readonly property color progressInk: fraction >= 1 ? Theme.error
                                         : Theme.highContrast ? Theme.text : Theme.workbenchInk
    background: Rectangle {
        color: meter.pinned ? Theme.rowSelected : meter.hovered ? Theme.toolHover : "transparent"
        radius: Theme.toolRadius
        border.width: meter.visualFocus || (Theme.highContrast && meter.pinned) ? 1 : 0
        border.color: Theme.text
    }
    contentItem: Canvas {
        id: ring
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const radius = Math.max(0, Math.min(width, height) / 2 - 3)
            ctx.lineWidth = 2.5
            ctx.strokeStyle = meter.reached ? Theme.error : Theme.checkBoxBorder
            ctx.beginPath(); ctx.arc(width / 2, height / 2, radius, 0, Math.PI * 2); ctx.stroke()
            if (meter.known && meter.fraction > 0) {
                ctx.strokeStyle = meter.reached ? Theme.error : meter.progressInk
                ctx.lineCap = "round"
                ctx.beginPath(); ctx.arc(width / 2, height / 2, radius, -Math.PI / 2, -Math.PI / 2 + Math.min(1, meter.fraction) * Math.PI * 2); ctx.stroke()
            }
        }
        Connections { target: meter; function onUsageChanged() { ring.requestPaint() } }
        Connections { target: Theme; function onModeChanged() { ring.requestPaint() } }
    }
    onHoveredChanged: {
        if (hovered) { closeTimer.stop(); hoverTimer.restart() }
        else { hoverTimer.stop(); closeTimer.restart() }
    }
    onClicked: {
        hoverTimer.stop()
        pinned = !pinned
        if (pinned) details.open()
        else details.close()
    }
    Timer { id: hoverTimer; interval: 250; onTriggered: details.open() }
    Timer { id: closeTimer; interval: 180; onTriggered: { if (!meter.pinned && !meter.hovered && !popupHover.hovered) details.close() } }
    Popup {
        id: details
        // Follow the button as the composer moves. Mapping to the overlay
        // once reused the previous height when the next receipt was longer.
        parent: meter
        margins: Theme.spaceSmall
        padding: 12
        x: meter.mirrored ? 0 : meter.width - width
        y: -height - Theme.spaceSmall
        width: Math.min(Math.max(344, Math.ceil(Theme.baseMetrics.height * 19)),
                        Math.max(0, (Overlay.overlay?.width ?? 0) - 2 * margins))
        // Keep the meter reachable and let only the breakdown scroll.
        height: Math.min(implicitHeight, Math.floor((Overlay.overlay?.height ?? 0) * 0.75))
        focus: meter.pinned
        onAboutToShow: breakdown.scrollToStart()
        onClosed: meter.pinned = false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        background: Surface { glass: true }
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            HoverHandler { id: popupHover; onHoveredChanged: { if (!hovered) closeTimer.restart() } }
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: meter.usage.compacting ? qsTr("Compacting") : qsTr("Context")
                    font.weight: Font.DemiBold
                    color: Theme.emphasis
                }
                Label {
                    visible: meter.known
                    textFormat: Text.PlainText
                    text: meter.fraction > 0 && meter.fraction < 0.01 ? "<1%" : Math.round(meter.fraction * 100) + "%"
                    color: meter.progressInk
                    font.weight: Font.Medium
                }
            }
            Rectangle {
                visible: meter.known
                Layout.fillWidth: true; implicitHeight: 3; radius: 1.5; color: Theme.raised
                Rectangle {
                    anchors.left: parent.left
                    width: parent.width * Math.min(1, meter.fraction)
                    height: parent.height
                    radius: parent.radius
                    color: meter.progressInk
                }
            }
            Label {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: meter.known ? (meter.usage.estimated ? qsTr("%1 / %2 tokens · Estimated") : qsTr("%1 / %2 tokens")).arg(meter.compactNumber(meter.usage.tokens)).arg(meter.compactNumber(meter.usage.trigger)) : qsTr("Measured after the first request")
                color: Theme.secondary; font.pointSize: Theme.smallPointSize
            }
            ScrollPane {
                id: breakdown
                objectName: "usageDetailsScroll"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: stats.implicitHeight
                visible: stats.implicitHeight > 0
                contentWidth: availableWidth
                contentHeight: stats.implicitHeight
                bar.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                ColumnLayout {
                    id: stats
                    width: parent.width
                    spacing: Theme.spaceSmall
                    Detail {
                        visible: meter.reached
                        color: Theme.error
                        text: meter.warning
                    }
                    RunBudgetLabel { run: meter.usage.run || null; Layout.fillWidth: true }
                    component Detail: Label {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        color: Theme.quiet; font.pointSize: Theme.smallPointSize
                    }
                    Detail {
                        visible: !!meter.usage.imageTokenEstimate
                        text: qsTr("Images · About %1 tokens").arg(meter.number(meter.usage.imageTokenEstimate || 0))
                    }
                    Detail {
                        objectName: "sessionTotals"
                        readonly property var totals: meter.usage.sessionTotals
                        visible: !!totals
                        text: !totals ? "" : totals.unavailable ? qsTr("Session usage unavailable")
                            : meter.reported(qsTr("Session requests: %1 · For titles: %2")
                                .arg(meter.number(totals.requests)).arg(meter.number(totals.titles)), totals)
                    }
                    Detail {
                        visible: !!meter.usage.awaitingOutput
                        text: qsTranslate("ExecutionView", "Waiting for the model…")
                    }
                    Detail {
                        visible: !!meter.usage.compactionIntent || !!meter.usage.backgroundSummary
                        text: meter.usage.compactionIntent ? qsTranslate("ChatComposer", "We’ll ask after this reply. Use /compact again to cancel. Switching chats or closing the app clears the request.")
                            : meter.usage.backgroundSummary === "preparing" ? qsTranslate("ChatComposer", "Preparing a summary…")
                            : meter.usage.backgroundSummary === "ready" ? qsTranslate("ChatComposer", "Summary ready for this history.")
                            : qsTranslate("ChatComposer", "No summary prepared. The original history is unchanged.")
                    }
                    TurnUsageLabel {
                        Layout.fillWidth: true
                        phases: meter.usage.manualUsage || (meter.usage.backgroundUsage ? {background: meter.usage.backgroundUsage} : null)
                    }
                    Detail {
                        objectName: "sessionPreviewTotals"
                        readonly property var totals: meter.usage.previewTotals
                        visible: !!totals
                        text: {
                            if (!totals) return ""
                            if (totals.unavailable) return qsTr("Background usage unavailable")
                            return meter.reported(qsTr("Session summaries · Used: %1 · Unused: %2 · Cancelled: %3 · Failed: %4 · Pending: %5")
                                .arg(totals.used).arg(totals.unused).arg(totals.cancelled).arg(totals.failed).arg(totals.pending), totals)
                        }
                    }
                    Detail {
                        visible: !!meter.usage.textOnlyHistory
                        text: qsTr("Text only in this chat: earlier replies lack native reasoning data. Start a new conversation for a clean history.")
                    }
                    Detail {
                        visible: !!meter.usage.estimatedInput
                        text: qsTr("Input: %1 estimated / %2 measured").arg(meter.number(meter.usage.estimatedInput)).arg(meter.number(meter.usage.input))
                    }
                    Detail {
                        visible: !!meter.usage.beforeCache && !!meter.usage.afterCache
                        text: qsTr("Cache hit / miss: %1 / %2 → %3 / %4")
                            .arg(meter.number(meter.usage.beforeCache?.hit)).arg(meter.number(meter.usage.beforeCache?.miss))
                            .arg(meter.number(meter.usage.afterCache?.hit)).arg(meter.number(meter.usage.afterCache?.miss))
                    }
                    Detail {
                        visible: meter.usage.reasoningTokens !== undefined || meter.usage.output > 0
                        text: meter.usage.reasoningTokens === undefined
                              ? qsTr("Reasoning tokens: %1").arg("—")
                              : qsTr("Reasoning tokens: %1").arg(meter.number(meter.usage.reasoningTokens))
                                + " · " + qsTr("Other output: %1").arg(meter.number(meter.usage.otherOutputTokens))
                    }
                    Detail {
                        visible: meter.usage.summaryInput !== undefined
                        text: qsTr("Summary: %1 in / %2 out").arg(meter.number(meter.usage.summaryInput)).arg(meter.number(meter.usage.summaryOutput))
                    }
                    Detail {
                        visible: (meter.usage.compactions || 0) > 0
                        text: qsTr("Compactions: %1").arg(meter.usage.compactions || 0)
                              + " · " + meter.number(meter.usage.before) + " → ≈" + meter.number(meter.usage.after)
                    }
                    Detail {
                        visible: (meter.usage.compactions || 0) > 0
                        text: qsTr("Kept: %1 turns, %2 earlier requests").arg(meter.usage.retainedTurns || 0).arg(meter.usage.preservedRequests || 0)
                    }
                    Detail {
                        visible: !!meter.usage.checkpointPreview
                        text: meter.usage.checkpointPreview || ""
                        maximumLineCount: 3
                        elide: Text.ElideRight
                    }
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                visible: !!meter.sessionBackend
                spacing: 0
                Rectangle {
                    Layout.fillWidth: true
                    Layout.bottomMargin: Theme.spaceTiny
                    implicitHeight: 1
                    color: Theme.sectionLine
                }
                ActionButton {
                    objectName: "resumeWork"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    glyph: "clock"
                    text: qsTr("Continue work")
                    visible: nextContext.visible
                    enabled: nextContext.enabled
                    onClicked: review.showContext(true)
                }
                ActionButton {
                    id: nextContext
                    objectName: "reviewNextContext"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    glyph: "link"
                    glyphColor: Theme.highContrast ? Theme.text : Theme.workbenchInk
                    text: qsTr("Next message context")
                    visible: !!meter.sessionBackend && typeof meter.sessionBackend.previewNextContext === "function"
                    enabled: !(meter.sideContext ? meter.sessionBackend?.sideChat?.running : meter.sessionBackend?.running)
                    onClicked: review.showContext(false)
                }
                ActionButton {
                    objectName: "reviewCosts"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    glyph: "dashboard"
                    glyphColor: Theme.highContrast ? Theme.text : Theme.resultInk
                    text: qsTr("Session costs and alerts")
                    visible: typeof meter.sessionBackend?.usageReport === "function"
                    onClicked: {
                        details.close()
                        costReport.inspect()
                    }
                }
                ActionButton {
                    objectName: "previewPublicDraft"
                    visible: !!meter.usage.textOnlyHistory && typeof meter.sessionBackend?.previewPublicDraft === "function"
                    enabled: !(meter.sideContext ? meter.sessionBackend?.sideChat?.running : meter.sessionBackend?.running)
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    glyph: "quote"
                    glyphColor: Theme.highContrast ? Theme.text : Theme.workbenchInk
                    text: qsTr("Quote in a new chat")
                    onClicked: {
                        transfer.snapshot = meter.sessionBackend.previewPublicDraft(meter.sideContext)
                        details.close()
                        transfer.open()
                    }
                }
                ActionButton {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    visible: !!meter.usage.textOnlyHistory && !!meter.sessionBackend
                    text: qsTranslate("ProjectSidebar", "New conversation")
                    glyph: "plus"
                    glyphColor: Theme.highContrast ? Theme.text : Theme.activityInk
                    onClicked: {
                        details.close()
                        meter.sessionBackend.createSession(meter.sessionBackend.activeId)
                    }
                }
            }
        }
    }
    SheetDialog {
        id: transfer
        property var snapshot: ({})
        property var ids: []
        property bool stale: false
        readonly property var chosen: (snapshot.choices || []).filter(m => ids.includes(m.id))
        parent: Overlay.overlay
        moveHandle: transferTitle
        width: Math.min(540, parent ? parent.width - 32 : 540)
        height: Math.min(implicitHeight, (parent?.height ?? 600) - Theme.spaceLarge)
        modal: true
        focus: true
        padding: Theme.dialogPadding
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        onClosed: { ids = []; snapshot = ({}); stale = false }
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            SheetHeading {
                id: transferTitle
                Layout.bottomMargin: Theme.spaceTiny
                glyph: "quote"
                ink: Theme.workbenchInk
                padding: 0
                Layout.fillWidth: true
                text: qsTr("Quote in a new chat")
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Theme.secondary
                text: qsTr("Only selected text goes into an unsent draft. No attachments, reasoning, actions or permissions are copied.")
            }
            ScrollList {
                id: choices
                Layout.fillWidth: true
                Layout.fillHeight: true
                // Show up to six whole rows. Size for the transcript, not
                // the checked subset, so a click never moves the next target.
                Layout.preferredHeight: Math.min(contentHeight, 6 * Theme.navigationHeight + 5 * spacing)
                Layout.topMargin: Theme.spaceTiny
                spacing: Theme.spaceTiny / 2
                clip: true
                bar.policy: contentHeight > height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                readonly property string you: qsTranslate("ChatTranscript", "You")
                readonly property string answer: qsTranslate("TurnUsageLabel", "Answer")
                FontMetrics { id: speaker; font: Theme.baseFont }
                readonly property real speakerWidth: Math.ceil(Math.max(speaker.advanceWidth(you), speaker.advanceWidth(answer)))
                model: transfer.snapshot.choices || []
                delegate: CheckField {
                    id: choice
                    required property var modelData
                    required property int index
                    objectName: "publicText" + index
                    width: choices.width - choices.bar.width
                    transform: choices.rowInset
                    height: Theme.navigationHeight
                    horizontalPadding: Theme.spaceSmall
                    hoverEnabled: true
                    onActiveFocusChanged: if (activeFocus) choices.positionViewAtIndex(index, ListView.Contain)
                    // Strip only the quote prefix added to each line by the
                    // draft service. The preview below keeps the exact text.
                    readonly property string author: modelData.role === "user" ? choices.you : choices.answer
                    readonly property string excerpt: modelData.quote.slice(0, 120).replace(/^> /gm, "").replace(/\s+/g, " ").trim()
                                                     + (modelData.quote.length > 120 ? "…" : "")
                    text: author + " · " + excerpt
                    contentItem: RowLayout {
                        spacing: Theme.spaceSmall
                        Item { Layout.preferredWidth: choice.indicator.width }
                        Label {
                            Layout.preferredWidth: choices.speakerWidth
                            textFormat: Text.PlainText
                            text: choice.author
                            color: choice.checked && Theme.highContrast ? Theme.rowSelectedText : Theme.secondary
                        }
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            textFormat: Text.PlainText
                            text: choice.excerpt
                            elide: Text.ElideRight
                            color: choice.checked ? Theme.rowSelectedText : Theme.text
                        }
                    }
                    background: Rectangle {
                        color: choice.checked ? Theme.rowSelected : choice.hovered ? Theme.hover : "transparent"
                        radius: Theme.iconFaceRadius
                    }
                    checked: transfer.ids.includes(modelData.id)
                    onToggled: transfer.ids = checked ? transfer.ids.concat([modelData.id])
                                : transfer.ids.filter(id => id !== modelData.id)
                }
            }
            Label {
                id: previewTitle
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: transfer.stale || !choices.count ? Theme.error : Theme.secondary
                text: transfer.stale || !choices.count ? qsTr("No draft created. Reopen the preview when the chat is idle.")
                    : qsTr("Draft preview · %1 messages omitted").arg(transfer.snapshot.total - transfer.chosen.length)
            }
            ScrollPane {
                id: preview
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: 5 * Theme.navigationHeight
                Layout.bottomMargin: Theme.spaceSmall
                contentWidth: availableWidth
                bar.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: Theme.fieldPaper
                    border.color: Theme.fieldLine
                    border.width: Theme.highContrast ? 1 : 0
                }
                TextArea {
                    id: draftPreview
                    objectName: "publicDraftPreview"
                    Accessible.name: previewTitle.text
                    // The viewport sets the wrap width. Measuring the placeholder
                    // back into that width causes a loop on first open.
                    implicitWidth: 0
                    placeholderText: choices.count && !transfer.stale
                        ? qsTr("Select messages above to preview the draft.") : ""
                    placeholderTextColor: Theme.secondary
                    activeFocusOnTab: text.length > 0
                    readOnly: true
                    ContextMenu.menu: EditMenu { editor: draftPreview }
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.Wrap
                    color: Theme.text
                    background: null
                    padding: Theme.spaceSmall
                    selectByMouse: true
                    selectionColor: Theme.selection
                    selectedTextColor: Theme.selectionText
                    onTextChanged: preview.scrollToStart()
                    text: transfer.chosen.map(m => m.quote).join("\n\n")
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                ActionButton {
                    text: qsTranslate("Main", "Cancel")
                    onClicked: transfer.close()
                }
                ActionButton {
                    objectName: "confirmPublicDraft"
                    primary: true
                    enabled: transfer.chosen.length > 0 && !transfer.stale
                    text: qsTr("Create draft")
                    onClicked: {
                        const selection = {revision: transfer.snapshot.revision, ids: transfer.ids}
                        if (meter.sessionBackend.createPublicDraft(meter.sideContext, selection))
                            transfer.close()
                        else transfer.stale = true
                    }
                }
            }
        }
    }
    SheetDialog {
        id: review
        property var snapshot: ({})
        property var selected: null
        property bool resumeMode: false
        property var plan: ({})
        function showContext(resume) {
            const snapshot = meter.sessionBackend.previewNextContext(meter.sideContext)
            if (!snapshot?.entries) return
            details.close()
            resumeMode = resume
            plan = resume && typeof meter.sessionBackend.researchPlan === "function"
                ? meter.sessionBackend.researchPlan(meter.sideContext) : {}
            review.snapshot = snapshot
            open()
        }
        function resumeText() {
            const work = snapshot.resume || {}
            const queue = work.pending || []
            const lines = [qsTr("Verified outputs: %1 · Review originals: %2 · Removable pins: %3")
                .arg(work.verified || 0).arg(work.needsOriginal || 0).arg(work.protectedCount || 0)]
            const goal = !meter.sideContext && meter.sessionBackend?.goal
            if (goal?.objective && goal.status !== "completed") {
                lines.push(qsTranslate("ChatTranscript", "Goal") + ": " + goal.objective)
                if (goal.nextStep) lines.push(qsTranslate("GoalEditor", "Next step: %1").arg(goal.nextStep))
            }
            if (work.review) lines.push(qsTranslate("ProjectSidebar", "Approval request pending"))
            if (work.draft) lines.push(qsTranslate("ConversationPicker", "Draft"))
            if (queue.length)
                lines.push((work.paused ? qsTranslate("InputQueue", "Queued: %1 · Paused")
                                       : qsTranslate("InputQueue", "Queued: %1")).arg(queue.length))
            for (const text of queue) lines.push("• " + text)
            const states = {pending: qsTranslate("ResearchView", "Not started"),
                in_progress: qsTranslate("ResearchView", "In progress"),
                blocked: qsTranslate("ResearchView", "Blocked")}
            for (const step of plan.steps || [])
                if (states[step.status]) lines.push(states[step.status] + ": " + step.title)
            if (plan.questions?.length) lines.push(qsTranslate("ResearchView", "Open questions"))
            for (const question of plan.questions || []) lines.push("• " + question)
            lines.push(qsTr("Context timeline · Sending does not prove recall."))
            return lines.join("\n")
        }
        function history(number, attempts) {
            const lines = []
            let answer = 0
            for (let i = 0; i < attempts.length; ++i) {
                const post = attempts[i]
                const sources = [review.ranges(post.ranges)]
                if (post.summary) sources.push(qsTr("Summary"))
                if (post.unlinked) sources.push(qsTr("Source unknown"))
                const label = sources.filter(Boolean).join(" + ") || "—"
                if (post.before !== undefined)
                    lines.push(qsTr("Sent to summarizer: %1").arg(post.segment ? qsTr("Partial request") : label))
                else
                    lines.push(qsTr("Sent for #%1 · Attempt %2: %3").arg(number).arg(++answer).arg(label))
                for (const cut of post.omissions) {
                    const reason = cut.reason === "capacity" ? qsTr("Context limit")
                        : cut.reason === "summary" ? qsTr("Reply omitted · review the original")
                        : cut.reason === "continuation" ? qsTr("Continuation") : qsTr("Partial request")
                    lines.push("#" + cut.number + " · " + reason + (cut.omittedCharacters
                        ? " · " + qsTr("%1 characters omitted").arg(meter.number(cut.omittedCharacters)) : ""))
                }
            }
            return lines.join("\n")
        }
        function quote() {
            if (!selected?.branchable) return
            const owner = meter.sideContext ? meter.sessionBackend?.sideChat : meter.sessionBackend
            const messages = owner?.messages || []
            const original = messages.find(m => m.id === selected.id)
                || (meter.sideContext && owner?.inheritedMessages?.find(m => m.id === selected.id))
            if (!original?.text || original.role !== selected.role || owner.running) return
            // A single user-editable block quote; never replay context,
            // attachments, tool records, or a leading slash command.
            const text = "> " + original.text.replace(/\n/g, "\n> ")
            close()
            meter.quoteRequested(text)
        }
        function ranges(items) {
            return items.map(r => "#" + r.first + (r.first === r.last ? "" : "–" + r.last)).join(", ")
        }
        readonly property var diagnostics: {
            const rows = {}
            for (const d of snapshot.recoveries || []) {
                const lines = []
                if (d.answerRetriesLeft !== undefined || d.summaryRetriesLeft !== undefined || d.continuationsLeft !== undefined)
                    lines.push(qsTr("Retries left (answer / summary / continuation): %1 / %2 / %3")
                        .arg(d.answerRetriesLeft ?? "—").arg(d.summaryRetriesLeft ?? "—").arg(d.continuationsLeft ?? "—"))
                if (d.serverWaitMs || d.retryWaitMs)
                    lines.push(qsTr("Server delay: %1 ms · Waited: %2 ms").arg(d.serverWaitMs ?? "—").arg(d.retryWaitMs ?? "—"))
                if (d.summaryCorrections)
                    lines.push(qsTr("Summary corrections: %1").arg(d.summaryCorrections))
                if (d.copySpaces)
                    lines.push(qsTr("Spaces restored from the source: %1").arg(d.copySpaces))
                if (d.keptHistory)
                    lines.push(qsTr("Kept history without a new summary"))
                if (d.previewMismatch)
                    lines.push(qsTr("Prepared summary no longer fits"))
                if (d.summaryRetired)
                    lines.push(qsTr("Edit invalidated the summary"))
                rows[d.number] = lines.join("\n")
            }
            return rows
        }
        readonly property string branchId: selected ? (selected.branchable ? selected.id : "") : (snapshot.branchId || "")
        parent: Overlay.overlay
        moveHandle: reviewTitle
        width: Math.min(490, parent ? parent.width - 32 : 490)
        modal: true
        focus: true
        padding: Theme.dialogPadding
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        height: Math.min(implicitHeight, parent ? parent.height - 24 : implicitHeight)
        onClosed: { selected = null; snapshot = ({}); plan = ({}); resumeMode = false }
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            component Info: Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Theme.secondary
            }
            SheetHeading {
                id: reviewTitle
                glyph: "link"
                ink: Theme.workbenchInk
                padding: 0
                Layout.fillWidth: true
                text: review.resumeMode ? qsTr("Continue work") : qsTr("Next message context")
            }
            Info {
                objectName: "contextBoundary"
                text: !review.snapshot.summary ? qsTr("No summary")
                    : review.snapshot.through ? qsTr("Summary through message %1").arg(review.snapshot.through)
                    : qsTr("Summary range unknown")
            }
            Info {
                text: qsTr("Kept: %1 turns, %2 earlier requests").arg(review.snapshot.turns || 0).arg(review.snapshot.requests || 0)
            }
            ScrollList {
                id: edits
                objectName: "contextSources"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, review.parent ? review.parent.height * 0.38 : 240)
                visible: review.resumeMode || count > 0 || !!review.snapshot.origin?.kind
                clip: true
                spacing: Theme.spaceTiny
                bar.policy: contentHeight > height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                model: review.snapshot.sources || review.snapshot.entries || []
                header: Label {
                    objectName: "contextOrigin"
                    width: edits.width - edits.bar.width
                    transform: edits.rowInset
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: Theme.secondary
                    text: {
                        const origin = review.snapshot.origin
                        const ranges = review.snapshot.retainedRanges || []
                        const lines = []
                        if (origin?.kind)
                            lines.push(qsTr("Parent: %1 · Message: %2").arg(origin.sessionId || "/").arg(origin.messageId || "—"))
                        if (ranges.length)
                            lines.push(qsTr("Retained sources: %1").arg(review.ranges(ranges)))
                        const next = review.snapshot.projection
                        if (next?.tokens !== undefined) {
                            const warning = next.mayCompact ? " · " + qsTr("May be shortened") : ""
                            lines.push(qsTr("Next input estimate: %1 tokens").arg(meter.number(next.tokens)) + warning)
                        }
                        if (review.resumeMode)
                            lines.push(review.resumeText())
                        else if (review.snapshot.contextAttempts?.length)
                            lines.push(review.history(review.snapshot.lastAnswer, review.snapshot.contextAttempts))
                        return lines.join("\n")
                    }
                }
                delegate: ItemDelegate {
                    id: source
                    required property var modelData
                    objectName: "contextSource" + modelData.number
                    width: edits.width - edits.bar.width
                    transform: edits.rowInset
                    padding: Theme.spaceSmall
                    enabled: !!modelData.id
                    highlighted: enabled && review.selected?.id === modelData.id
                    readonly property string kind: ({
                        edit: qsTr("Active edit"), request: qsTr("Earlier request"),
                        full: qsTr("Saved text"), excerpt: qsTr("Partial request"),
                        range: qsTr("In summary range"), unknown: qsTr("Source unknown")
                    })[modelData.kind] || qsTr("Transcript only")
                    readonly property string author: !modelData.role ? "" : modelData.role === "user"
                        ? qsTranslate("ChatTranscript", "You") : qsTranslate("TurnUsageLabel", "Answer")
                    readonly property string recovery: review.diagnostics[modelData.number] || ""
                    readonly property string caption: ["#" + modelData.number, author, kind,
                        modelData.protectedText ? qsTranslate("CompactSelection", "Protected") : "",
                        modelData.edited ? qsTr("Replaces previous version") : ""].filter(Boolean).join(" · ")
                    readonly property string detail: (recovery ? recovery + "\n" : "") + modelData.excerpt
                    readonly property string events: {
                        if (!review.resumeMode) return ""
                        const status = ({verified: qsTranslate("ChatTranscript", "Output constraints verified"),
                            unverified: qsTranslate("ChatTranscript", "Generated · not verified"),
                            incomplete: qsTranslate("ChatTranscript", "Not completed")})[modelData.delivery]
                        return [review.history(modelData.number, modelData.timeline || []), status].filter(Boolean).join("\n")
                    }
                    text: [caption, detail, events].filter(Boolean).join("\n")
                    contentItem: Column {
                        spacing: Theme.spaceTiny
                        Label {
                            width: parent.width
                            text: source.caption
                            textFormat: Text.PlainText
                            color: source.highlighted ? Theme.rowSelectedText : Theme.secondary
                            font.pointSize: Theme.smallPointSize
                            wrapMode: Text.Wrap
                        }
                        Label {
                            width: parent.width
                            text: source.detail
                            textFormat: Text.PlainText
                            color: source.highlighted ? Theme.rowSelectedText : Theme.text
                            wrapMode: Text.Wrap
                            maximumLineCount: source.recovery ? 11 : 3
                            elide: Text.ElideRight
                        }
                        Label {
                            width: parent.width
                            visible: !!source.events
                            text: source.events
                            textFormat: Text.PlainText
                            color: source.highlighted ? Theme.rowSelectedText : Theme.secondary
                            font.pointSize: Theme.smallPointSize
                            wrapMode: Text.Wrap
                        }
                    }
                    background: Rectangle {
                        radius: Theme.toolRadius
                        color: source.highlighted ? Theme.rowSelected : source.hovered ? Theme.toolHover : "transparent"
                        border.width: source.visualFocus ? 1 : 0
                        border.color: Theme.quietFocus
                    }
                    onClicked: review.selected = modelData
                }
            }
            Info {
                objectName: "lastChatStop"
                visible: !!review.snapshot.stopReason
                readonly property string why: ({
                    stream: qsTr("Stream interrupted"),
                    timeout: qsTr("Timed out"),
                    no_answer: qsTr("No visible answer"),
                    context_limit: qsTr("Context limit"),
                    output_limit: qsTr("Output limit"),
                    partial: qsTranslate("ChatTranscript", "Partially completed"),
                    cancelled: qsTranslate("ChatTranscript", "Stopped")
                })[review.snapshot.stopReason] || qsTranslate("ChatTranscript", "Not completed")
                text: qsTr("Last stop: %1").arg(why)
                    + (review.snapshot.manualRetry ? "\n" + qsTr("Send a message to continue.") : "")
            }
            GridLayout {
                Layout.alignment: Qt.AlignRight
                readonly property real actionWidth: Math.max(closeReview.implicitWidth, branch.implicitWidth,
                    locate.implicitWidth, quote.implicitWidth)
                readonly property real fullWidth: closeReview.implicitWidth + locate.implicitWidth
                    + quote.implicitWidth + branch.implicitWidth + 3 * columnSpacing
                columns: fullWidth <= review.availableWidth ? 4
                       : actionWidth * 2 + columnSpacing <= review.availableWidth ? 2 : 1
                ActionButton {
                    id: locate
                    glyph: "go_to"
                    glyphColor: Theme.highContrast ? Theme.text : Theme.activityInk
                    objectName: "locateContextSource"
                    Layout.alignment: Qt.AlignRight
                    visible: !!review.selected
                    text: qsTr("Show message")
                    onClicked: {
                        const messageId = review.selected.id
                        review.close()
                        meter.sourceRequested(messageId)
                    }
                }
                ActionButton {
                    id: quote
                    glyph: "quote"
                    glyphColor: Theme.highContrast ? Theme.text : Theme.workbenchInk
                    objectName: "quoteContextSource"
                    Layout.alignment: Qt.AlignRight
                    visible: !!review.selected?.branchable
                    text: qsTr("Quote in draft")
                    onClicked: review.quote()
                }
                ActionButton {
                    id: branch
                    glyph: "graph"
                    glyphColor: Theme.highContrast ? Theme.text : Theme.resultInk
                    objectName: "previewContextBranch"
                    visible: !!review.branchId
                    text: review.snapshot.sources ? qsTr("Try in a copy") : qsTr("Preview branch")
                    onClicked: {
                        const messageId = review.branchId
                        review.close()
                        meter.branchRequested(messageId)
                    }
                }
                ActionButton {
                    id: closeReview
                    Layout.alignment: Qt.AlignRight
                    text: qsTranslate("WindowControl", "Close")
                    onClicked: review.close()
                }
            }
        }
    }
}
