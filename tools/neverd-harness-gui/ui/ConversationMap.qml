import QtQuick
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
    maximumRows: Math.max(1, Math.min(9, Math.floor((parent.height - 2 * Theme.controlHeight) / results.rowHeight)))
    results.rowHeight: Theme.navigationHeight
    filterName: "conversationMapSearch"
    listName: "conversationMapRows"
    placeholder: qsTranslate("ChatTranscript", "Conversation map")
    emptyMessage: qsTranslate("WorkspaceSettings", "No matches")
    titleRole: "title"
    detailRole: "detail"
    glyphFor: item => item.glyph
    inkFor: glyph => glyph === "link" ? Theme.workbenchInk : Theme.workspaceInk(glyph)
    property var entries: []
    property int current: -1
    matches: !query ? entries : entries.filter(item => words.every(word => item.folded.includes(word)))
    checkedIndex: query ? -1 : current

    function browse() {
        transcript.stopReadingMotion()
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
    onClosed: entries = []
    onChosen: item => {
        if (item.question) transcript.jumpToPrompt(item.question)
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
