import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Keep the original target even if the list is refreshed while typing.
SheetDialog {
    id: dialog
    required property var backend
    property string projectId
    property string sessionId
    property string sideChatId
    property string projectName
    property string initialText

    function begin(project, session, side, title, suggestion = "") {
        projectId = project
        sessionId = session
        sideChatId = side
        projectName = backend.projects.find(item => item.id === project)?.name || ""
        initialText = suggestion.trim() || title
        open()
    }
    function save() {
        if (saveButton.enabled && backend.renameSession(projectId, sessionId, sideChatId, name.text))
            close()
    }
    moveHandle: heading
    width: Math.min(Math.max(440, 24 * Theme.baseMetrics.height), parent.width - 48)
    padding: Theme.spaceMedium
    modal: true
    focus: true
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    onOpened: {
        name.text = initialText
        name.forceActiveFocus(Qt.ShortcutFocusReason)
        name.selectAll()
    }
    contentItem: ColumnLayout {
        spacing: Theme.spaceSmall
        SheetHeading {
            id: heading
            glyph: "edit"
            ink: Theme.workspaceInk(glyph)
            padding: 0
            text: qsTranslate("Main", "Rename conversation")
            Layout.fillWidth: true
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            Icon {
                name: dialog.sideChatId ? "comment" : "folder"
                color: dialog.sideChatId ? Theme.chrome("RowIconNavigation") : Theme.folderInk
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: dialog.projectName + (dialog.sideChatId ? "  /  " + qsTranslate("Main", "Side chat") : "")
                font.pointSize: Theme.smallPointSize
                color: Theme.secondary
                elide: Text.ElideMiddle
            }
            Label {
                textFormat: Text.PlainText
                text: name.length + " / " + dialog.backend.chatNameLimit
                color: name.tooLong ? Theme.text : Theme.quiet
                font.pointSize: Theme.smallPointSize
            }
        }
        Field {
            id: name
            objectName: "chatNameField"
            Layout.fillWidth: true
            Layout.topMargin: Theme.spaceTiny
            Accessible.name: heading.text
            readonly property bool tooLong: length > dialog.backend.chatNameLimit
            onAccepted: dialog.save()
        }
        RowLayout {
            Layout.alignment: Qt.AlignRight
            Layout.topMargin: Theme.spaceTiny
            spacing: 6
            uniformCellSizes: true
            ActionButton {
                compactFace: true
                font.pointSize: Theme.smallPointSize
                text: qsTranslate("Main", "Cancel")
                onClicked: dialog.close()
            }
            ActionButton {
                id: saveButton
                objectName: "saveChatName"
                primary: true
                compactFace: true
                font.pointSize: Theme.smallPointSize
                text: qsTranslate("ModelSettings", "Save")
                enabled: !name.inputMethodComposing && !name.tooLong && !!name.text.trim()
                onClicked: dialog.save()
            }
        }
    }
}
