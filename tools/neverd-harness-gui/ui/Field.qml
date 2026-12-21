import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Keep the field edge neutral. Selection inside the text uses the workbench palette.
TextField {
    id: control
    color: enabled ? Theme.text : Theme.disabledText
    placeholderTextColor: Theme.quiet
    hoverEnabled: true
    selectByMouse: true
    padding: 4
    leftPadding: 10
    rightPadding: 10
    implicitHeight: Theme.controlHeight
    selectionColor: Theme.selection
    selectedTextColor: Theme.selectionText
    ContextMenu.menu: EditMenu { editor: control }
    background: Rectangle {
        radius: Theme.controlRadius
        color: control.enabled ? Theme.raised : Theme.controlDisabled
        border.width: 1
        border.color: Theme.fieldEdge(control.activeFocus, control.enabled && control.hovered)
    }
}
