import QtQuick
import QtQuick.Controls.Basic

// Cover the empty scroll view for click-to-focus. Once there is text, even
// a passive TapHandler above the ScrollView can intercept the initial press.
// Keep the padding clickable but let TextArea own the entire selection drag.
Item {
    id: area
    required property TextArea editor
    readonly property bool empty: !editor.length && !editor.inputMethodComposing
    z: empty ? 0 : -1
    width: parent.width
    enabled: editor.enabled
    HoverHandler { enabled: area.empty; cursorShape: Qt.IBeamCursor }
    TapHandler {
        onTapped: {
            if (!editor.activeFocus)
                editor.forceActiveFocus(Qt.MouseFocusReason)
        }
    }
}
