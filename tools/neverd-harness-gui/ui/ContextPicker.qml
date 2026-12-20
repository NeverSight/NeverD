import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Dialog {
    id: picker
    required property var backend
    required property string previewLabel
    property bool side: false
    signal addObjectRequested()
    parent: Overlay.overlay; anchors.centerIn: parent
    width: Math.min(560, parent.width - 48)
    height: Math.min(implicitHeight, parent.height - 48)
    modal: true
    horizontalPadding: 0
    topPadding: Theme.spaceSmall
    bottomPadding: Theme.dialogPadding
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetHeading { glyph: "link"; ink: Theme.resultInk; text: qsTr("Add analysis context") }
    onOpened: {
        form.scrollToStart()
        if (objects.count) address.forceActiveFocus()
    }
    contentItem: FormScrollView {
        id: form
        ColumnLayout {
            width: parent.width
            spacing: Theme.spaceMedium
            Label {
                textFormat: Text.PlainText
                visible: objects.count > 0 || (!picker.previewLabel && !picker.backend.evidence.id)
                text: objects.count ? qsTr("Reference an object, function or address in the current project. You can review and remove references before sending.")
                                    : qsTranslate("SidePanel", "Add an analysis object to the project first.")
                color: Theme.secondary
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            ActionButton {
                objectName: "addContextObject"
                visible: !objects.count
                glyph: "file_load"
                glyphColor: Theme.activityInk
                text: qsTranslate("Main", "Add analysis object…")
                Layout.maximumWidth: form.availableWidth
                onClicked: picker.addObjectRequested()
            }
            ChoiceField {
                id: objects
                visible: count > 0
                Layout.fillWidth: true
                model: picker.backend.activeProject.objects || []
                textRole: "name"
                valueRole: "id"
                Accessible.name: qsTranslate("SidePanel", "Analysis objects in the current project")
            }
            Field {
                id: address
                visible: objects.visible
                Layout.fillWidth: true
                placeholderText: qsTr("Function name or address (leave empty for the whole object)")
            }
            ActionButton {
                objectName: "attachContextObject"
                visible: objects.visible
                text: qsTr("Add object or function reference")
                primary: true
                compactFace: true
                enabled: !!objects.currentValue
                Layout.maximumWidth: form.availableWidth
                onClicked: { picker.backend.attachObjectReference(objects.currentValue, address.text, picker.side); picker.close() }
            }
            ActionButton {
                visible: !!picker.backend.evidence.id
                glyph: "link"
                glyphColor: Theme.resultInk
                text: qsTr("Attach the evidence being viewed")
                compactFace: true
                Layout.maximumWidth: form.availableWidth
                onClicked: { picker.backend.attachEvidence(picker.backend.evidence.id, picker.side); picker.close() }
            }
            ActionButton {
                visible: !!picker.previewLabel
                glyph: "file"
                glyphColor: Theme.activityInk
                text: qsTr("Attach the current file: %1").arg(picker.previewLabel)
                compactFace: true
                Layout.maximumWidth: form.availableWidth
                elideMode: Text.ElideMiddle
                onClicked: { picker.backend.attachPreview(picker.side); picker.close() }
            }
            Label { textFormat: Text.PlainText; text: qsTr("You can also select text in the conversation or in pseudocode, then right-click to attach it as a reference or start a side chat."); color: Theme.quiet; wrapMode: Text.Wrap; Layout.fillWidth: true; font.pointSize: Theme.smallPointSize }
        }
    }
    footer: RowLayout {
        Item { Layout.fillWidth: true }
        ActionButton {
            text: qsTr("Close")
            compactFace: true
            Layout.rightMargin: Theme.dialogPadding
            Layout.bottomMargin: Theme.dialogPadding - Theme.spaceTiny
            onClicked: picker.close()
        }
    }
}
