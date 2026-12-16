import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

Label {
    id: label
    property var session: null
    // Read the identity and rate together. Workspace, messages and run changes
    // can notify separately when the same composer switches conversations.
    readonly property var sample: {
        if (!session) return null
        const owner = session.activeProject
            ? session.activeId + "/" + session.activeProject.sessionId : session.id
        if (session.running)
            return { owner, live: true, value: session.contextUsage?.run?.liveTps, estimated: true }
        const entries = session.messages
        for (let i = entries.length - 1; i >= 0; --i) {
            const entry = entries[i]
            if (entry.role !== "assistant" || entry.inherited) continue
            const usage = entry.turnUsage
            if ((entry.status !== "succeeded" && entry.status !== "partial")
                    || !usage || usage.incomplete || !(usage.modelMs > 0)) break
            return { owner, live: false, value: 1000 * usage.output / usage.modelMs,
                     estimated: !!usage.estimated }
        }
        return { owner }
    }
    property var reading: null
    onSampleChanged: {
        if (Number.isFinite(sample?.value) && sample.value > 0) reading = sample
        else if (!sample || sample.owner !== reading?.owner) reading = null
    }
    readonly property string hint: sample !== reading || !sample ? qsTr("Last available output rate for this conversation.")
        : sample.live ? qsTr("Estimated output tokens per second over the last second, across active streams.")
        : qsTr("Average output tokens per second for the last reply. Model request time includes waiting for the first token and excludes tool and approval waits.")
    textFormat: Text.PlainText
    text: {
        if (!reading) return ""
        const number = reading.value < 0.1 ? "<0.1" : reading.value.toLocaleString(Qt.locale(), "f", 1)
        return (reading.estimated ? "≈" : "") + number + " TPS"
    }
    visible: text.length > 0
    color: Theme.secondary
    font.family: "JetBrains Mono NL"
    font.pointSize: Theme.smallPointSize
    Accessible.description: hint
    HoverHandler { id: hover }
    ThemedToolTip { visible: hover.hovered; text: label.hint }
}
