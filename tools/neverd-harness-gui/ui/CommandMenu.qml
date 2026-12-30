import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Inline completion leaves all editing with the composer. Explicit search
// uses the same actions and navigation but never writes to the draft.
Popup {
    id: menu
    objectName: "commandMenu"
    required property var editor
    parent: editor.commandAnchor
    focus: searching
    modal: false
    closePolicy: searching ? Popup.CloseOnPressOutside : Popup.CloseOnPressOutsideParent
    padding: Theme.spaceSmall
    bottomPadding: padding + (keyHints.visible ? keyHints.implicitHeight + 2 * Theme.spaceSmall + 1 : 0)
    margins: Theme.spaceSmall
    width: Math.min(parent.width, Math.max(448, 24 * Math.ceil(Theme.baseMetrics.height)))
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
    property bool searching: false
    property string dismissedText: ""
    readonly property bool canShow: !searching && editor.visible && editor.activeFocus && !editor.inputMethodComposing && local
    visible: searching ? editor.visible : canShow && dismissedText !== commandText
    onClosed: {
        if (searching) searching = false
        else if (canShow) dismiss()
    }

    // A blank prefix (including a spare newline) is not a question. Match
    // full-width punctuation without changing the original text of paths.
    function trigger(value) {
        const start = /^\s*[/／]/.exec(value)
        return start ? "/" + value.slice(start[0].length) : ""
    }
    readonly property string inlineText: editor.commands.length ? trigger(editor.text) : ""
    readonly property string commandText: searching ? "/" + search.text.replace(/^\s*[/／]?/, "") : inlineText
    readonly property var parts: commandText ? /^\/([^\s/／.\\:]*)(?:[ \t]+(.*))?$/.exec(commandText) : null

    function dismiss() { dismissedText = inlineText }
    function restart() {
        choice = null
        rows.singleStep = false
        rows.stopWheel()
        rows.currentIndex = rows.count ? 0 : -1
        rows.positionViewAtBeginning()
        dismissedText = ""
    }
    function browse() {
        if (editor.inputMethodComposing) return
        if (local) {
            editor.forceActiveFocus()
        } else {
            search.clear()
            searching = true
            search.forceActiveFocus()
        }
        restart()
    }
    function finishSearch() {
        searching = false
        editor.forceActiveFocus()
    }

    // Input methods may commit a slash without a KeyPress, even when
    // replacing a selected "/" with the same character. Qt also reports
    // preedit start/cancel as edits; neither should undo an explicit Esc.
    function repeated() { return dismissedText === "/" && /^\/[/／]$/.test(inlineText) }
    onInlineTextChanged: if (!repeated()) dismissedText = ""
    property bool preediting: false
    function edited() {
        const cancelled = preediting && inlineText === dismissedText
        preediting = editor.inputMethodComposing
        if (preediting || cancelled || !editor.activeFocus || dismissedText !== "/") return
        if (repeated()) editor.remove(editor.length - 1, editor.length)
        restart()
    }
    readonly property string query: {
        const key = parts ? parts[1].toLowerCase() : ""
        return key === "undo" && editor.commands.some(c => c.key === "rewind") ? "rewind" : key
    }
    // A multi-word label in explicit search is not a command argument.
    readonly property bool byLabel: searching && !!parts?.[2]
        && !editor.commands.some(c => c.key === query && c.acceptsText)
    readonly property string argument: !byLabel && parts && parts[2] ? parts[2] : ""
    // Never treat a command argument as a word to mark in its description.
    readonly property string labelQuery: byLabel ? commandText.slice(1).trim().toLowerCase()
                                       : parts?.[2] === undefined ? query : ""
    // Leave paths, pasted multi-line text, and ordinary prose to the editor.
    // A complete local command stays local even after Escape or focus loss.
    readonly property bool local: searching || (!!parts && (!argument ||
        editor.commands.some(c => c.key === query)))
    readonly property var results: {
        if (!local || !parts) return []
        if (byLabel)
            return editor.commands.filter(c => c.label.toLowerCase().includes(labelQuery))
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
        // Closing search switches the filter back to the editor.
        const value = argument
        if (searching) {
            finishSearch()
            command.run(value)
        } else if (command.token) {
            if (command.run()) editor.clear()
        } else {
            editor.clear()
            command.run(value)
        }
    }
    function handleKey(event) {
        if (!searching && dismissedText === "/" && canShow &&
            (event.key === Qt.Key_Slash || event.text === "/" || event.text === "／")) {
            editor.deselect()
            editor.cursorPosition = editor.length
            restart()
            return true
        }
        if (!visible) return false
        if (rows.navigate(event.key, event.isAutoRepeat)) {
            if (rows.currentIndex >= 0)
                choice = {text: commandText, key: results[rows.currentIndex].key}
            return true
        }
        switch (event.key) {
        case Qt.Key_Escape:
            if (searching) finishSearch()
            else dismiss()
            break
        case Qt.Key_Tab:
            if (!rows.count) return searching
            if (rows.currentIndex >= 0 && (!argument || results[rows.currentIndex].token)) {
                const command = results[rows.currentIndex]
                const input = searching ? search : editor
                input.text = "/" + command.key + (command.acceptsText ? " " : "")
                input.cursorPosition = input.length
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
        color: Theme.pickerPaper
        border.color: Theme.pickerEdge
        Rectangle {
            visible: keyHints.visible
            anchors.left: keyHints.left
            anchors.right: keyHints.right
            anchors.bottom: keyHints.top
            anchors.bottomMargin: Theme.spaceSmall
            height: 1
            color: Theme.sectionLine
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
            visible: menu.searching || rows.count > 0
            // Keep the search cursor at the composer edge as results
            // shrink to one row, disappear or grow back to six.
            QueryField {
                id: search
                visible: menu.searching
                objectName: "commandQuery"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                background: null
                inset: 0
                placeholderText: qsTranslate("ChatComposer", "Search commands")
                Keys.onPressed: event => {
                    if (!inputMethodComposing && (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier)
                        event.accepted = menu.handleKey(event)
                }
            }
            Label {
                id: keys
                visible: !menu.searching && implicitWidth + (counter.visible ? counterWidth.advanceWidth + keyHints.spacing : 0) <= keyHints.width
                textFormat: Text.PlainText
                text: qsTr("↑↓ Select   Tab Complete   Enter Run   Esc Close")
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
            }
            Label {
                visible: !menu.searching && !keys.visible
                Layout.minimumWidth: 0
                elide: Text.ElideRight
                textFormat: Text.PlainText
                text: "↑↓    Tab    ↵    Esc"
                Accessible.name: keys.text
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
            }
            Item { visible: !menu.searching; Layout.fillWidth: true }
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
        selectionFill: Theme.pickerRow
        model: menu.results
        onHeightChanged: if (currentIndex >= 0)
            positionViewAtIndex(currentIndex, ListView.Contain)
        onModelChanged: {
            singleStep = false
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
            ThemedToolTip {
                visible: row.hovered && !rows.scrolling && (token.truncated || detail.clipped)
                text: token.truncated ? row.text : detail.fullText
            }
            background: Rectangle {
                radius: Theme.toolRadius
                color: row.highlighted ? "transparent" : row.down ? Theme.pressed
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
                    opacity: row.modelData.token && name !== "check" ? 0 : 1
                    color: {
                        const active = row.highlighted ? Theme.pickerTitle : Theme.menuText
                        if (Theme.highContrast) return active
                        if (name === "stop") return Theme.error
                        if (name === "check") return Theme.activityInk
                        // Only inline slash completion uses these landmarks.
                        // Explicit command search keeps its neutral rows.
                        if (!menu.searching) {
                            switch (name) {
                            case "plus":
                            case "options":
                            case "settings": return Theme.workspaceInk(name)
                            case "search": return Theme.chrome("RowIconSearch")
                            case "chats": return Theme.chrome("RowIconList")
                            case "link": return Theme.chrome("RowIconLibrary")
                            }
                        }
                        return row.highlighted || row.hovered ? active : Theme.secondary
                    }
                    Layout.preferredWidth: 16; Layout.preferredHeight: 16
                }
                Label {
                    id: token
                    textFormat: Text.PlainText
                    text: row.modelData.token || "/" + row.modelData.key
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                    color: row.highlighted ? Theme.pickerTitle : Theme.menuText
                    font.weight: Font.Medium
                    // One result has no column to line up with. Give its
                    // translated description the space after the token.
                    Layout.preferredWidth: Math.min(row.width * 0.34, rows.count === 1
                        ? Math.ceil(implicitWidth) + Theme.spaceTiny
                        : Math.ceil(Theme.baseMetrics.advanceWidth("/progress")) + Theme.spaceMedium)
                }
                PickerLabel {
                    id: detail
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    secondary: true
                    highlighted: row.highlighted
                    fullText: row.modelData.label
                    detailMatch: !!menu.labelQuery && !row.modelData.token
                                 && !row.modelData.key.includes(menu.labelQuery)
                                 && fullText.toLowerCase().includes(menu.labelQuery)
                    words: detailMatch ? [menu.labelQuery] : []
                    elide: Text.ElideRight
                    color: !highlighted ? Theme.secondary
                         : detailMatch && !Theme.highContrast ? Theme.filterMatch : Theme.rowSelectedText
                }
                Icon {
                    // Reserve the marker column so moving never re-elides a label.
                    visible: row.width >= 320
                    opacity: row.highlighted ? 1 : 0
                    name: "enter"; color: Theme.highContrast ? Theme.rowSelectedText : Theme.secondary
                    Layout.preferredWidth: 16; Layout.preferredHeight: 16
                }
            }
        }
    }
}
