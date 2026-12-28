pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Keep the complete relative path for Git, the tooltip and assistive
// technology. In a narrow rail read the filename first, then its parent.
ActionButton {
    id: file
    required property var entry
    property bool selected: checked
    property bool stacked: false
    readonly property int split: text.lastIndexOf("/")
    readonly property bool fitsInline: !folder.visible
        || names.width >= leaf.implicitWidth + names.columnSpacing + folder.implicitWidth
    readonly property bool pathClipped: leaf.truncated || folder.truncated
    readonly property string actionHint: (entry.available ? qsTranslate("GitPanel", "View diff")
        : qsTranslate("GitPanel", "Protected or unsupported file")) + " · " + text
    text: entry.path || ""
    hint: actionHint
    glyph: Theme.fileGlyph(text)
    glyphColor: Theme.highContrast && selected ? Theme.rowSelectedText : Theme.fileInk(glyph)
    contentItem: RowLayout {
        spacing: Theme.spaceSmall
        Icon {
            name: file.glyph
            color: file.enabled && file.entry.available ? file.glyphColor : Theme.disabledText
            layer.enabled: file.clipGlyph && GraphicsInfo.api === GraphicsInfo.Software
        }
        GridLayout {
            id: names
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            columns: file.stacked ? 1 : 2
            columnSpacing: Theme.spaceSmall
            rowSpacing: 0
            Text {
                id: leaf
                text: file.text.slice(file.split + 1)
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                font: file.font
                color: file.selected ? Theme.rowSelectedText : file.entry.available ? Theme.text : Theme.quiet
                elide: Text.ElideMiddle
                Layout.fillWidth: file.stacked || !folder.visible
                Layout.minimumWidth: 0
                // Give the name first claim on space but leave enough room
                // to distinguish same-name files in different folders.
                Layout.maximumWidth: Layout.fillWidth ? Infinity
                    : Math.max(0, parent.width - parent.columnSpacing - Math.min(folder.implicitWidth, 2.7 * Theme.baseMetrics.height))
            }
            Text {
                id: folder
                visible: file.split > 0
                text: file.split > 0 ? file.text.slice(0, file.split) : ""
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                font.pointSize: Theme.smallPointSize
                color: file.selected && Theme.highContrast ? Theme.rowSelectedText : Theme.secondary
                elide: file.stacked ? Text.ElideMiddle : Text.ElideLeft
                Layout.fillWidth: true
                Layout.preferredWidth: 0
                Layout.minimumWidth: 0
            }
        }
    }
}
