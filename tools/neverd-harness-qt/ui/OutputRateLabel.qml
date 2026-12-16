import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

Label {
    id: label
    property var session: null
    readonly property bool active: !!session && session.running
    readonly property var lastTurn: {
        if (!session || active) return null
        const entries = session.messages
        for (let i = entries.length - 1; i >= 0; --i) {
            const entry = entries[i]
            if (entry.role !== "assistant" || entry.inherited) continue
            if (entry.status !== "succeeded" && entry.status !== "partial") return null
            return entry.turnUsage || null
        }
        return null
    }
    readonly property real rate: {
        if (active) return session.contextUsage.run?.liveTps || 0
        if (!lastTurn || lastTurn.incomplete || !(lastTurn.modelMs > 0)) return 0
        return 1000 * lastTurn.output / lastTurn.modelMs
    }
    readonly property bool known: Number.isFinite(rate) && rate > 0
    readonly property string hint: !known ? qsTr("Output tokens per second will appear here when available.")
        : active ? qsTr("Estimated output tokens per second over the last second, across active streams.")
        : qsTr("Average output tokens per second for the last reply. Model request time includes waiting for the first token and excludes tool and approval waits.")
    textFormat: Text.PlainText
    text: {
        if (!known) return "— TPS"
        const number = rate < 0.1 ? "<0.1" : rate.toLocaleString(Qt.locale(), "f", 1)
        return (active || lastTurn.estimated ? "≈" : "") + number + " TPS"
    }
    color: known ? Theme.secondary : Theme.quiet
    font.family: "JetBrains Mono NL"
    font.pointSize: Theme.smallPointSize
    Accessible.description: hint
    HoverHandler { id: hover }
    ThemedToolTip { visible: hover.hovered; text: label.hint }
}
