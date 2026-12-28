import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

ActionButton {
    id: button
    property bool side: false
    signal contextRequested()
    groupedTool: true
    glyph: "plus"
    hint: qsTr("Add images or context")
    onClicked: menu.popup()
    ThemedMenu {
        id: menu
        ThemedMenuItem {
            objectName: "attachImages"
            text: qsTr("Add images…")
            enabled: typeof imageInput !== "undefined"
            onTriggered: picker.open()
        }
        ThemedMenuItem {
            text: qsTr("Add context…")
            keyHint: "@"
            onTriggered: button.contextRequested()
        }
    }
    PathDialog {
        id: picker
        objectName: "imageFileDialog"
        fileMode: PathDialog.OpenFiles
        title: qsTr("Add images")
        nameFilters: [qsTr("Images (*.png *.jpg *.jpeg *.webp *.gif *.bmp)")]
        onAccepted: imageInput.files(selectedFiles, button.side)
    }
}
