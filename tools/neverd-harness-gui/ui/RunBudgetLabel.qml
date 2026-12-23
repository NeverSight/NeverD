import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

Label {
    id: budget
    property var run: null
    visible: !!run && (run.tokens > 0 || run.limit > 0)
    textFormat: Text.PlainText
    wrapMode: Text.Wrap
    font.pointSize: Theme.smallPointSize
    // A goal's cumulative total is distinct from the context window.
    // Its remaining limit is stated in text, not inferred from a color.
    color: run?.goal || run?.limit ? Theme.text : Theme.secondary
    function count(value) { return Number(value).toLocaleString(Qt.locale(), "f", 0) }
    text: {
        if (!run) return ""
        const used = (run.estimated ? "≈" : "") + count(run.tokens)
        if (run.goal && !run.limit)
            return qsTr("Goal usage · %1 tokens, including cached input").arg(used)
        if (!run.limit)
            return qsTr("Question usage · %1 tokens, including cached input").arg(used)
        return qsTr("Goal budget · %1 / %2 tokens, including cached input")
            .arg(used).arg(count(run.limit))
    }
}
