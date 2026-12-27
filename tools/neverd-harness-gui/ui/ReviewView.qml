import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: view
    required property var backend
    spacing: Theme.spaceSmall
    readonly property bool empty: !backend.reviewBusy && backend.changes.length === 0

    // Keep old and new values in separate selectable documents. The
    // signs are not part of the value copied to the clipboard.
    component Value: ColumnLayout {
        id: pair
        required property bool original
        required property string value
        Layout.fillWidth: true; Layout.minimumWidth: 0
        Layout.alignment: Qt.AlignTop
        spacing: Theme.spaceTiny
        // Measure the unwrapped caption independently of the current
        // split. Reflow never discards the selection in the document.
        readonly property bool singleLine: !value.includes("\n")
        readonly property TextMetrics extent: TextMetrics {
            text: pair.singleLine ? pair.value : ""
            font: document.font
        }
        readonly property real lineWidth: Math.max(title.implicitWidth, Math.ceil(extent.advanceWidth))
        RowLayout {
            id: title
            spacing: Theme.spaceTiny
            Icon {
                name: pair.original ? "remove" : "plus"
                color: Theme.highContrast ? Theme.text
                     : pair.original ? Theme.replySyntax.removed : Theme.replySyntax.added
                Layout.preferredWidth: Theme.iconSize - 2
                Layout.preferredHeight: Theme.iconSize - 2
            }
            Label {
                textFormat: Text.PlainText
                text: pair.original ? qsTr("Before") : qsTr("After")
                color: Theme.secondary; font.pointSize: Theme.smallPointSize
            }
        }
        MarkdownView {
            id: document
            Layout.fillWidth: true; Layout.minimumWidth: 0
            source: pair.value; markdown: false
            font.family: "JetBrains Mono NL"
        }
    }

    component ReviewAction: ActionButton {
        width: Math.min(implicitWidth, parent.width)
        wrapLabel: true
        enabled: !view.backend.reviewBusy && !view.backend.running
    }

    FormScrollView {
        id: records
        horizontalInset: 0
        Layout.fillWidth: true; Layout.fillHeight: true
        ColumnLayout {
            width: records.availableWidth
            spacing: Theme.spaceMedium
            Label {
                visible: !view.empty
                textFormat: Text.PlainText
                Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.secondary
                text: view.backend.reviewBusy ? qsTr("Verifying and saving NeverD changes…") : qsTr("Review each change and its evidence before applying it to the NeverD database. The original binary is not modified.")
            }
            PaneHint {
                visible: view.empty
                Layout.fillWidth: true
                Layout.topMargin: Math.max(0, (records.availableHeight - implicitHeight) / 2)
                glyph: "review"
                text: qsTr("No change proposals yet.\nDuring analysis, you can ask for renames, comments or refined types.")
            }
            Repeater {
                model: view.backend.changes
                delegate: Surface {
                    id: card
                    required property var modelData
                    Layout.fillWidth: true; implicitHeight: content.implicitHeight + 2 * inset
                    readonly property int inset: Theme.spaceSmall + Theme.spaceTiny
                    color: Theme.detailPaper
                    border.width: Theme.highContrast ? 1 : 0
                    ColumnLayout {
                        id: content
                        anchors.fill: parent; anchors.margins: card.inset
                        spacing: Theme.spaceSmall
                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText; wrapMode: Text.Wrap
                            text: card.modelData.objectName + " · " + (card.modelData.address || qsTr("Local types"))
                            color: Theme.emphasis; font.weight: Font.DemiBold
                        }
                        Label {
                            textFormat: Text.PlainText
                            text: ({rename:qsTr("Rename"),comment:qsTr("Comment"),function_type:qsTr("Function type"),types:qsTr("Type declarations")}[card.modelData.kind] || card.modelData.kind) + " · " +
                                  ({pending:qsTr("Pending review"),applied:qsTr("Applied"),undone:qsTr("Undone"),dismissed:qsTr("Dismissed"),conflict:qsTr("Current value changed"),failed:qsTr("Failed"),uncertain:qsTr("Write result unconfirmed"),applied_unverified:qsTr("Saved; receipt not confirmed"),no_change:qsTr("No new changes")}[card.modelData.status] || card.modelData.status)
                            font.pointSize: Theme.smallPointSize
                            color: Theme.secondary; wrapMode: Text.Wrap; Layout.fillWidth: true
                        }
                        Label {
                            visible: !!card.modelData.rationale
                            Layout.fillWidth: true
                            textFormat: Text.PlainText; wrapMode: Text.Wrap
                            text: card.modelData.rationale; color: Theme.text
                        }
                        GridLayout {
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            columnSpacing: Theme.spaceMedium
                            rowSpacing: Theme.spaceSmall
                            uniformCellWidths: true
                            columns: before.singleLine && after.singleLine
                                && width >= 2 * Math.max(before.lineWidth, after.lineWidth) + columnSpacing ? 2 : 1
                            Value { id: before; original: true; value: card.modelData.beforeDisplay || qsTr("(empty)") }
                            Value { id: after; original: false; value: card.modelData.after || qsTr("(cleared)") }
                        }
                        EvidenceLinks {
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            ids: card.modelData.evidenceIds
                            caption: qsTr("View evidence · %1")
                            onRequested: id => view.backend.openEvidence(id)
                        }
                        Label { textFormat: Text.PlainText; visible: !!card.modelData.error; text: card.modelData.error || ""; color: Theme.error; wrapMode: Text.Wrap; Layout.fillWidth: true }
                        Flow {
                            Layout.fillWidth: true; Layout.minimumWidth: 0; spacing: Theme.spaceTiny
                            ReviewAction {
                                visible: card.modelData.canApply
                                text: qsTr("Apply change")
                                onClicked: view.backend.applyChange(card.modelData.id)
                            }
                            ReviewAction {
                                visible: card.modelData.canDismiss
                                quiet: true
                                text: qsTr("Dismiss")
                                enabled: !view.backend.reviewBusy
                                onClicked: view.backend.dismissChange(card.modelData.id)
                            }
                            ReviewAction {
                                objectName: "reviewInGui"
                                visible: !!card.modelData.liveAction
                                text: card.modelData.liveAction === "receipt" ? qsTr("Check receipt")
                                    : card.modelData.liveAction === "undo" ? qsTr("Undo in workbench")
                                    : qsTr("Review in workbench")
                                onClicked: view.backend.reviewInGui(card.modelData.id)
                            }
                            ReviewAction {
                                visible: card.modelData.canUndo
                                text: qsTr("Undo this change")
                                onClicked: view.backend.applyChange(card.modelData.id, true)
                            }
                        }
                    }
                }
            }
        }
    }
    ActionButton { text: qsTr("Refresh"); glyph: "refresh"; glyphColor: Theme.resultInk; onClicked: view.backend.refreshResearch() }
}
