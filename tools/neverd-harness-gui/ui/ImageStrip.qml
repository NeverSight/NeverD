pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Only references cross the workspace stream. Decode bounded thumbnails on
// demand and load the larger image only while the viewer is open.
Item {
    id: strip
    property var references: []
    property string rootPath: ""
    property bool removable: false
    signal removeRequested(int index)
    signal reuseRequested(var reference)
    readonly property var images: (references || []).map((ref, i) => ({ref, i}))
        .filter(item => item.ref.kind === "image")
    visible: images.length > 0
    implicitHeight: visible ? (removable ? 78 : 120) : 0
    function preview(ref, thumbnail) {
        return ref && typeof imageInput !== "undefined"
            ? imageInput.preview(rootPath, ref, thumbnail) : null
    }
    onRootPathChanged: if (viewer?.visible) viewer.close()
    ListView {
        id: list
        anchors.fill: parent
        clip: true
        orientation: ListView.Horizontal
        layoutDirection: strip.removable ? Qt.LeftToRight : Qt.RightToLeft
        spacing: 8
        model: strip.removable ? strip.images : strip.images.slice().reverse()
        onCountChanged: if (strip.removable) Qt.callLater(positionViewAtEnd)
        ScrollBar.horizontal: ThemedScrollBar {}
        delegate: Rectangle {
            id: thumb
            required property var modelData
            property var ref: modelData.ref
            width: strip.removable ? 86 : Math.min(180, list.width)
            height: list.height - 6
            radius: Theme.controlRadius
            color: Theme.fieldPaper
            border.color: Theme.inputLine
            AttachmentPreview {
                id: picture
                anchors.fill: parent
                anchors.margins: 4
                request: strip.preview(thumb.ref, true)
            }
            Label {
                visible: !picture.loading && !picture.ready
                textFormat: Text.PlainText
                anchors.centerIn: parent
                color: Theme.secondary
                text: qsTr("Unavailable")
                font.pointSize: Theme.smallPointSize
            }
            AbstractButton {
                id: openButton
                objectName: "imagePreview:" + thumb.modelData.i
                anchors.fill: parent
                enabled: picture.ready
                Accessible.name: qsTr("View image") + " · " + thumb.ref.title
                background: Rectangle {
                    color: "transparent"
                    radius: thumb.radius
                    border.color: openButton.visualFocus ? Theme.focusBorder : "transparent"
                }
                onClicked: {
                    viewer.ref = thumb.ref
                    viewer.scaleFactor = 1
                    viewer.open()
                }
                ThemedToolTip {
                    visible: openButton.hovered
                    text: thumb.ref.title + " · " + thumb.ref.width + " × " + thumb.ref.height
                }
            }
            ActionButton {
                objectName: "removeImage:" + thumb.modelData.i
                anchors.top: parent.top
                anchors.right: parent.right
                anchors.margins: 2
                visible: strip.removable
                width: 24
                height: 24
                round: true
                glyph: "close"
                hint: qsTr("Remove image")
                background: Rectangle { radius: 12; color: Theme.composerActive }
                onClicked: strip.removeRequested(thumb.modelData.i)
            }
        }
    }
    Popup {
        id: viewer
        property var ref: null
        property real scaleFactor: 1
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(parent ? parent.width - 40 : 800, 1440)
        height: Math.min(parent ? parent.height - 40 : 600, 1100)
        modal: true
        focus: true
        padding: 12
        onClosed: ref = null
        background: Rectangle { color: Theme.surface; radius: Theme.radius; border.color: Theme.inputLine }
        ColumnLayout {
            anchors.fill: parent
            RowLayout {
                Layout.fillWidth: true
                Label {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    elide: Text.ElideMiddle
                    color: Theme.text
                    text: viewer.ref ? viewer.ref.title + "   " + viewer.ref.width + " × " + viewer.ref.height : ""
                }
                ActionButton {
                    visible: !strip.removable
                    enabled: fullImage.ready
                    text: qsTr("Attach again")
                    onClicked: { strip.reuseRequested(viewer.ref); viewer.close() }
                }
                ActionButton { text: "−"; enabled: viewer.scaleFactor > 1; onClicked: viewport.zoom(0.8) }
                ActionButton { text: qsTr("Fit"); onClicked: viewport.zoom(0) }
                ActionButton { text: "+"; enabled: viewer.scaleFactor < 8; onClicked: viewport.zoom(1.25) }
                ActionButton { glyph: "close"; hint: qsTr("Close"); onClicked: viewer.close() }
            }
            Flickable {
                id: viewport
                objectName: "imageViewer"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                contentWidth: width * viewer.scaleFactor
                contentHeight: height * viewer.scaleFactor
                function zoom(by, x = width / 2, y = height / 2) {
                    const old = viewer.scaleFactor
                    const scale = Math.max(1, Math.min(8, by * old))
                    const dx = (contentX + x) * scale / old - x
                    const dy = (contentY + y) * scale / old - y
                    viewer.scaleFactor = scale
                    contentX = Math.max(0, Math.min(dx, width * (scale - 1)))
                    contentY = Math.max(0, Math.min(dy, height * (scale - 1)))
                }
                AttachmentPreview {
                    id: fullImage
                    objectName: "attachmentViewerImage"
                    width: viewport.contentWidth
                    height: viewport.contentHeight
                    request: strip.preview(viewer.ref, false)
                }
                Label {
                    objectName: "imagePreviewUnavailable"
                    anchors.centerIn: parent
                    visible: !fullImage.loading && !fullImage.ready
                    textFormat: Text.PlainText
                    color: Theme.secondary
                    text: qsTr("Unavailable")
                }
                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.NoButton
                    onWheel: wheel => viewport.zoom(wheel.angleDelta.y > 0 ? 1.2 : 1 / 1.2, wheel.x, wheel.y)
                }
            }
        }
    }
}
