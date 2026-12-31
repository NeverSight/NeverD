import QtQuick
import QtQuick.Layouts
import NeverD.Harness

// Snapshot the conversation's own headings and links on demand. Neither
// filtering nor choosing a destination ever edits or submits a draft.
SearchPicker {
    id: picker
    required property var transcript
    parent: transcript
    x: (parent.width - width) / 2
    y: parent.height - height - Theme.spaceSmall
    width: Math.min(560, parent.width - 2 * Theme.spaceSmall)
    readonly property real scopeHeight: hasPeers ? Theme.navigationHeight + Theme.spaceTiny : 0
    maximumRows: Math.max(1, Math.min(9, Math.floor(
        (parent.height - 2 * Theme.controlHeight - scopeHeight) / results.rowHeight)))
    results.rowHeight: Theme.navigationHeight
    filterName: "conversationMapSearch"
    listName: "conversationMapRows"
    placeholder: across ? qsTranslate("ChatTranscript", "Related chats")
                        : qsTranslate("ChatTranscript", "Conversation map")
    emptyMessage: across && related && !related.length ? qsTranslate("ChatTranscript", "No other chats share these references")
                                              : qsTranslate("WorkspaceSettings", "No matches")
    titleRole: "title"
    detailRole: "detail"
    glyphFor: item => item.glyph
    inkFor: glyph => glyph === "link" ? Theme.workbenchInk : Theme.workspaceInk(glyph)
    property var entries: []
    property int current: -1
    // Load this project's other conversations only on an explicit scope
    // change. Keep a stable snapshot while typing or using the arrow keys.
    property bool hasPeers: false
    property bool across: false
    property var related: null
    readonly property var sourceRows: across ? (related || []) : entries
    matches: !query ? sourceRows : sourceRows.filter(item => words.every(word => item.folded.includes(word)))
    checkedIndex: query || across ? -1 : current
    filters: hasPeers ? scopes : null

    function setScope(other) {
        if (other && related === null) {
            const backend = transcript.backend
            const project = backend.activeId
            related = backend.relatedChats().map(hit => {
                const title = hit.title || qsTranslate("ProjectSidebar", "New conversation") + " " + hit.number
                const detail = hit.detail + (hit.count > 1 ? "  +" + (hit.count - 1) : "")
                return {glyph: "link", title, detail, folded: (title + " " + detail).toLowerCase(),
                        chat: hit.id, question: hit.question, project}
            })
        }
        across = other
        input.forceActiveFocus()
        highlightCurrent()
    }
    Shortcut {
        sequences: ["Tab", "Shift+Tab"]
        enabled: picker.hasPeers && picker.opened && picker.input.activeFocus && !picker.input.inputMethodComposing
        onActivated: picker.setScope(!picker.across)
    }
    Component {
        id: scopes
        RowLayout {
            spacing: Theme.spaceTiny
            Repeater {
                model: [qsTranslate("ChatTranscript", "Conversation map"), qsTranslate("ChatTranscript", "Related chats")]
                delegate: ActionButton {
                    required property int index
                    required property string modelData
                    objectName: index ? "mapRelatedChats" : "mapThisChat"
                    implicitHeight: Theme.navigationHeight
                    Layout.maximumWidth: (picker.availableWidth - Theme.spaceTiny) / 2
                    quiet: true
                    focusPolicy: Qt.NoFocus
                    font.pointSize: Theme.smallPointSize
                    checked: picker.across === (index === 1)
                    Accessible.selected: checked
                    text: modelData
                    hint: modelData + " · Tab"
                    onClicked: picker.setScope(index === 1)
                }
            }
            Item { Layout.fillWidth: true }
        }
    }

    function browse() {
        transcript.stopReadingMotion()
        const backend = transcript.backend
        hasPeers = (backend.projects?.find(p => p.id === backend.activeId)?.sessions?.length || 0) > 1
        const point = transcript.visibleLine()
        const rows = []
        let turn = 0, selected = -1, prompt = -1
        const plan = transcript.backend.researchPlan(false)
        const stepsByEvidence = new Map()
        for (const step of plan.steps || []) {
            for (const id of step.evidence_ids || []) {
                if (!stepsByEvidence.has(id)) stepsByEvidence.set(id, [])
                stepsByEvidence.get(id).push(step.title)
            }
        }
        function add(glyph, title, detail, data, related = "") {
            const line = title.trim().replace(/\s+/g, " ")
            const folded = (line + " " + detail + " " + related).toLowerCase()
            rows.push(Object.assign({glyph, title: line, detail, folded}, data))
        }
        const messages = transcript.messages
        for (let index = 0; index < messages.length; ++index) {
            const entry = messages[index]
            if (transcript.isPrompt(entry)) {
                if (entry.inputKind !== "steer") ++turn
                prompt = rows.length
                add(entry.inputKind === "steer" ? "reuse" : "comment", entry.text, "#" + turn, {question: entry.id})
            }
            if (entry.id === point?.id) selected = prompt
            const number = turn ? "#" + turn + " · " : ""
            for (const ref of entry.context || []) {
                if (ref.kind === "selection" && ref.passage)
                    add("quote", ref.text, number + qsTranslate("SelectionActions", "Quote"), {quote: ref})
                else if (ref.kind === "evidence")
                    add("link", ref.title, number + ref.evidenceId, {evidence: ref.evidenceId})
            }
            if (entry.role === "assistant" && entry.text && entry.status !== "running") {
                for (const part of transcript.navigationParts(index, entry)) {
                    if (entry.id === point?.id && part.position <= point.start) selected = rows.length
                    const target = {id: entry.id, source: entry.text, version: entry.replyVersion,
                                    start: part.position, end: part.end, link: part.link}
                    if (!part.link) {
                        add("outline", part.text, number + "H" + part.level, {target})
                        continue
                    }
                    // Link by recorded evidence ID, never by similar prose.
                    // Search all linked steps; keep the visible row short.
                    const id = part.link.slice("nd-evidence://".length)
                    const steps = stepsByEvidence.get(id) || []
                    const detail = qsTranslate("ResearchView", "Evidence · %1").arg(steps[0] || part.label || id)
                    add("link", part.text, number + detail, {target}, id + " " + steps.join(" "))
                }
            }
            if (entry.followUpCount || entry.hasFollowUpDraft) {
                const label = entry.followUpCount ? qsTranslate("ChatTranscript", "Follow-ups: %1").arg(entry.followUpCount)
                                                 : qsTranslate("ChatTranscript", "Follow-ups")
                const draft = entry.hasFollowUpDraft ? " · " + qsTranslate("ConversationPicker", "Draft") : ""
                add("chats", entry.followUpTitle || entry.text, number + label + draft,
                    {anchor: {messageId: entry.id, version: entry.replyVersion || 1}})
            }
        }
        for (const step of plan.steps || []) {
            const ids = step.evidence_ids || []
            if (!ids.length) add("outline", step.title, qsTranslate("ResearchView", "Research steps"), {research: true})
            for (const id of ids)
                add("link", step.title, qsTranslate("ResearchView", "Evidence · %1").arg(id), {evidence: id})
        }
        for (const question of plan.questions || [])
            add("outline", question, qsTranslate("ResearchView", "Open questions"), {research: true})
        entries = rows
        current = selected
        show()
    }
    onClosed: {
        entries = []
        across = false
        related = null
    }
    onChosen: item => {
        if (item.chat !== undefined) {
            // The original chat has an empty ID. Don't navigate a new
            // project or let a deferred jump follow another session switch.
            const backend = transcript.backend
            if (backend.activeId !== item.project || !backend.selectSession(item.project, item.chat)) return
            Qt.callLater(() => {
                if (backend.activeId === item.project && backend.activeProject.sessionId === item.chat)
                    transcript.jumpToPrompt(item.question)
            })
        } else if (item.question) transcript.jumpToPrompt(item.question)
        else if (item.target) {
            const target = item.target
            const row = transcript.messages.findIndex(entry => entry.id === target.id
                        && entry.replyVersion === target.version && entry.text === target.source)
            if (row < 0) return
            // A citation may occur in several replies or twice in one
            // reply. Preserve the chosen occurrence behind its evidence.
            transcript.rememberReading()
            transcript.moveToRow(row)
            transcript.destination = {row, point: {id: target.id, start: target.start, y: Theme.spaceMedium},
                                      source: target.source, version: target.version, end: target.end}
            if (target.link) transcript.backend.openTextLink(target.link)
        } else if (item.anchor) transcript.passageRequested(item.anchor, null)
        else if (item.evidence) transcript.backend.openEvidence(item.evidence)
        else if (item.research) transcript.researchRequested()
        else if (item.quote && !transcript.goToPassage(item.quote)) transcript.archivedQuoteRequested(item.quote)
    }
}
