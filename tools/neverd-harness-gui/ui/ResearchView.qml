import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: view
    required property var backend
    property var plan: ({})
    spacing: Theme.spaceMedium
    function refresh() { plan = backend.researchPlan(scope.currentIndex === 1) }
    ChoiceField {
        id: scope; Layout.fillWidth: true
        model: view.backend.sideChat ? [qsTr("Main conversation"), qsTr("Current side chat")] : [qsTr("Main conversation")]
        onActivated: { view.refresh(); log.scrollToStart() }
    }
    readonly property bool hasGoal: scope.currentIndex === 0 && !!backend.goal.objective
    readonly property bool empty: !hasGoal && !plan.steps?.length && !plan.questions?.length

    component Heading: Label {
        Layout.fillWidth: true
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        font.weight: Font.DemiBold
        color: Theme.emphasis
    }

    FormScrollView {
        id: log
        horizontalInset: 0
        Layout.fillWidth: true; Layout.fillHeight: true
        ColumnLayout {
            width: log.availableWidth
            spacing: Theme.spaceSmall
            Heading { visible: view.hasGoal; text: qsTr("Persistent goal") }
            Label {
                visible: view.hasGoal
                Layout.fillWidth: true; Layout.bottomMargin: Theme.spaceSmall
                textFormat: Text.PlainText; wrapMode: Text.Wrap
                text: view.backend.goal.objective || ""
                color: Theme.text
            }
            Heading { visible: !view.empty; text: qsTr("Research steps") }
            PaneHint {
                visible: !view.plan.steps?.length
                Layout.fillWidth: true
                Layout.topMargin: view.empty ? Math.max(0, (log.availableHeight - implicitHeight) / 2) : 0
                glyph: "outline"
                text: qsTr("For a complex analysis, you can ask the assistant to list steps and update them as the analysis proceeds. Steps do not create model requests on their own.")
            }
            Repeater {
                model: view.plan.steps || []
                delegate: RowLayout {
                    id: step
                    required property var modelData
                    readonly property string stateName: modelData.status
                    Layout.fillWidth: true
                    Layout.bottomMargin: Theme.spaceSmall
                    spacing: Theme.spaceSmall
                    Icon {
                        Layout.alignment: Qt.AlignTop
                        Layout.topMargin: Math.max(0, (Theme.baseMetrics.height - implicitHeight) / 2)
                        name: ({completed: "check", in_progress: "sync", blocked: "stop"})[step.stateName] || "clock"
                        color: Theme.highContrast ? Theme.text : step.stateName === "completed" ? Theme.resultInk
                             : step.stateName === "in_progress" ? Theme.activityInk
                             : step.stateName === "blocked" ? Theme.attention : Theme.quiet
                    }
                    ColumnLayout {
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        spacing: Theme.spaceTiny
                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.spaceSmall
                            Label {
                                Layout.fillWidth: true
                                textFormat: Text.PlainText; wrapMode: Text.Wrap
                                text: step.modelData.title
                                font.weight: Font.Medium
                                color: Theme.text
                            }
                            Label {
                                Layout.alignment: Qt.AlignTop
                                Layout.maximumWidth: log.availableWidth * 0.42
                                textFormat: Text.PlainText; wrapMode: Text.Wrap
                                text: ({pending:qsTr("Not started"),in_progress:qsTr("In progress"),completed:qsTr("Completed"),blocked:qsTr("Blocked")}[step.stateName] || "")
                                color: Theme.secondary; font.pointSize: Theme.smallPointSize
                            }
                        }
                        Label {
                            visible: !!step.modelData.summary
                            Layout.fillWidth: true
                            textFormat: Text.PlainText; wrapMode: Text.Wrap
                            text: step.modelData.summary
                            color: Theme.secondary
                        }
                        EvidenceLinks {
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            ids: step.modelData.evidence_ids
                            caption: qsTr("Evidence · %1")
                            onRequested: id => view.backend.openEvidence(id)
                        }
                        Label {
                            visible: step.stateName === "completed" && !step.modelData.evidence_ids.length
                            Layout.fillWidth: true
                            textFormat: Text.PlainText; wrapMode: Text.Wrap
                            text: qsTr("No NeverD evidence is attached to this step.")
                            color: Theme.quiet; font.pointSize: Theme.smallPointSize
                        }
                    }
                }
            }
            Heading { visible: !view.empty; text: qsTr("Open questions") }
            Label {
                visible: !view.empty && !view.plan.questions?.length
                Layout.fillWidth: true
                textFormat: Text.PlainText; wrapMode: Text.Wrap
                text: qsTr("Nothing recorded yet"); color: Theme.quiet
            }
            Repeater {
                model: view.plan.questions || []
                Label {
                    required property string modelData
                    Layout.fillWidth: true
                    textFormat: Text.PlainText; wrapMode: Text.Wrap
                    text: "• " + modelData; color: Theme.text
                }
            }
        }
    }
    Connections {
        target: view.backend
        function onReviewChanged() { view.refresh() }
        function onSideChatChanged() { view.refresh() }
        function onWorkspaceChanged() { view.refresh() }
    }
    Component.onCompleted: refresh()
}
