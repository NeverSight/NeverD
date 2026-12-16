import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

Label {
    id: footer
    property var usage: null
    property bool compact: false
    // The width one line may take: the container's, which this text does not
    // change. The label's own width follows its text until a layout has set
    // it, so the text cannot ask for that.
    property real lineWidth: 0
    visible: text.length > 0
    textFormat: Text.PlainText
    wrapMode: Text.Wrap
    color: Theme.secondary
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
    text: {
        if (!usage || !Number.isFinite(usage.elapsedMs)
                || !Number.isFinite(usage.input) || !Number.isFinite(usage.output)) return ""
        const summary = qsTr("%1 in / %2 out · %3 elapsed").arg(tokens(usage.input))
            .arg(tokens(usage.output)).arg(duration(usage.elapsedMs))
        if (usage.cacheIncomplete === undefined && usage.cached === undefined) return summary
        const cache = cacheText()
        const line = summary + " · " + cache
        return compact || (lineWidth > 0 && metrics.advanceWidth(line) > lineWidth)
            ? summary + "\n" + cache : line
    }
}
