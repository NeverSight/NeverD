import QtQuick
import NeverD.Harness

ActionButton {
    required property ChatComposer editor
    objectName: "restoreDraft"
    visible: editor.stashed
    enabled: editor.enabled && !editor.inputMethodComposing && !editor.transcript.editingId
    glyph: "edit"
    glyphColor: Theme.draftInk
    chip: true
    text: editor.draftAction
    hint: editor.draftHint
    font.pointSize: Theme.smallPointSize
    implicitHeight: Theme.navigationHeight
    onClicked: editor.swapDraft()
}
