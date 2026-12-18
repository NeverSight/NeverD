import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Surface {
    id: strip
    required property var backend
    signal editRequested()
    color: Theme.surface; radius: Theme.radius; border.width: Theme.highContrast ? 1 : 0
    implicitHeight: body.implicitHeight + 2 * Theme.spaceSmall
    readonly property var goal: backend.goal
    readonly property bool needsLimits: goal.status === "budget_exhausted"
        || (goal.tokenBudget > 0 && goal.usedTokens >= goal.tokenBudget) || goal.rounds >= goal.roundLimit
    readonly property string stateText: goal.reviewing ? qsTr("Reviewing completion")
        : goal.status === "active" && goal.stalledRounds > 0
        ? qsTr("No new evidence · %1/%2").arg(goal.stalledRounds).arg(goal.stallLimit)
        : ({active: qsTr("In progress"), paused: qsTr("Paused"), completed: qsTr("Completed"), blocked: qsTr("Needs attention"), budget_exhausted: qsTr("Budget used up"), round_limit: qsTr("Round limit reached"), interrupted: qsTr("Last run interrupted"), failed: qsTr("Run failed")}[goal.status] || qsTr("Goal"))
    ColumnLayout {
        id: body
        anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
        anchors.margins: Theme.spaceSmall; spacing: Theme.spaceTiny
        RowLayout {
            Layout.fillWidth: true
            Icon { name: strip.goal.reviewing ? "review" : strip.goal.status === "completed" ? "check" : "bookmark"; Layout.preferredWidth: Theme.iconSize; Layout.preferredHeight: Theme.iconSize }
            Label { textFormat: Text.PlainText; text: strip.goal.objective || ""; color: Theme.text; elide: Text.ElideRight; Layout.fillWidth: true }
            ActionButton {
                objectName: "toggleGoal"
                text: strip.goal.status === "active" ? qsTr("Pause") : qsTr("Resume")
                visible: strip.goal.status !== "completed" && !strip.goal.reviewLimitReached
                enabled: strip.goal.status === "active" || !strip.backend.running
                compactFace: true
                onClicked: {
                    if (strip.goal.status === "active") strip.backend.pauseGoal()
                    else if (strip.needsLimits) strip.editRequested()
                    else strip.backend.resumeGoal()
                }
            }
            ActionButton { text: qsTr("Details…"); compactFace: true; onClicked: strip.editRequested() }
        }
        Label {
            textFormat: Text.PlainText
            text: {
                const goal = strip.goal
                const status = goal.tokenBudget > 0
                    ? qsTr("%1  ·  Round %2 of %3  ·  %4%5 / %6 tokens")
                    : qsTr("%1  ·  Round %2 of %3  ·  %4%5 tokens")
                const used = status.arg(strip.stateText).arg(goal.rounds || 0).arg(goal.roundLimit || 0)
                    .arg(goal.estimated ? "≈ " : "").arg(Number(goal.usedTokens || 0).toLocaleString(Qt.locale(), 'f', 0))
                return goal.tokenBudget > 0 ? used.arg(Number(goal.tokenBudget).toLocaleString(Qt.locale(), 'f', 0)) : used
            }
            color: strip.goal.reviewing ? Theme.text : Theme.quiet
            font.pointSize: Theme.smallPointSize
            elide: Text.ElideRight; Layout.fillWidth: true
        }
        Label {
            Layout.fillWidth: true
            visible: strip.goal.status === "blocked" && text.length > 0
            textFormat: Text.PlainText; elide: Text.ElideRight
            text: strip.goal.error || strip.goal.reviewNote || ""
            color: Theme.secondary; font.pointSize: Theme.smallPointSize
        }
    }
}
