import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// A check box: a 16-pixel box 8 from its label, the main button's contrast
// while checked. The box leads the label: at the right in a
// right-to-left layout.
CheckBox {
    id: control
    spacing: 8
    padding: 2
    hoverEnabled: true
    indicator: Rectangle {
        x: control.mirrored ? control.width - width - control.rightPadding : control.leftPadding
        y: Math.round((control.height - height) / 2)
        width: 16; height: 16; radius: Theme.checkRadius
        // Hovering the label acknowledges the same target as the box.
        // Never preview a tick before the user commits the change.
        readonly property bool over: control.enabled && control.hovered
        color: control.checked ? (control.down ? Theme.primaryPressed
                                 : over ? Theme.primaryHover : Theme.checkBoxChecked)
             : over && !control.down && !Theme.highContrast ? Theme.buttonHover : Theme.checkBox
        border.width: 1
        border.color: control.visualFocus || (over && Theme.highContrast) ? Theme.focusBorder
                    : control.checked ? Theme.checkBoxCheckedBorder
                    : over ? Theme.secondary : Theme.checkBoxBorder
        opacity: control.enabled ? 1 : 0.4
        Icon {
            anchors.centerIn: parent
            width: 12; height: 12
            visible: control.checked
            name: "check"
            color: Theme.primaryText
        }
    }
    contentItem: Text {
        textFormat: Text.PlainText
        leftPadding: control.mirrored ? 0 : control.indicator.width + control.spacing
        rightPadding: control.mirrored ? control.indicator.width + control.spacing : 0
        text: control.text
        font: control.font
        color: control.enabled ? Theme.text : Theme.disabledText
        horizontalAlignment: Text.AlignLeft
        verticalAlignment: Text.AlignVCenter
        wrapMode: Text.Wrap
    }
}
