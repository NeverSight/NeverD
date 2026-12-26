import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// A multiline draft in a form. Keep the chat's text selection on the
// same quiet paper as short fields; only high contrast needs a focus ring.
TextArea {
    id: note
    property ActionButton saveAction: null
    readonly property string saveHint: Qt.platform.os === "osx" ? "⌘↵" : "Ctrl+↵"

    Accessible.name: placeholderText
    textFormat: TextEdit.PlainText
    wrapMode: TextEdit.Wrap
    selectByMouse: true
    hoverEnabled: true
    padding: Theme.spaceSmall + Theme.spaceTiny
    color: enabled ? Theme.text : Theme.disabledText
    placeholderTextColor: enabled ? Theme.quiet : Theme.disabledText
    selectionColor: Theme.passageSelection
    selectedTextColor: Theme.passageSelectionText
    ContextMenu.menu: EditMenu { editor: note }
    background: InputSurface {
        focused: note.activeFocus
        hovered: note.enabled && !note.readOnly && note.hovered
    }

    // Opt in only for a local save. Typing in an objective or assignment
    // must never start a task, and the input method owns composition.
    Keys.onPressed: event => {
        if (!saveAction || readOnly || inputMethodComposing) return
        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                && (event.modifiers & ~Qt.KeypadModifier) === Qt.ControlModifier) {
            event.accepted = true
            if (!event.isAutoRepeat && saveAction.visible && saveAction.enabled)
                saveAction.click()
        }
    }
}
