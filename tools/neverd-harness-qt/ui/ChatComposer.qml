import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

TextArea {
    id: composer
    property var commands: []
    property Item commandAnchor: composer
    readonly property var exportCommand: ({
        key: "export", icon: "file_produce", acceptsText: true,
        label: qsTr("Export conversation · clipboard or [file]"),
        run: fileName => composer.exportRequested(fileName)
    })
    readonly property bool editingExportPath: commandMenu.query === exportCommand.key
    readonly property bool canSubmit: enabled && !inputMethodComposing && !commandMenu.local && text.trim().length > 0
    CommandMenu { id: commandMenu; editor: composer }
    ContextMenu.menu: EditMenu { editor: composer }
    signal submitRequested()
    signal exportRequested(string fileName)

    // Leave a steady mark in the padding beside an empty prompt. Once there
    // is text, Qt positions the delegate and the desktop sets its blink rate.
    cursorDelegate: Rectangle {
        id: caret
        objectName: "composerCaret"
        width: 2
        color: composer.color
        readonly property bool empty: !composer.length && !composer.inputMethodComposing
        visible: composer.activeFocus && composer.cursorVisible && !composer.readOnly
                 && composer.selectionStart === composer.selectionEnd
        transform: Translate {
            x: !caret.empty ? 0 : composer.effectiveHorizontalAlignment === TextEdit.AlignRight ? 4 : -4
        }
        Timer {
            id: flash
            interval: Math.max(0, Qt.styleHints.cursorFlashTime / 2)
            running: caret.visible && !caret.empty && interval > 0
            repeat: true
            onTriggered: caret.opacity = 1 - caret.opacity
            onRunningChanged: caret.opacity = 1
        }
        Connections {
            target: composer
            function onCursorPositionChanged() {
                if (flash.running) flash.restart()
            }
        }
    }

    Keys.onPressed: event => {
        if (inputMethodComposing || (event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier)
            return
        if (commandMenu.handleKey(event)) {
            event.accepted = true
            return
        }
        if (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter)
            return
        event.accepted = true
        if (!event.isAutoRepeat && canSubmit)
            submitRequested()
    }
}
