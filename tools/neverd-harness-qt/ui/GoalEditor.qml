import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Dialog {
    id: editor
    required property var backend
    property bool editing: false
    property string initialObjective: ""
    // Only a deliberately empty field removes the cumulative limit. A bad
    // paste, an overflow or a zero typed into the field must not do so.
    readonly property bool unlimited: tokens.text.length === 0
    readonly property double tokenLimit: unlimited ? 0 : Number(tokens.text)
    readonly property bool validLimits: (unlimited || (/^[1-9][0-9]*$/.test(tokens.text)
                                          && Number.isSafeInteger(tokenLimit)))
                                        && rounds.acceptableInput && Number.isInteger(Number(rounds.text))
    readonly property bool atLimit: editing && !backend.running
                                    && (Number(rounds.text) <= backend.goal.rounds
                                        || (tokenLimit > 0 && tokenLimit <= backend.goal.usedTokens))
    function openWithObjective(value) {
        initialObjective = value
        open()
    }
    anchors.centerIn: parent
    modal: true
    width: Math.min(640, parent.width - 48)
    Overlay.modal: ModalDim {}
    height: Math.min(implicitHeight, parent.height - 48)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: Label { textFormat: Text.PlainText; text: qsTr("Persistent goal"); color: Theme.text; font.pointSize: Theme.titlePointSize; font.weight: Font.Medium; padding: Theme.dialogPadding; bottomPadding: Theme.spaceSmall }
    onOpened: {
        const goal = backend.goal
        editing = !!goal.id && goal.status !== "completed"
        objective.text = initialObjective || goal.objective || ""
        initialObjective = ""
        const budget = editing ? goal.tokenBudget : goal.defaultTokenBudget
        tokens.text = budget === 0 ? "" : String(budget)
        rounds.text = String(editing ? goal.roundLimit : goal.defaultRoundLimit)
        if (objective.enabled) objective.forceActiveFocus()
    }
    contentItem: ScrollView {
        clip: true
        implicitHeight: contentHeight
        contentWidth: availableWidth
        ColumnLayout {
            width: parent.width; spacing: 12
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                color: Theme.secondary
                wrapMode: Text.Wrap
                text: editor.editing
                      ? qsTr("Usage so far: %1 tokens · Rounds: %2")
                          .arg((editor.backend.goal.estimated ? "≈ " : "")
                               + Number(editor.backend.goal.usedTokens).toLocaleString(Qt.locale(), "f", 0))
                          .arg(editor.backend.goal.rounds)
                      : qsTr("NeverD Harness keeps working on one goal until the goal is completed, paused or reaches a limit.")
            }
            ScrollView {
                Layout.fillWidth: true; Layout.preferredHeight: Math.max(104, 5 * Theme.baseMetrics.height); clip: true
                TextArea {
                    id: objective
                    ContextMenu.menu: EditMenu { editor: objective }
                    enabled: !editor.backend.running
                    placeholderText: qsTr("Describe the expected outcome and when it is complete…")
                    placeholderTextColor: Theme.quiet; color: Theme.text
                    wrapMode: TextEdit.Wrap; selectByMouse: true; padding: 12
                    background: Rectangle { color: Theme.raised; radius: Theme.controlRadius; border.color: objective.activeFocus ? Theme.focusBorder : Theme.inputBorder }
                }
            }
            GridLayout {
                columns: 2
                uniformCellWidths: true
                Layout.fillWidth: true
                columnSpacing: Theme.spaceMedium
                rowSpacing: Theme.spaceSmall
                Label {
                    id: budgetLabel
                    Layout.fillWidth: true; Layout.alignment: Qt.AlignBottom
                    textFormat: Text.PlainText; text: qsTr("Total token budget")
                    color: Theme.secondary; font.pointSize: Theme.smallPointSize; wrapMode: Text.Wrap
                }
                Label {
                    id: roundsLabel
                    Layout.fillWidth: true; Layout.alignment: Qt.AlignBottom
                    textFormat: Text.PlainText; text: qsTr("Maximum rounds")
                    color: Theme.secondary; font.pointSize: Theme.smallPointSize; wrapMode: Text.Wrap
                }
                Field {
                    id: tokens
                    objectName: "goalTokens"
                    Accessible.name: budgetLabel.text
                    Layout.fillWidth: true
                    enabled: !editor.backend.running
                    inputMethodHints: Qt.ImhDigitsOnly
                    placeholderText: qsTr("Unlimited")
                    rightPadding: !mirrored ? clearBudget.width + 4 : 10
                    leftPadding: mirrored ? clearBudget.width + 4 : 10
                    ActionButton {
                        id: clearBudget
                        objectName: "clearGoalTokenLimit"
                        visible: tokens.enabled && !editor.unlimited
                        anchors.verticalCenter: parent.verticalCenter
                        x: mirrored ? 1 : parent.width - width - 1
                        glyph: "close_small"
                        clipGlyph: true
                        hint: qsTr("Remove token limit")
                        onClicked: { tokens.clear(); tokens.forceActiveFocus() }
                    }
                }
                Field {
                    id: rounds
                    objectName: "goalRounds"
                    Accessible.name: roundsLabel.text
                    Layout.fillWidth: true
                    enabled: !editor.backend.running
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: IntValidator { bottom: 1 }
                }
            }
            // Reserve both explanations so that entering the first digit
            // does not move the centered form under the pointer.
            Item {
                Layout.fillWidth: true
                implicitHeight: Math.max(note.implicitHeight, capped.implicitHeight)
                Label {
                    id: note
                    width: parent.width; visible: !capped.visible
                    textFormat: Text.PlainText; wrapMode: Text.Wrap
                    font.pointSize: Theme.smallPointSize
                    color: editor.validLimits && !editor.atLimit ? Theme.secondary : Theme.error
                    text: !editor.validLimits
                          ? qsTranslate("neverd::harness::HarnessController", "The goal, token budget or round limit is invalid.")
                          : editor.atLimit
                          ? qsTranslate("neverd::harness::HarnessController", "The goal has reached its budget or round limit. Adjust the goal settings first.")
                          : qsTr("Leave the budget blank for unlimited tokens. One round can make several requests. Provider limits and charges still apply.")
                }
                Label {
                    id: capped
                    width: parent.width
                    visible: !editor.unlimited && editor.validLimits && !editor.atLimit
                    textFormat: Text.PlainText; wrapMode: Text.Wrap
                    font.pointSize: Theme.smallPointSize; color: Theme.secondary
                    text: qsTr("The budget covers input, output, subtasks and context compaction. Each request reserves an estimate first; the server's metering is authoritative. Resuming a goal keeps the budget already used.")
                }
            }
            Label { textFormat: Text.PlainText; visible: !!editor.backend.goal.summary; text: qsTr("Current progress"); color: Theme.text; font.weight: Font.Medium }
            MarkdownView { visible: !!editor.backend.goal.summary; source: editor.backend.goal.summary || ""; Layout.fillWidth: true; onLinkRequested: link => editor.backend.openTextLink(link) }
            Label { textFormat: Text.PlainText; visible: !!editor.backend.goal.evidence; text: qsTr("Recorded evidence"); color: Theme.text; font.weight: Font.Medium }
            MarkdownView { visible: !!editor.backend.goal.evidence; source: editor.backend.goal.evidence || ""; Layout.fillWidth: true; onLinkRequested: link => editor.backend.openTextLink(link) }
            Label { textFormat: Text.PlainText; visible: !!editor.backend.goal.nextStep; text: qsTr("Next step: %1").arg(editor.backend.goal.nextStep); color: Theme.secondary; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { textFormat: Text.PlainText; visible: !!editor.backend.goal.error; text: editor.backend.goal.error || ""; color: Theme.error; wrapMode: Text.Wrap; Layout.fillWidth: true }
        }
    }
    footer: RowLayout {
        spacing: 8
        ActionButton {
            Layout.leftMargin: Theme.dialogPadding; Layout.bottomMargin: Theme.dialogPadding - 4
            visible: editor.backend.goal.status === "active"
            compactFace: true
            text: qsTr("Pause goal"); onClicked: editor.backend.pauseGoal()
        }
        Item { Layout.fillWidth: true }
        ActionButton { text: qsTr("Close"); compactFace: true; Layout.bottomMargin: Theme.dialogPadding - 4; onClicked: editor.close() }
        ActionButton {
            objectName: "submitGoal"
            compactFace: true
            text: editor.editing ? qsTr("Save and resume") : qsTr("Start goal")
            primary: true; Layout.bottomMargin: Theme.dialogPadding - 4; Layout.rightMargin: Theme.dialogPadding
            enabled: !editor.backend.running && objective.text.trim().length > 0 && editor.validLimits && !editor.atLimit
            onClicked: {
                const ok = editor.editing
                    ? editor.backend.updateGoal(objective.text, editor.tokenLimit, Number(rounds.text)) && editor.backend.resumeGoal()
                    : editor.backend.startGoal(objective.text, editor.tokenLimit, Number(rounds.text))
                if (ok) editor.close()
            }
        }
    }
}
