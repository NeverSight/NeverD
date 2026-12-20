import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

MenuItem {
    id: item
    // Hidden items collapse instead of leaving an empty row.
    implicitHeight: visible ? Math.max(Theme.rowHeight - 2, contentItem.implicitHeight + 8) : 0
    leftPadding: 10
    rightPadding: 24
    topPadding: 4
    bottomPadding: 4
    readonly property bool lit: item.highlighted && item.enabled
    property string keyHint: ""
    Accessible.description: keyHint
    contentItem: RowLayout {
        spacing: item.checkable ? Theme.spaceSmall : Theme.spaceMedium
        Icon {
            visible: item.checkable
            opacity: item.checked ? 1 : 0
            name: "check"
            color: item.lit ? Theme.menuSelectionText : Theme.activityInk
        }
        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            textFormat: Text.PlainText
            text: item.text
            font: item.font
            color: !item.enabled ? Theme.disabledText : item.lit ? Theme.menuSelectionText : Theme.menuText
            elide: Text.ElideRight
            ThemedToolTip { visible: item.hovered && parent.truncated; text: item.text }
        }
        Text {
            visible: item.keyHint.length > 0
            textFormat: Text.PlainText
            text: item.keyHint
            font.pointSize: Theme.smallPointSize
            color: !item.enabled ? Theme.disabledText : item.lit ? Theme.menuSelectionText : Theme.quiet
        }
    }
    indicator: null
    arrow: null
    background: Rectangle {
        radius: Theme.toolRadius
        color: item.lit || item.down ? Theme.menuSelection : "transparent"
        border.width: Theme.highContrast && (item.lit || item.down) ? 1 : 0
        border.color: Theme.menuSelectionBorder
    }
}
