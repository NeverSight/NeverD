import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

ComboBox {
    id: control
    // `quiet` shows the choice as a tool button does: no field around it
    // until the pointer is on it, for a picker inside another surface.
    property bool quiet: false
    wheelEnabled: false
    // The width that shows the longest choice whole, for a picker beside
    // its label: a fixed width cut a longer language's choices.
    readonly property int fittingWidth: {
        let widest = 0
        for (let i = 0; i < count; ++i)
            widest = Math.max(widest, choiceMetrics.advanceWidth(textAt(i)))
        return Math.ceil(widest) + leftPadding + rightPadding + 2
    }
    FontMetrics { id: choiceMetrics; font: control.font }
    implicitHeight: quiet ? Theme.rowHeight : Theme.controlHeight
    implicitWidth: 160
    // Match adjacent text tools without reducing the clickable area.
    topInset: quiet ? Theme.spaceTiny : 0
    bottomInset: topInset
    leftPadding: mirrored ? 28 : 10
    rightPadding: mirrored ? 10 : 28
    contentItem: Text {
        text: control.displayText
        textFormat: Text.PlainText
        color: !control.enabled ? Theme.disabledText
             : control.quiet && !control.hovered && !control.popup.visible ? Theme.secondary : Theme.text
        font: control.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    background: Rectangle {
        radius: control.quiet ? Theme.toolRadius : Theme.controlRadius
        color: control.quiet ? (control.hovered || control.popup.visible ? Theme.hover : "transparent")
             : control.enabled ? Theme.raised : Theme.controlDisabled
        Behavior on color { ColorAnimation { duration: 110 } }
        border.width: control.quiet && !control.visualFocus
                      && !(Theme.highContrast && (control.hovered || control.popup.visible)) ? 0 : 1
        border.color: control.quiet ? (control.visualFocus ? Theme.focusBorder : Theme.toolHoverBorder)
                    : Theme.fieldEdge(control.activeFocus || control.popup.visible, control.enabled && control.hovered)
    }
    indicator: Icon {
        name: "chevron_down"
        x: control.mirrored ? 8 : control.width - width - 8
        y: Math.round((control.height - height) / 2)
        width: 16
        height: 16
        color: !control.enabled ? Theme.disabledText
             : control.popup.visible || (control.hovered && !control.quiet) ? Theme.activityInk : Theme.quiet
    }
    delegate: ItemDelegate {
        required property var modelData
        required property int index
        width: ListView.view ? ListView.view.width : control.width - 8
        implicitHeight: Theme.navigationHeight
        hoverEnabled: true
        // Basic's default vertical padding would leave only a few pixels
        // for the line of text in these compact rows.
        padding: 0
        readonly property int gutter: ListView.view?.contentHeight > ListView.view?.height ? ListView.view.bar.width : 0
        leftPadding: Theme.spaceSmall + (mirrored ? gutter : 0)
        rightPadding: Theme.spaceSmall + (mirrored ? 0 : gutter)
        text: control.textRole ? modelData[control.textRole] : modelData
        highlighted: control.highlightedIndex === index
        contentItem: Text { text: parent.text; textFormat: Text.PlainText; color: parent.highlighted ? Theme.menuSelectionText : Theme.menuText; font: control.font; verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight }
        background: Rectangle {
            radius: Theme.controlRadius - control.popup.padding
            color: parent.highlighted ? Theme.menuSelection : "transparent"
            border.width: Theme.highContrast && parent.highlighted ? 1 : 0
            border.color: Theme.menuSelectionBorder
        }
    }
    popup: Popup {
        margins: Theme.spaceTiny
        y: control.height + 4
        // A quiet picker is only as wide as its choice; its list is as wide
        // as a menu.
        width: Math.max(control.width, control.quiet ? 220 : 0)
        padding: 4
        implicitHeight: contentItem.implicitHeight + 8
        background: Surface {
            glass: true
            radius: Theme.controlRadius
            border.color: Theme.pickerEdge
        }
        contentItem: ScrollList {
            clip: true
            implicitHeight: Math.min(contentHeight, 280)
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
        }
    }
}
