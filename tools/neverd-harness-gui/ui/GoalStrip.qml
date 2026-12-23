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
        anchors.margins: Theme.spaceSmall
        anchors.leftMargin: 12; anchors.rightMargin: 12
        spacing: Theme.spaceTiny
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            Icon {
                name: strip.goal.reviewing ? "review" : strip.goal.status === "completed" ? "check" : "bookmark"
                color: Theme.highContrast ? Theme.text
                     : strip.goal.reviewing ? Theme.workbenchInk
                     : strip.goal.status === "completed" ? Theme.resultInk
                     : strip.goal.status === "failed" ? Theme.error
                     : strip.goal.status === "blocked" || strip.needsLimits ? Theme.attention : Theme.draftInk
            }
            Summary {
                font.weight: Font.Medium
                // Keep the work area stable. Details retains the original lines.
                text: (strip.goal.objective || "").replace(/\s+/g, " ").trim()
                color: Theme.text
            }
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
        Summary {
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
        }
        Summary {
            objectName: "goalStopReason"
            visible: text.length > 0
            text: {
                const g = strip.goal
                if (g.status === "budget_exhausted" && g.estimated)
                    return qsTr("The budget includes estimates. Check actual usage with the provider.")
                const reason = g.status === "blocked" ? g.error || g.reviewNote || g.summary
                             : g.status === "failed" ? g.error : ""
                return (reason || "").replace(/\s+/g, " ").trim()
            }
            color: Theme.secondary; font.pointSize: Theme.smallPointSize
        }
    }

    // The strip stays put as the run changes. Short previews never interpret
    // model text as markup; the complete text is still available in Details.
    component Summary: Label {
        id: line
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: Text.PlainText
        elide: Text.ElideRight
        HoverHandler { id: hover }
        ThemedToolTip {
            // Leave the objective, Pause and Details visible during preview.
            parent: strip
            y: strip.height + Theme.spaceTiny
            visible: hover.hovered && line.truncated
            text: line.text
            maximumLineCount: 3
            elide: Text.ElideRight
        }
    }
}
