import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

SheetDialog {
    id: picker
    required property var backend
    required property string previewLabel
    property bool side: false
    signal addObjectRequested()
    parent: Overlay.overlay
    width: Math.min(560, parent.width - 48)
    height: Math.min(implicitHeight, parent.height - 48)
    modal: true
    focus: true
    horizontalPadding: 0
    topPadding: Theme.spaceSmall
    bottomPadding: Theme.dialogPadding
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetBar {
        glyph: "link"
        ink: Theme.resultInk
        text: qsTr("Add analysis context")
        closeName: "closeContextPicker"
        onDismissed: picker.close()
    }
    onOpened: {
        form.scrollToStart()
        if (objects.count) address.forceActiveFocus(Qt.ShortcutFocusReason)
        else addObject.forceActiveFocus(Qt.ShortcutFocusReason)
    }

    // Share the fields' text inset and the whole row for hover and focus.
    component ContextAction: ActionButton {
        Layout.fillWidth: true
        leftPadding: address.leftPadding
        rightPadding: address.rightPadding
        clipGlyph: Theme.clipsGlyph(this, form.contentItem)
    }

    contentItem: FormScrollView {
        id: form
        // Lines above the focus can reflow without changing the viewport height.
        onContentHeightChanged: if (activeFocus) Qt.callLater(revealFocus)
        ColumnLayout {
            width: parent.width
            spacing: Theme.spaceSmall
            Label {
                textFormat: Text.PlainText
                visible: objects.count > 0 || (!picker.previewLabel && !picker.backend.evidence.id)
                text: objects.count ? qsTr("Reference an object, function or address in the current project. You can review and remove references before sending.")
                                    : qsTranslate("SidePanel", "Add an analysis object to the project first.")
                color: Theme.secondary
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            ContextAction {
                id: addObject
                objectName: "addContextObject"
                visible: !objects.count
                glyph: "file_load"
                glyphColor: Theme.activityInk
                text: qsTranslate("Main", "Add analysis object…")
                wrapLabel: true
                onClicked: picker.addObjectRequested()
            }
            ChoiceField {
                id: objects
                visible: count > 0
                Layout.fillWidth: true
                model: picker.backend.activeProject.objects || []
                elide: Text.ElideMiddle
                textRole: "name"
                valueRole: "id"
                Accessible.name: qsTranslate("SidePanel", "Analysis objects in the current project")
                ThemedToolTip {
                    visible: objects.visualFocus && !objects.hovered && !objects.popup.visible && !!text
                    text: objects.clippedHint
                }
            }
            Field {
                id: address
                Accessible.name: placeholderText
                visible: objects.visible
                Layout.fillWidth: true
                placeholderText: qsTr("Function name or address (leave empty for the whole object)")
            }
            ActionButton {
                objectName: "attachContextObject"
                visible: objects.visible
                text: qsTr("Add object or function reference")
                primary: true
                wrapLabel: true
                topPadding: Theme.spaceSmall
                bottomPadding: Theme.spaceSmall
                compactFace: true
                enabled: !!objects.currentValue
                Layout.maximumWidth: form.availableWidth
                onClicked: { picker.backend.attachObjectReference(objects.currentValue, address.text, picker.side); picker.close() }
            }
            ContextAction {
                visible: !!picker.backend.evidence.id
                glyph: "link"
                glyphColor: Theme.resultInk
                text: qsTr("Attach the evidence being viewed")
                wrapLabel: true
                onClicked: { picker.backend.attachEvidence(picker.backend.evidence.id, picker.side); picker.close() }
            }
            ContextAction {
                visible: !!picker.previewLabel
                glyph: Theme.fileGlyph(picker.backend.previewTitle)
                glyphColor: Theme.fileInk(glyph)
                text: qsTr("Attach the current file: %1").arg(picker.previewLabel)
                pathHint: true
                hint: picker.previewLabel
                hintLeaf: picker.backend.previewTitle
                Accessible.name: text
                elideMode: Text.ElideMiddle
                onClicked: { picker.backend.attachPreview(picker.side); picker.close() }
            }
            Label {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceSmall
                textFormat: Text.PlainText
                text: qsTr("You can also select text in the conversation or in pseudocode, then right-click to attach it as a reference or start a side chat.")
                color: Theme.quiet
                wrapMode: Text.Wrap
                font.pointSize: Theme.smallPointSize
            }
        }
    }
}
