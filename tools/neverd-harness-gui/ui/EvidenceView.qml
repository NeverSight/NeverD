import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: view
    required property var backend
    readonly property var record: backend.evidence
    readonly property string displayText: {
        const text = record.text || ""
        const end = text.indexOf("\n")
        if ((record.offset || 0) === 0 && end > 0) {
            try {
                const header = JSON.parse(text.slice(0, end))
                if (header.revision === record.revision && (header.representation || header.address))
                    return text.slice(end + 1)
            } catch (error) { /* Ordinary source has no metadata line. */ }
        }
        return text
    }
    spacing: 10
    ChoiceField {
        id: objects
        Layout.fillWidth: true; textRole: "name"; valueRole: "id"
        model: view.backend.activeProject.objects || []
        Accessible.name: qsTr("Analysis object for evidence")
    }
    Field { id: query; objectName: "evidenceQuery"; Layout.fillWidth: true; placeholderText: qsTr("Function name or address, e.g. 0x140001000") }
    Flow {
        Layout.fillWidth: true; spacing: 6
        Repeater {
            model: [{id:"c",title:qsTr("Pseudocode")},{id:"disasm",title:qsTr("Disassembly")},{id:"xrefs",title:qsTr("Cross references")},{id:"cfg",title:qsTr("Control flow") }]
            // A view switch: quiet tool buttons, the shown view checked.
            ActionButton {
                required property var modelData
                objectName: "inspect_" + modelData.id
                quiet: true
                text: modelData.title
                checked: view.record.representation === modelData.id
                enabled: !view.backend.reviewBusy && !view.backend.evidenceBusy && !!objects.currentValue && query.text.trim().length > 0
                onClicked: view.backend.inspectObject(objects.currentValue, query.text, modelData.id)
            }
        }
    }
    Label {
        textFormat: Text.PlainText
        Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.secondary; font.pointSize: Theme.smallPointSize
        text: view.backend.evidenceBusy ? qsTr("Reading and saving evidence…") : view.record.id
              ? qsTr("%1 · %2\nAnalysis revision %3 · %4").arg(view.record.objectName).arg(view.record.address || view.record.tool).arg(view.record.revision || "—").arg(new Date(view.record.createdAt).toLocaleString(Qt.locale(), Locale.ShortFormat))
              : qsTr("Read a function, or click an evidence link in an answer.")
    }
    Label { textFormat: Text.PlainText; visible: !!view.record.issue; text: view.record.issue || ""; color: Theme.error; wrapMode: Text.Wrap; Layout.fillWidth: true }
    Flow {
        spacing: 6
        visible: !!view.record.id; Layout.fillWidth: true
        ActionButton { quiet: true; glyph: "plus"; text: qsTr("Attach as reference"); onClicked: view.backend.attachEvidence(view.record.id) }
        ActionButton { objectName: "openEvidenceInGui"; visible: !!view.record.hasWorkbenchLocation; quiet: true; glyph: "float"; glyphColor: Theme.workbenchInk; text: qsTr("Open in the NeverD workbench"); onClicked: view.backend.openEvidenceInGui(view.record.id) }
    }
    Label {
        visible: !!view.record.workbenchHint && !view.record.issue; Layout.fillWidth: true
        text: view.record.workbenchHint || ""
        textFormat: Text.PlainText; color: Theme.secondary; wrapMode: Text.Wrap
    }
    Label {
        visible: !!view.record.workbenches; Layout.fillWidth: true
        text: qsTr("Choose the workbench project for this build. The saved evidence stays in its original project.")
        textFormat: Text.PlainText; color: Theme.secondary; wrapMode: Text.Wrap
    }
    Repeater {
        model: view.record.workbenches || []
        ActionButton {
            required property int index
            required property string modelData
            text: modelData; Layout.fillWidth: true
            onClicked: view.backend.openEvidenceInGui(view.record.id, index)
        }
    }
    RowLayout {
        visible: !!view.record.hasWorkbenchLocation; Layout.fillWidth: true
        Field { id: rename; objectName: "proposedName"; property string evidenceId: ""; Layout.fillWidth: true; placeholderText: qsTr("New function name") }
        ActionButton {
            objectName: "proposeRename"
            text: qsTr("Propose rename")
            enabled: !view.backend.reviewBusy && !view.backend.evidenceBusy && rename.text.trim().length > 0
            onClicked: view.backend.proposeRename(view.record.id, rename.text)
        }
    }
    ScrollPane {
        Layout.fillWidth: true; Layout.fillHeight: true; clip: true; contentWidth: availableWidth
        MarkdownView {
            width: parent.width
            source: view.displayText
            markdown: false; font.family: "JetBrains Mono NL"
            canReference: true; canAskSide: true
            onReferenceRequested: text => view.backend.attachSelection(text, view.record.objectName + " · " + view.record.address)
            onSideQuestionRequested: text => view.backend.createSideChatFromSelection(text)
            onLinkRequested: link => view.backend.openTextLink(link)
        }
    }
    RowLayout {
        visible: !!view.record.id; Layout.fillWidth: true
        Label { textFormat: Text.PlainText; text: view.record.complete === false ? qsTr("Partially saved") : qsTr("Saved to the current project"); color: Theme.quiet; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
        ActionButton { visible: view.record.offset > 0; text: qsTr("Back to start"); onClicked: view.backend.openEvidence(view.record.id, 0) }
        ActionButton { visible: view.record.nextOffset >= 0; text: qsTr("Next page"); onClicked: view.backend.openEvidence(view.record.id, view.record.nextOffset) }
    }
    function syncRecord() {
        if (rename.evidenceId !== record.id) { rename.text = ""; rename.evidenceId = record.id || "" }
        if (!record.id) return
        objects.currentIndex = (backend.activeProject.objects || []).findIndex(o => o.id === record.objectId)
        query.text = record.address || ""
    }
    Component.onCompleted: syncRecord()
    Connections { target: view.backend; function onEvidenceChanged() { view.syncRecord() } }
}
