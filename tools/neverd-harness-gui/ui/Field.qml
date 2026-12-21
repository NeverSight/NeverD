import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Keep the field edge neutral. Selection inside the text uses the workbench palette.
TextField {
    id: control
    color: !enabled ? Theme.disabledText : activeFocus ? Theme.emphasis : Theme.text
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
    background: InputSurface {
        focused: control.activeFocus
        hovered: control.enabled && control.hovered
    }
}
