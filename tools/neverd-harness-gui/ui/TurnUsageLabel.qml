import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

Label {
    id: footer
    property var usage: null
    property bool compact: false
    property var phases: usage?.phases || null
    property bool expanded: false
    readonly property bool disclosure: !!usage && !!phases
    onUsageChanged: expanded = false
    activeFocusOnTab: disclosure
    Accessible.role: disclosure ? Accessible.Button : Accessible.StaticText
    Accessible.onPressAction: if (disclosure) expanded = !expanded
    Keys.onSpacePressed: if (disclosure) expanded = !expanded
    Keys.onReturnPressed: if (disclosure) expanded = !expanded
    TapHandler { enabled: footer.disclosure; onTapped: footer.expanded = !footer.expanded }
    HoverHandler { enabled: footer.disclosure; cursorShape: Qt.PointingHandCursor }
    // The width one line may take: the container's, which this text does not
    // change. The label's own width follows its text until a layout has set
    // it, so the text cannot ask for that.
    property real lineWidth: 0
    visible: text.length > 0
    textFormat: Text.PlainText
    wrapMode: Text.Wrap
    color: activeFocus ? Theme.accent : Theme.quiet
    font.family: "JetBrains Mono NL"
    font.pointSize: Theme.smallPointSize
    FontMetrics { id: metrics; font: footer.font }

    function levelName(level) {
        switch (level) {
        case "default": return qsTr("Provider default")
        case "off":
        case "none": return qsTranslate("ModelSettings", "Off")
        case "low": return qsTranslate("ModelSettings", "Low")
        case "medium": return qsTranslate("ModelSettings", "Medium")
        case "high": return qsTranslate("ModelSettings", "High")
        case "xhigh": return qsTranslate("ModelSettings", "Extra high")
        case "max": return qsTranslate("ModelSettings", "Maximum")
        default: return ""
        }
    }
    function effortText(decision, room = 0, face = null) {
        const level = levelName(decision?.level)
        if (!level) return ""
        let reason
        switch (decision.reason) {
        case "manual": reason = qsTr("Manual selection"); break
        case "steer": reason = qsTr("Revising current draft"); break
        case "recovery": reason = qsTr("Reply recovery"); break
        case "short": reason = qsTr("Short opening message"); break
        case "direct": reason = qsTr("Direct text transformation"); break
        case "deep": reason = qsTr("Explicit request for deep reasoning"); break
        case "judge":
            reason = decision.level === "low" ? qsTr("Model assessment: mechanical task")
                   : decision.level === "high" ? qsTr("Model assessment: complex task")
                   : qsTr("Model assessment: routine reasoning")
            break
        case "fallback": reason = qsTr("No valid assessment; using local fallback"); break
        case "history": reason = qsTr("Historical task feedback"); break
        case "chat": reason = qsTr("Conversation or longer request"); break
        case "complex": reason = qsTr("Complex or multi-part question"); break
        case "context": reason = qsTr("Follow-up to complex or summarized context"); break
        case "analysis": reason = qsTr("Analysis or structured task"); break
        case "correction": reason = qsTr("Correction needed"); break
        case "read": reason = qsTr("Explicit project file read"); break
        case "tool": reason = qsTr("One tool result"); break
        case "tools": reason = qsTr("Multiple tool results"); break
        case "object_declined": reason = qsTr("Object addition declined"); break
        case "failure": reason = qsTr("Tool failure"); break
        default: return ""
        }
        const autoMode = decision.reason !== "manual" && decision.reason !== "recovery"
        if (decision.judgeModel) reason += " · " + qsTr("Advisor: %1").arg(decision.judgeModel)
        if (Number.isInteger(decision.reviewTokens) && decision.reviewTokens > 0)
            reason += " · " + qsTr("Soft reasoning target: %1 tokens").arg(decision.reviewTokens)
        const selected = autoMode ? qsTranslate("ReasoningChoice", "Auto") + " → " + level : level
        const preferred = levelName(decision.preferred)
        const summary = qsTranslate("ReasoningChoice", "Effort: %1").arg(selected) + " · " + reason
        if (!preferred) return summary
        // Keep the support note together instead of stranding its final
        // word or CJK character at the left edge of a narrow conversation.
        const note = qsTr("No confirmed support for %1").arg(preferred)
        const line = summary + " · " + note
        return face && room > 0 && face.advanceWidth(line) > room ? summary + "\n" + note : line
    }
    readonly property string openingEffort: effortText(usage?.effort?.first)
    function tokens(value) {
        if (usage.incomplete && !value) return "—"
        const prefix = usage.estimated ? "≈" : usage.incomplete ? "≥" : ""
        return prefix + value.toLocaleString(Qt.locale(), "f", 0)
    }
    function cacheText() {
        const hits = usage.cached
        if (!Number.isFinite(hits) || hits < 0 || hits > usage.input)
            return qsTr("Cache unavailable")
        const count = hits.toLocaleString(Qt.locale(), "f", 0)
        if (usage.cacheIncomplete)
            return qsTr("Cache hits %1 (partial)").arg(count)
        if (!usage.input) return qsTr("Cache unavailable")
        const percent = 100 * hits / usage.input
        const digits = Number.isInteger(percent) ? 0 : 1
        return qsTr("Cache hits %1 (%2%)").arg(count)
            .arg(percent.toLocaleString(Qt.locale(), "f", digits))
    }
    function time(ms) {
        return Number.isFinite(ms) ? (ms < 1000 ? ms + " ms" : Theme.duration(ms)) : "—"
    }
    function phaseLine(name, phase) {
        function count(value) {
            if (!Number.isFinite(value)) return "—"
            return (phase.incomplete ? "≥" : "") + (phase.estimated ? "≈" : "")
                + value.toLocaleString(Qt.locale(), "f", 0)
        }
        return name + " ×" + phase.requests + " · "
            + qsTr("%1 in / %2 out · %3 elapsed").arg(count(phase.input)).arg(count(phase.output)).arg(time(phase.ms))
    }
    function details() {
        if (!phases) return ""
        const lines = []
        const parts = [phases.judge, phases.answer, phases.summary, phases.retry].filter(p => !!p)
        if (parts.length && usage) {
            const queue = parts.reduce((sum, p) => sum + p.queueMs, 0)
            const streams = [phases.answer, phases.retry].filter(p => Number.isFinite(p?.bodyMs))
            const body = streams.length ? streams.reduce((sum, p) => sum + p.bodyMs, 0) : undefined
            lines.push(qsTr("Queue %1 · First text %2 · Body %3 · Retry wait %4")
                .arg(time(queue)).arg(time(phases.firstTextMs)).arg(time(body)).arg(time(phases.retryWaitMs || 0)))
        }
        if (phases.judge) lines.push(phaseLine(qsTr("Effort check"), phases.judge))
        if (phases.answer) lines.push(phaseLine(qsTr("Answer"), phases.answer))
        if (phases.commentary) lines.push(phaseLine(qsTr("Brief replies"), phases.commentary))
        if (phases.summary) lines.push(phaseLine(qsTr("Summary"), phases.summary))
        if (phases.retry) lines.push(phaseLine(qsTr("Retry"), phases.retry))
        if (phases.background?.summary) lines.push(phaseLine(qsTr("Background summary"), phases.background.summary))
        if (phases.prepared) lines.push(qsTr("Prepared summary used"))
        if (parts.some(p => p.estimated || p.incomplete) || phases.background?.summary?.incomplete
            || phases.commentary?.estimated || phases.commentary?.incomplete)
            lines.push(qsTr("— unavailable · ≈ estimated · ≥ partial"))
        return lines.join("\n")
    }
    readonly property string elapsed: usage && Number.isFinite(usage.elapsedMs)
        && Number.isFinite(usage.input) && Number.isFinite(usage.output) ? Theme.duration(usage.elapsedMs) : ""
    readonly property string headline: {
        if (!elapsed) return ""
        const summary = qsTr("%1 in / %2 out · %3 elapsed").arg(tokens(usage.input))
            .arg(tokens(usage.output)).arg(elapsed)
        if (usage.cacheIncomplete === undefined && usage.cached === undefined) return summary
        const cache = cacheText()
        const line = summary + " · " + cache
        return compact || (lineWidth > 0 && metrics.advanceWidth(line) > lineWidth)
            ? summary + "\n" + cache : line
    }
    // Keep the initial choice available even for turns without phase timing.
    text: !usage ? details() : headline
          + (openingEffort ? "\n" + qsTr("First request: %1").arg(openingEffort) : "")
          + (!disclosure ? "" : "  " + (expanded ? "▾ " : "▸ ") + qsTr("Timing and usage")
              + (expanded ? "\n" + details() : ""))
}
