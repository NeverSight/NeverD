import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ScrollList {
    id: fileList
    required property var backend
    required property string currentPath
    signal fileRequested(string path)
    // Classify listed names only; detect contents when explicitly opened.
    readonly property MarkdownDocument tools: MarkdownDocument {}
    Layout.fillWidth: true
    Layout.fillHeight: true
    clip: true
    model: fileList.backend.files
    // A quick-open result may be outside the instantiated rows.
    // Follow a new preview once, not folder refreshes or scrolling.
    readonly property string previewed: visible ? fileList.currentPath : ""
    onPreviewedChanged: if (previewed) Qt.callLater(revealPreview)
    function revealPreview() {
        if (!previewed) return
        const index = model.findIndex(file => file.path === previewed)
        if (index < 0) return
        stopWheel()
        positionViewAtIndex(index, ListView.Contain)
    }
    delegate: ActionButton {
        required property var modelData
        x: mirrored ? fileList.bar.width : 0
        width: fileList.width - fileList.bar.width
        id: fileRow
        objectName: "fileRow:" + modelData.name
        implicitHeight: Theme.navigationHeight
        readonly property int indent: Theme.spaceSmall + modelData.depth * 14
        readonly property string kind: modelData.directory ? "" : fileList.tools.fileLanguage(modelData.name, "")
        text: modelData.name
        checked: !modelData.directory && fileList.currentPath === modelData.path
        glyph: modelData.directory ? (modelData.expanded ? "open" : "folder")
             : Theme.fileGlyph(kind)
        elideMode: Text.ElideMiddle
        glyphColor: Theme.fileInk(glyph)
        clipGlyph: Theme.clipsGlyph(fileRow, fileList)
        hint: modelData.path
        leftPadding: mirrored ? Theme.spaceSmall : indent + 20
        rightPadding: mirrored ? indent + 20 : Theme.spaceSmall
        Icon {
            visible: fileRow.modelData.directory
            anchors.verticalCenter: parent.verticalCenter
            anchors.left: parent.left
            anchors.leftMargin: fileRow.indent
            name: fileRow.modelData.expanded ? "chevron_down" : "chevron_right"
            color: Theme.quiet
        }
        onClicked: modelData.directory ? fileList.backend.toggleDirectory(modelData.path) : fileList.fileRequested(modelData.path)
    }
    PaneHint {
        visible: fileList.count === 0
        anchors.centerIn: parent
        width: parent.width
        glyph: "folder"
        text: qsTranslate("SidePanel", "The project folder has no files yet.\nNotes, scripts and reports appear here.")
    }
}
