import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Keep the editor as the input-method and key target. Only the list moves
// into the overlay, above the composer rather than inside its scroll clip.
Popup {
    id: menu
    objectName: "commandMenu"
    required property var editor
    parent: editor.commandAnchor
    focus: false
    modal: false
    closePolicy: Popup.CloseOnPressOutsideParent
    padding: Theme.spaceSmall
    bottomPadding: padding + (keyHints.visible ? keyHints.implicitHeight + 2 * Theme.spaceSmall + 1 : 0)
    margins: Theme.spaceSmall
    width: Math.min(parent.width, 520)
    readonly property int visibleRows: {
        // Read the anchor's y explicitly: mapToItem alone does not notify
        // when resizing moves the composer. Leave room for whole rows.
        const top = parent.parent?.mapToItem(null, parent.x, parent.y).y ?? parent.y
        const room = top - 2 * margins - topPadding - bottomPadding
        return Math.max(1, Math.min(6, results.length, Math.floor(room / Theme.navigationHeight)))
    }
    height: visibleRows * Theme.navigationHeight + topPadding + bottomPadding
    y: -height - Theme.spaceSmall
    x: editor.LayoutMirroring.enabled ? parent.width - width : 0
    property bool dismissed: false
    // Losing focus or composing temporarily hides the picker. Only latch a
    // close while it could still be shown (e.g. a click outside the popup).
    readonly property bool canShow: editor.visible && editor.activeFocus && !editor.inputMethodComposing && local
    visible: canShow && !dismissed
    onClosed: if (canShow) dismissed = true

    // Preedit can emit textChanged without changing the committed command.
    // Only a real edit should reopen a picker dismissed with Escape.
    readonly property string commandText: editor.commands.length && editor.text.startsWith("/") ? editor.text : ""
    onCommandTextChanged: dismissed = false
    readonly property var parts: commandText ? /^\/([^\s/.\\:]*)(?:[ \t]+(.*))?$/.exec(commandText) : null
    readonly property string query: {
        const key = parts ? parts[1].toLowerCase() : ""
        return key === "undo" && editor.commands.some(c => c.key === "rewind") ? "rewind" : key
    }
    readonly property string argument: parts && parts[2] ? parts[2] : ""
    // Leave paths, pasted multi-line text, and ordinary prose to the editor.
    // A complete local command stays local even after Escape or focus loss.
    readonly property bool local: !!parts && (!argument ||
        editor.commands.some(c => c.key === query))
    readonly property var results: {
        if (!local) return []
        if (parts[2] !== undefined) {
            const command = editor.commands.find(c => c.key === query && c.acceptsText)
            if (command?.options) {
                // With just a space, Enter still opens settings. A partial
                // level narrows the list; an unsupported one stays unsent.
                const prefix = argument.trim().toLowerCase()
                if (!prefix) return [command].concat(command.options)
                // Tab always completes the command token. A full translated
                // label is also valid, without adding duplicate rows.
                return command.options.filter(option => option.token.startsWith(prefix)
                    || option.label.toLowerCase() === prefix || option.aliases?.includes(prefix))
            }
            if (argument) return command ? [command] : []
        }
        if (!query) return editor.commands
        const exact = [], prefix = [], other = []
        for (const command of editor.commands) {
            if (command.key === query) exact.push(command)
            else if (command.key.startsWith(query)) prefix.push(command)
            else if (command.key.includes(query) || command.label.toLowerCase().includes(query)
                     || (command.aliases || []).some(alias => alias.startsWith(query)))
                other.push(command)
        }
        return exact.concat(prefix, other)
    }
    // Keep identity, not the row number or a callback from an earlier run.
    property var choice: null

    function choose(command) {
        if (command.token) {
            if (command.run()) editor.clear()
            return
        }
        const value = argument
        editor.clear()
        command.run(value)
    }
    function handleKey(event) {
        // Dismissing the menu leaves "/" in the draft. Replacing it with
        // "/" is not a text change, and appending it would start a path.
        // Only a fresh key after dismissal is a request to reopen.
        if (dismissed && canShow && commandText === "/" &&
            (event.key === Qt.Key_Slash || event.text === "/")) {
            editor.deselect()
            editor.cursorPosition = editor.length
            choice = null
            rows.stopWheel()
            rows.currentIndex = 0
            rows.positionViewAtBeginning()
            dismissed = false
            return true
        }
        if (!visible) return false
        if (rows.navigate(event.key)) {
            if (rows.currentIndex >= 0)
                choice = {text: commandText, key: results[rows.currentIndex].key}
            return true
        }
        switch (event.key) {
        case Qt.Key_Escape:
            dismissed = true
            break
        case Qt.Key_Tab:
            if (!rows.count) return false
            if (rows.currentIndex >= 0 && (!argument || results[rows.currentIndex].token)) {
                const command = results[rows.currentIndex]
                editor.text = "/" + command.key + (command.acceptsText ? " " : "")
                editor.cursorPosition = editor.length
            }
            break
        case Qt.Key_Return:
        case Qt.Key_Enter:
            if (rows.currentIndex >= 0 && !event.isAutoRepeat) choose(results[rows.currentIndex])
            break
        default: return false
        }
        return true
    }

    background: Rectangle {
        radius: Theme.radius
        color: Theme.menu
        border.color: Theme.pickerEdge
        Rectangle {
            visible: keyHints.visible
            anchors.left: keyHints.left
            anchors.right: keyHints.right
            anchors.bottom: keyHints.top
            anchors.bottomMargin: Theme.spaceSmall
            height: 1
            color: Theme.softLine
        }
        RowLayout {
            id: keyHints
            LayoutMirroring.enabled: appearance.rightToLeft
            LayoutMirroring.childrenInherit: true
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: Theme.spaceMedium
            anchors.rightMargin: Theme.spaceMedium
            anchors.bottom: parent.bottom
            anchors.bottomMargin: Theme.spaceSmall
            spacing: Theme.spaceSmall
            visible: rows.count > 0
            Label {
                id: keys
                visible: implicitWidth + (counter.visible ? counterWidth.advanceWidth + keyHints.spacing : 0) <= keyHints.width
                textFormat: Text.PlainText
                text: qsTr("↑↓ Select   Tab Complete   Enter Run   Esc Close")
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
            }
            Label {
                visible: !keys.visible
                Layout.minimumWidth: 0
                elide: Text.ElideRight
                textFormat: Text.PlainText
                text: "↑↓    Tab    ↵    Esc"
                Accessible.name: keys.text
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
            }
            Item { Layout.fillWidth: true }
            Label {
                id: counter
                visible: rows.count > 1
                textFormat: Text.PlainText
                text: (rows.currentIndex < 0 ? "–" : rows.currentIndex + 1) + " / " + rows.count
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
                TextMetrics { id: counterWidth; font: counter.font; text: rows.count + " / " + rows.count }
            }
        }
    }
    contentItem: PickerList {
        id: rows
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        rowHeight: Theme.navigationHeight
        model: menu.results
        onHeightChanged: if (currentIndex >= 0)
            positionViewAtIndex(currentIndex, ListView.Contain)
        onModelChanged: {
            // A different filter starts at the top. If /stop vanished while
            // selected, wait for another navigation key rather than run /new.
            if (!menu.local || menu.choice?.text !== menu.commandText) menu.choice = null
            currentIndex = menu.choice ? menu.results.findIndex(c => c.key === menu.choice.key)
                                       : (count ? 0 : -1)
            if (currentIndex === 0) positionViewAtBeginning()
            else if (currentIndex > 0) positionViewAtIndex(currentIndex, ListView.Contain)
        }
        Label {
            anchors.centerIn: parent
            visible: !rows.count
            textFormat: Text.PlainText
            text: qsTranslate("WorkspaceSettings", "No matches")
            color: Theme.secondary
        }
        delegate: ItemDelegate {
            id: row
            required property var modelData
            required property int index
            width: rows.width - (rows.contentHeight > rows.height ? Theme.spaceSmall : 0)
            height: Theme.navigationHeight
            padding: 0
            horizontalPadding: Theme.spaceSmall
            focusPolicy: Qt.NoFocus
            hoverEnabled: true
            text: "/" + modelData.key + "  " + modelData.label
            Accessible.name: text
            Accessible.selected: highlighted
            highlighted: ListView.isCurrentItem
            onClicked: menu.choose(modelData)
            background: Rectangle {
                radius: Theme.toolRadius
                color: row.highlighted ? Theme.rowSelected : row.down ? Theme.pressed
                     : row.hovered ? Theme.chip : "transparent"
                border.width: Theme.highContrast && (row.highlighted || row.hovered) ? 1 : 0
                border.color: row.highlighted ? Theme.focusBorder : Theme.toolHoverBorder
            }
            contentItem: RowLayout {
                // A Qt Quick software shape can paint outside a clipped,
                // cached delegate. Keep adjacent rows out of the footer.
                visible: row.y + row.height > rows.contentY && row.y < rows.contentY + rows.height
                spacing: Theme.spaceSmall
                Icon {
                    name: row.modelData.icon
                    color: row.highlighted ? Theme.rowSelectedText : Theme.quiet
                    Layout.preferredWidth: 16; Layout.preferredHeight: 16
                }
                Label {
                    textFormat: Text.PlainText
                    text: row.modelData.token || "/" + row.modelData.key
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                    color: row.highlighted ? Theme.pickerTitle : Theme.menuText
                    font.weight: Font.Medium
                    Layout.preferredWidth: Math.min(96, row.width * 0.32)
                }
                Label {
                    textFormat: Text.PlainText
                    text: row.modelData.label
                    font.pointSize: Theme.smallPointSize
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                    color: row.highlighted ? Theme.rowSelectedText : Theme.secondary
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.fillHeight: true
                    Layout.minimumHeight: 0
                    ThemedToolTip { visible: row.hovered && parent.truncated; text: parent.text }
                }
                Icon {
                    // Reserve the marker column so moving never re-elides a label.
                    visible: row.width >= 320
                    opacity: row.highlighted ? 1 : 0
                    name: "enter"; color: Theme.rowSelectedText
                    Layout.preferredWidth: 16; Layout.preferredHeight: 16
                }
            }
        }
    }
}
