import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// What a right click or the menu key offers in a text input: the editing
// commands, in the Harness's own menu and words. From Qt 6.9 Qt Quick Controls
// gives every text input a menu of its own, in the style's look and with
// Qt's words; an input names this one as its ContextMenu.menu instead.
ThemedMenu {
    id: menu
    required property Item editor
    readonly property bool writable: !editor.readOnly
    // Hints only: the focused input owns Qt's standard shortcuts.
    readonly property string modifier: Qt.platform.os === "osx" ? "⌘" : "Ctrl+"
    // A field that hides what is typed gives none of it to the clipboard.
    readonly property bool shown: editor.echoMode === undefined || editor.echoMode === TextInput.Normal
    readonly property bool selection: editor.selectedText.length > 0
    ThemedMenuItem {
        text: qsTr("Undo")
        keyHint: menu.modifier + "Z"
        visible: menu.writable
        enabled: menu.editor.canUndo
        onTriggered: menu.editor.undo()
    }
    ThemedMenuItem {
        text: qsTr("Redo")
        keyHint: Qt.platform.os === "osx" ? "⇧⌘Z" : Qt.platform.os === "windows" ? "Ctrl+Y" : "Ctrl+Shift+Z"
        visible: menu.writable
        enabled: menu.editor.canRedo
        onTriggered: menu.editor.redo()
    }
    ThemedSeparator { visible: menu.writable }
    ThemedMenuItem {
        text: qsTr("Cut")
        keyHint: menu.modifier + "X"
        visible: menu.writable
        enabled: menu.selection && menu.shown
        onTriggered: menu.editor.cut()
    }
    ThemedMenuItem {
        text: qsTr("Copy")
        keyHint: menu.modifier + "C"
        enabled: menu.selection && menu.shown
        onTriggered: menu.editor.copy()
    }
    ThemedMenuItem {
        text: qsTr("Paste")
        keyHint: menu.modifier + "V"
        visible: menu.writable
        enabled: menu.editor.canPaste || (menu.visible && typeof menu.editor.pasteImage === "function"
                                         && typeof imageInput !== "undefined" && imageInput.canPaste())
        onTriggered: {
            if (typeof menu.editor.pasteImage !== "function" || !menu.editor.pasteImage())
                menu.editor.paste()
        }
    }
    ThemedSeparator {}
    ThemedMenuItem {
        text: qsTr("Select all")
        keyHint: menu.modifier + "A"
        enabled: menu.editor.length > 0
        onTriggered: menu.editor.selectAll()
    }
}
