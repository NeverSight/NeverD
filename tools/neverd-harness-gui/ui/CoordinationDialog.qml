pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

SheetDialog {
    id: dialog
    objectName: "chatCoordination"
    required property var backend
    signal collaborationRequested()
    readonly property var work: backend.activeProject.coordination
    property string projectId
    property string sessionId
    property string issue
    readonly property bool current: !!work && backend.activeId === projectId
        && backend.activeProject.sessionId === sessionId
    onCurrentChanged: if (visible && !current) close()

    function showForChat() {
        projectId = backend.activeId
        sessionId = backend.activeProject.sessionId
        mode.currentIndex = mode.indexOfValue(work.mode)
        topic.text = work.topic || ""
        issue = ""
        form.scrollToStart()
        open()
        mode.forceActiveFocus(Qt.TabFocusReason)
    }
    function save() {
        if (!saveButton.enabled) return
        if (backend.updateCoordination(projectId, sessionId, mode.currentValue,
                                       mode.currentValue !== "off" ? topic.text.trim() : "")) {
            close()
        } else {
            issue = qsTr("Finish active work and clear queued messages before changing sharing.")
        }
    }
    function phase(peer) {
        if (peer.phase === "running") return qsTranslate("ExecutionView", "Running")
        if (peer.phase === "succeeded") return qsTranslate("ResearchView", "Completed")
        if (peer.phase === "failed") return qsTranslate("ExecutionView", "Failed")
        if (peer.phase === "partial" || peer.phase === "save_pending") return qsTr("Partial result")
        if (peer.phase === "idle") return ""
        return qsTranslate("ExecutionView", "Stopped")
    }
    function batchText(batch) {
        if (!batch) return ""
        const status = batch.status === "running" ? qsTranslate("ExecutionView", "Running")
                     : batch.status === "passed" ? qsTranslate("ResearchView", "Completed")
                     : batch.status === "cancelled" ? qsTranslate("ExecutionView", "Stopped")
                     : qsTranslate("ExecutionView", "Failed")
        return qsTr("Batch · %1").arg(status)
    }
    function signalText(intent) {
        if (intent === "request_update") return qsTr("Requests an update")
        if (intent === "verifying") return qsTr("Checking your result")
        if (intent === "reuse") return qsTr("Plans to reuse your result")
        if (intent === "offer_evidence") return qsTr("Shared evidence")
        return ""
    }

    modal: true
    focus: true
    Overlay.modal: ModalDim {}
    width: Math.min(Math.max(480, Theme.baseMetrics.height * 25), parent.width - 32)
    height: Math.min(implicitHeight, parent.height - 32)
    horizontalPadding: 0
    topPadding: Theme.spaceTiny
    bottomPadding: Theme.spaceSmall
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetHeading {
        glyph: "chats"
        ink: Theme.chatRowInk
        text: qsTr("Chat coordination")
    }

    component Detail: Label {
        textFormat: Text.PlainText
        color: Theme.secondary
        font.pointSize: Theme.smallPointSize
        wrapMode: Text.Wrap
        Layout.fillWidth: true
        Layout.minimumWidth: 0
    }
    contentItem: FormScrollView {
        id: form
        ColumnLayout {
            width: form.availableWidth
            spacing: Theme.spaceSmall
            FormLabel {
                text: dialog.backend.activeProject.sessionTitle || qsTr("This chat")
                maximumLineCount: 2
                elide: Text.ElideRight
            }
            ChoiceField {
                id: mode
                objectName: "coordinationMode"
                Layout.fillWidth: true
                Accessible.name: qsTr("This chat")
                textRole: "label"
                valueRole: "code"
                model: ListModel {
                    ListElement { code: "off"; label: qsTr("Independent · no sharing") }
                    ListElement { code: "collaborate"; label: qsTr("Collaborate") }
                    ListElement { code: "verify"; label: qsTr("Verify existing work") }
                }
                onActivated: dialog.issue = ""
            }
            Detail {
                text: qsTr("Until you close Harness, participating main chats in this project share the label, status, object and result references with their models. No chat text or drafts. This does not change tool access.")
            }
            Field {
                id: topic
                objectName: "coordinationTopic"
                visible: mode.currentValue !== "off"
                Layout.fillWidth: true
                maximumLength: dialog.work?.topicLimit || 0
                Accessible.name: placeholderText
                placeholderText: qsTr("Shared label (optional) · use the same label for related work")
                onAccepted: dialog.save()
            }
            FormLabel {
                visible: !!dialog.work?.peer
                Layout.topMargin: Theme.spaceMedium
                text: qsTr("Shared work · you are %1").arg(dialog.work?.peer || "")
            }
            Detail {
                visible: !!dialog.work?.peer && !dialog.work.peers.length
                text: qsTr("No other shared work yet. Enable coordination in another main chat to see it here.")
            }
            Repeater {
                model: dialog.work?.peers || []
                delegate: ColumnLayout {
                    id: card
                    required property var modelData
                    readonly property var peer: modelData
                    Layout.fillWidth: true
                    spacing: Theme.spaceTiny
                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.border }
                    FormLabel {
                        objectName: "workCard:" + card.peer.peer
                        text: [card.peer.peer, card.peer.topic, dialog.phase(card.peer)].filter(Boolean).join(" · ")
                    }
                    Detail {
                        visible: !!text
                        text: [card.peer.mode === "verify" ? qsTr("Verify existing work") : "",
                               card.peer.objectId || "", card.peer.activity || "", dialog.signalText(card.peer.signal),
                               card.peer.sameFile ? qsTr("Same file version") : "",
                               dialog.batchText(card.peer.batch)]
                            .filter(Boolean).join(" · ")
                    }
                    EvidenceLinks {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        ids: card.peer.evidence_id ? [card.peer.evidence_id] : []
                        caption: qsTranslate("ReviewView", "View evidence · %1")
                        onRequested: id => {
                            if (dialog.current && dialog.backend.openEvidence(id))
                                dialog.close()
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        ActionButton {
                            quiet: true
                            compactFace: true
                            wrapLabel: true
                            glyph: "file"
                            visible: !!card.peer.report
                            text: qsTr("View report")
                            font.pointSize: Theme.smallPointSize
                            onClicked: {
                                if (dialog.backend.previewPeerReport(dialog.projectId, dialog.sessionId,
                                                                     card.peer.peer, card.peer.report))
                                    dialog.close()
                                else
                                    dialog.issue = qsTr("This report changed or is no longer shared.")
                            }
                        }
                        ActionButton {
                            quiet: true
                            compactFace: true
                            wrapLabel: true
                            glyph: "forward"
                            objectName: "openPeer:" + card.peer.peer
                            text: qsTr("Open chat")
                            font.pointSize: Theme.smallPointSize
                            onClicked: dialog.backend.selectSession(dialog.projectId, card.peer.sessionId)
                        }
                        Item { Layout.fillWidth: true }
                    }
                }
            }
            Detail {
                visible: !!dialog.issue
                text: dialog.issue
                color: Theme.text
            }
        }
    }
    footer: RowLayout {
        spacing: Theme.spaceSmall
        ActionButton {
            objectName: "openCollaboration"
            compactFace: true
            quiet: true
            wrapLabel: true
            Layout.leftMargin: Theme.dialogPadding
            Layout.minimumWidth: 0
            font.pointSize: Theme.smallPointSize
            text: qsTranslate("CollaborationDialog", "Cross-machine collaboration")
            checked: !!dialog.backend.activeProject.collaboration
            onClicked: {
                dialog.close()
                dialog.collaborationRequested()
            }
        }
        Item { Layout.fillWidth: true }
        ActionButton {
            compactFace: true
            text: qsTranslate("ModelSettings", "Cancel")
            font.pointSize: Theme.smallPointSize
            Layout.topMargin: Theme.spaceMedium
            Layout.bottomMargin: Theme.spaceMedium
            onClicked: dialog.close()
        }
        ActionButton {
            id: saveButton
            objectName: "saveCoordination"
            compactFace: true
            primary: true
            text: qsTranslate("ModelSettings", "Save")
            font.pointSize: Theme.smallPointSize
            Layout.topMargin: Theme.spaceMedium
            Layout.bottomMargin: Theme.spaceMedium
            Layout.rightMargin: Theme.dialogPadding
            enabled: dialog.current && !topic.inputMethodComposing
            onClicked: dialog.save()
        }
    }
}
