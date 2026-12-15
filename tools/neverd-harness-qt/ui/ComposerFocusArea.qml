import QtQuick
import QtQuick.Controls.Basic

// The padding and the blank part of the scroll view belong to the editor.
// A passive tap leaves selection, context menus and scrolling to TextArea.
Item {
    required property TextArea editor
    width: parent.width
    enabled: editor.enabled
    HoverHandler { enabled: !editor.length; cursorShape: Qt.IBeamCursor }
    TapHandler {
        onTapped: {
            if (!editor.activeFocus)
                editor.forceActiveFocus(Qt.MouseFocusReason)
        }
    }
}
