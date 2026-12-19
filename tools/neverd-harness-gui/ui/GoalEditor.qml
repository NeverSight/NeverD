import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Dialog {
    id: editor
    required property var backend
    property bool editing: false
    readonly property var goal: backend.goal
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
    horizontalPadding: 0
    bottomPadding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: Label { textFormat: Text.PlainText; text: qsTr("Persistent goal"); color: Theme.text; font.pointSize: Theme.titlePointSize; font.weight: Font.Medium; padding: Theme.dialogPadding; bottomPadding: Theme.spaceSmall }
    onOpened: {
        form.scrollToStart()
        editing = !!goal.id && goal.status !== "completed" && !goal.reviewLimitReached
        objective.text = initialObjective || goal.objective || ""
        initialObjective = ""
        const budget = editing ? goal.tokenBudget : goal.defaultTokenBudget
        tokens.text = budget === 0 ? "" : String(budget)
        rounds.text = String(editing ? goal.roundLimit : goal.defaultRoundLimit)
        if (objective.enabled) objective.forceActiveFocus()
    }
    contentItem: FormScrollView {
        id: form
        ColumnLayout {
            width: parent.width; spacing: 12
            Label {
                id: goalIntro
                Layout.fillWidth: true
                textFormat: Text.PlainText
                color: Theme.secondary
                wrapMode: Text.Wrap
                text: editor.editing
                      ? qsTr("Usage so far: %1 tokens · Rounds: %2")
                          .arg((editor.goal.estimated ? "≈ " : "")
                               + Number(editor.goal.usedTokens).toLocaleString(Qt.locale(), "f", 0))
                          .arg(editor.goal.rounds)
                      : editor.goal.reviewLimitReached
                      ? qsTranslate("neverd::harness::HarnessController", "Review limit reached. Start a new goal to continue.")
                      : qsTr("Completion is checked in a separate request. The goal pauses after %1 rounds without new evidence.")
                          .arg(editor.goal.stallLimit || "")
            }
            ScrollPane {
                wheelInput.outerWheel: form.wheelInput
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
                    color: !editor.validLimits ? Theme.error : editor.atLimit ? Theme.attention : Theme.secondary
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
            Label {
                objectName: "goalError"
                Layout.fillWidth: true
                visible: text.length > 0 && text !== goalIntro.text
                textFormat: Text.PlainText; wrapMode: Text.Wrap
                text: editor.goal.error || ""
                color: editor.goal.status === "blocked" ? Theme.secondary : Theme.error
            }
            Rectangle {
                visible: editor.goal.reviewCount > 0
                Layout.fillWidth: true; implicitHeight: 1; color: Theme.softLine
            }
            RowLayout {
                visible: editor.goal.reviewCount > 0
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Icon { name: editor.goal.status === "completed" ? "check" : "review" }
                Label {
                    objectName: "goalReviewHeading"
                    Layout.fillWidth: true
                    textFormat: Text.PlainText; wrapMode: Text.Wrap
                    color: Theme.text; font.weight: Font.Medium
                    text: editor.goal.reviewing
                          ? qsTranslate("GoalStrip", "Reviewing completion")
                          : qsTr("Completion review · %1/%2").arg(editor.goal.reviewCount || 0)
                              .arg(editor.goal.reviewLimit || 0)
                }
            }
            TextEdit {
                id: reviewNote
                objectName: "goalReviewNote"
                visible: !!editor.goal.reviewNote
                Layout.fillWidth: true
                Layout.topMargin: -Theme.spaceTiny
                textFormat: TextEdit.PlainText; wrapMode: TextEdit.Wrap
                readOnly: true; selectByMouse: true; persistentSelection: true
                selectionColor: Theme.passageSelection; selectedTextColor: Theme.passageSelectionText
                ContextMenu.menu: EditMenu { editor: reviewNote }
                text: editor.goal.reviewNote || ""; color: Theme.secondary
            }
            Label { textFormat: Text.PlainText; visible: !!editor.goal.summary; text: qsTr("Current progress"); color: Theme.text; font.weight: Font.Medium }
            MarkdownView { visible: !!editor.goal.summary; source: editor.goal.summary || ""; Layout.fillWidth: true; onLinkRequested: link => editor.backend.openTextLink(link) }
            Label { textFormat: Text.PlainText; visible: !!editor.goal.evidence; text: qsTr("Recorded evidence"); color: Theme.text; font.weight: Font.Medium }
            MarkdownView { visible: !!editor.goal.evidence; source: editor.goal.evidence || ""; Layout.fillWidth: true; onLinkRequested: link => editor.backend.openTextLink(link) }
            Label { textFormat: Text.PlainText; visible: !!editor.goal.nextStep && editor.goal.nextStep !== editor.goal.reviewNote; text: qsTr("Next step: %1").arg(editor.goal.nextStep); color: Theme.secondary; wrapMode: Text.Wrap; Layout.fillWidth: true }
        }
    }
    footer: RowLayout {
        spacing: 8
        ActionButton {
            Layout.leftMargin: Theme.dialogPadding; Layout.bottomMargin: Theme.dialogPadding - 4
            visible: editor.goal.status === "active"
            compactFace: true
            text: qsTr("Pause goal"); onClicked: editor.backend.pauseGoal()
        }
        Item { Layout.fillWidth: true }
        ActionButton { text: qsTr("Close"); compactFace: true; Layout.bottomMargin: Theme.dialogPadding - 4; onClicked: editor.close() }
        ActionButton {
            objectName: "submitGoal"
            compactFace: true
            text: editor.goal.reviewLimitReached ? qsTr("Start new goal")
                : editor.editing ? qsTr("Save and resume") : qsTr("Start goal")
            primary: true; Layout.bottomMargin: Theme.dialogPadding - 4; Layout.rightMargin: Theme.dialogPadding
            visible: !editor.editing || (!editor.goal.reviewLimitReached && editor.goal.status !== "completed")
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
