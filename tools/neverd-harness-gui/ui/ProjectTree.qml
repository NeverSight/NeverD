pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ScrollList {
    id: fileList
    required property var backend
    required property string currentPath
    signal fileRequested(string path)
    // Only the opted-in editor supplies a status snapshot. The conversation
    // file picker is deliberately independent of Git and its trust state.
    property var status: null
    property bool busy: false
    signal diffRequested(string path, bool staged)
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
        readonly property var change: modelData.directory ? null : fileList.status?.get(modelData.path)
        readonly property int trailing: markers.width + Theme.spaceSmall
        leftPadding: mirrored ? trailing : indent + 20
        rightPadding: mirrored ? indent + 20 : trailing
        Loader {
            id: markers
            anchors.right: parent.right
            anchors.rightMargin: Theme.spaceTiny
            anchors.verticalCenter: parent.verticalCenter
            active: !!fileRow.change
            sourceComponent: Row {
                ActionButton {
                    objectName: "fileStaged:" + fileRow.change.path
                    visible: fileRow.change.staged
                    enabled: !fileList.busy
                    implicitHeight: Theme.navigationHeight
                    implicitWidth: Theme.iconFaceSize + Theme.spaceTiny
                    glyph: "check"
                    glyphColor: Theme.resultInk
                    clipGlyph: fileRow.clipGlyph
                    hint: qsTranslate("GitPanel", "View diff") + " · " + qsTranslate("GitPanel", "Staged")
                    onClicked: fileList.diffRequested(fileRow.change.path, true)
                }
                ActionButton {
                    id: mark
                    objectName: "fileStatus:" + fileRow.change.path
                    visible: !!fileRow.change.status
                    enabled: !fileList.busy
                    implicitHeight: Theme.navigationHeight
                    implicitWidth: Theme.iconFaceSize + Theme.spaceTiny
                    quiet: true
                    padding: 0
                    text: fileRow.change.status || ""
                    hint: qsTranslate("GitPanel", "View diff") + " · " + qsTranslate("GitPanel", "Changes")
                    contentItem: Label {
                        text: mark.text
                        textFormat: Text.PlainText
                        font.family: "JetBrains Mono NL"
                        font.pointSize: Theme.smallPointSize
                        color: !mark.enabled ? Theme.disabledText : text === "?" ? Theme.resultInk : Theme.attention
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    onClicked: fileList.diffRequested(fileRow.change.path, false)
                }
            }
        }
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
