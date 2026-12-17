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

    function tokens(value) {
        if (usage.incomplete && !value) return "—"
        const prefix = usage.estimated ? "≈" : usage.incomplete ? "≥" : ""
        return prefix + value.toLocaleString(Qt.locale(), "f", 0)
    }
    function duration(ms) {
        if (ms < 1000) return "<1s"
        const seconds = Math.floor(ms / 1000)
        const hours = Math.floor(seconds / 3600)
        const minutes = Math.floor(seconds / 60) % 60
        return (hours ? hours + "h " : "") + (hours || minutes ? minutes + "m " : "") + seconds % 60 + "s"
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
        return Number.isFinite(ms) ? (ms < 1000 ? ms + " ms" : duration(ms)) : "—"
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
        const parts = [phases.answer, phases.summary, phases.retry].filter(p => !!p)
        if (parts.length && usage) {
            const queue = parts.reduce((sum, p) => sum + p.queueMs, 0)
            const streams = [phases.answer, phases.retry].filter(p => Number.isFinite(p?.bodyMs))
            const body = streams.length ? streams.reduce((sum, p) => sum + p.bodyMs, 0) : undefined
            lines.push(qsTr("Queue %1 · First text %2 · Body %3 · Retry wait %4")
                .arg(time(queue)).arg(time(phases.firstTextMs)).arg(time(body)).arg(time(phases.retryWaitMs || 0)))
        }
        if (phases.answer) lines.push(phaseLine(qsTr("Answer"), phases.answer))
        if (phases.summary) lines.push(phaseLine(qsTr("Summary"), phases.summary))
        if (phases.retry) lines.push(phaseLine(qsTr("Retry"), phases.retry))
        if (phases.background?.summary) lines.push(phaseLine(qsTr("Background summary"), phases.background.summary))
        if (phases.prepared) lines.push(qsTr("Prepared summary used"))
        if (parts.some(p => p.estimated || p.incomplete) || phases.background?.summary?.incomplete)
            lines.push(qsTr("— unavailable · ≈ estimated · ≥ partial"))
        return lines.join("\n")
    }
    readonly property string elapsed: usage && Number.isFinite(usage.elapsedMs)
        && Number.isFinite(usage.input) && Number.isFinite(usage.output) ? duration(usage.elapsedMs) : ""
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
    text: !usage ? details() : !disclosure ? headline
          : headline + "  " + (expanded ? "▾ " : "▸ ") + qsTr("Timing and usage")
            + (expanded ? "\n" + details() : "")
}
