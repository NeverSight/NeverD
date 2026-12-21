import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Both drafts share one face. Only keyboard navigation needs the stronger
// form edge: clicking to type already puts a caret in the text.
Rectangle {
    required property TextArea editor
    readonly property bool keyboard: editor.focusReason === Qt.TabFocusReason
                                     || editor.focusReason === Qt.BacktabFocusReason
                                     || editor.focusReason === Qt.ShortcutFocusReason
    color: editor.activeFocus ? Theme.composerActive : Theme.composer
    radius: Theme.chatRadius
    border.width: Theme.highContrast && editor.activeFocus ? 2 : 1
    border.color: !editor.activeFocus ? Theme.inputLine : keyboard ? Theme.inputFocus : Theme.draftFocus
    antialiasing: true
}
