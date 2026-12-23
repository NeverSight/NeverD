pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Keep the destination visible. Only elide a name if even the last
// component cannot fit. Earlier folders remain accessible in the menu.
Item {
    id: trail
    objectName: "pickerTrail"
    required property var parts
    signal browse(string path)
    signal editPath()

    implicitHeight: Theme.rowHeight
    readonly property int first: {
        let remaining = width - edit.width
        let start = parts.length
        while (start > 0) {
            const name = parts[start - 1].title
            const needed = Math.max(Theme.rowHeight, Math.ceil(Theme.baseMetrics.advanceWidth(name)) + 14)
            const earlier = start > 1 ? Theme.rowHeight + Theme.iconSize : 0
            if (start < parts.length && needed + earlier > remaining) break
            remaining -= needed + Theme.iconSize
            --start
        }
        return start
    }
    MouseArea {
        anchors.fill: parent
        onClicked: trail.editPath()
    }
    RowLayout {
        anchors.fill: parent
        spacing: 0
        ActionButton {
            id: earlier
            objectName: "pickerAncestors"
            visible: trail.first > 0
            glyph: "more"
            hint: qsTranslate("PathDialog", "Parent folder")
            onClicked: parents.popup(earlier, 0, earlier.height)
            ThemedMenu {
                id: parents
                Instantiator {
                    model: trail.first
                    delegate: ThemedMenuItem {
                        required property int index
                        readonly property var part: trail.parts[trail.first - index - 1]
                        text: part?.title ?? ""
                        glyph: "folder"
                        onTriggered: trail.browse(part.path)
                    }
                    onObjectAdded: (index, item) => parents.insertItem(index, item)
                    onObjectRemoved: (index, item) => parents.removeItem(item)
                }
            }
        }
        Repeater {
            model: trail.parts.slice(trail.first)
            delegate: RowLayout {
                id: part
                required property int index
                required property var modelData
                readonly property bool current: index + trail.first === trail.parts.length - 1
                spacing: 0
                // Only the destination may shrink. Never slide the pencil
                // out of the trail and over Show hidden files.
                Layout.fillWidth: current
                Layout.maximumWidth: implicitWidth
                Layout.minimumWidth: 0
                Icon {
                    name: "chevron_right"
                    visible: part.index + trail.first > 0
                    color: Theme.quiet
                }
                ActionButton {
                    objectName: "pickerCrumb:" + part.modelData.title
                    Layout.minimumWidth: 0
                    Layout.fillWidth: true
                    quiet: true
                    leftPadding: 6
                    rightPadding: 6
                    text: part.modelData.title
                    font.pointSize: Theme.smallPointSize
                    font.weight: part.current ? Font.Medium : Font.Normal
                    elideMode: Text.ElideMiddle
                    hint: part.modelData.path
                    pathHint: true
                    onClicked: part.current ? trail.editPath() : trail.browse(part.modelData.path)
                }
            }
        }
        Item { Layout.fillWidth: true; Layout.preferredWidth: 1 }
        ActionButton {
            id: edit
            objectName: "pickerPathEdit"
            groupedTool: true
            glyph: "edit"
            glyphColor: Theme.activityInk
            hint: qsTranslate("PathDialog", "Folder path")
            onClicked: trail.editPath()
        }
    }
}
