import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

Switch {
    id: toggle
    padding: 0
    indicator: Rectangle {
        implicitWidth: 40; implicitHeight: 23
        radius: height / 2
        color: toggle.checked ? Theme.primary : Theme.button
        border.width: 1
        border.color: toggle.visualFocus ? Theme.focusBorder : toggle.checked ? Theme.primaryBorder : Theme.inputBorder
        Rectangle {
            width: 17; height: 17
            x: 3 + toggle.visualPosition * (parent.width - width - 6)
            anchors.verticalCenter: parent.verticalCenter
            radius: width / 2
            color: toggle.checked ? Theme.primaryText : Theme.secondary
            Behavior on x {
                enabled: !toggle.down && Theme.motionAllowed
                NumberAnimation { duration: 110; easing.type: Easing.OutCubic }
            }
        }
    }
}
