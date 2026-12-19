import QtQuick
import QtQuick.Controls.Basic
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
    contentItem: Text {
        textFormat: Text.PlainText
        text: item.text
        font: item.font
        color: !item.enabled ? Theme.disabledText : item.lit ? Theme.menuSelectionText : Theme.menuText
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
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
