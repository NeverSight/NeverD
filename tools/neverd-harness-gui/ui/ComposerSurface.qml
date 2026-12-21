import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

InputSurface {
    required property TextArea editor
    focused: editor.activeFocus
    paper: Theme.composer
    activePaper: Theme.composerActive
    radius: Theme.chatRadius
    outline: Theme.draftLine
    antialiasing: true
}
