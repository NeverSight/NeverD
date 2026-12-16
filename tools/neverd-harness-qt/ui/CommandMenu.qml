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
    bottomPadding: padding + (keyHints.visible ? keyHints.height + Theme.spaceSmall : 0)
    margins: Theme.spaceSmall
    width: Math.min(parent.width, 520)
    height: Math.min(Math.max(1, Math.min(6, results.length)) * Theme.rowHeight + topPadding + bottomPadding,
                     Math.max(Theme.rowHeight + 2 * padding, parent.mapToItem(null, 0, 0).y - 16))
    y: -height - Theme.spaceSmall
    x: editor.LayoutMirroring.enabled ? parent.width - width : 0
    property bool dismissed: false
    visible: editor.visible && editor.activeFocus && !editor.inputMethodComposing && local && !dismissed
    onClosed: if (local) dismissed = true
    readonly property var parts: editor.commands.length && editor.text.startsWith("/")
                                 ? /^\/([^\s/.\\:]*)(?:[ \t]+(.*))?$/.exec(editor.text) : null
    readonly property string query: parts ? parts[1].toLowerCase() : ""
    readonly property string argument: parts && parts[2] ? parts[2] : ""
    // Leave paths, pasted multi-line text, and ordinary prose to the editor.
    // A complete local command stays local even after Escape or focus loss.
    readonly property bool local: !!parts && (!argument ||
        editor.commands.some(c => c.key === query))
    readonly property var results: {
        if (!local) return []
        if (argument) return editor.commands.filter(c => c.key === query && c.acceptsText)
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
    onResultsChanged: {
        rows.currentIndex = results.length ? 0 : -1
        rows.positionViewAtBeginning()
    }
    Connections {
        target: menu.editor
        function onTextChanged() { menu.dismissed = false }
    }

    function choose(command) {
        const value = argument
        editor.clear()
        command.run(value)
    }
    function handleKey(event) {
        if (!visible) return false
        switch (event.key) {
        case Qt.Key_Escape:
            dismissed = true
            break
        case Qt.Key_Up:
        case Qt.Key_Down:
            if (rows.count) {
                const direction = event.key === Qt.Key_Up ? -1 : 1
                rows.currentIndex = (rows.currentIndex + direction + rows.count) % rows.count
                rows.positionViewAtIndex(rows.currentIndex, ListView.Contain)
            }
            break
        case Qt.Key_Tab:
            if (!rows.count) return false
            if (!argument) {
                const command = results[rows.currentIndex]
                editor.text = "/" + command.key + (command.acceptsText ? " " : "")
                editor.cursorPosition = editor.length
            }
            break
        case Qt.Key_Return:
        case Qt.Key_Enter:
            if (rows.count && !event.isAutoRepeat) choose(results[rows.currentIndex])
            break
        default: return false
        }
        return true
    }

    background: Rectangle {
        radius: Theme.radius
        color: Theme.menu
        border.color: Theme.borderStrong
        RowLayout {
            id: keyHints
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: Theme.spaceMedium
            anchors.rightMargin: Theme.spaceMedium
            anchors.bottom: parent.bottom
            anchors.bottomMargin: Theme.spaceSmall
            spacing: Theme.spaceSmall
            readonly property bool showCounter: rows.count > 6
            readonly property bool showKeys: keys.implicitWidth + (showCounter ? counter.implicitWidth + spacing : 0) <= width
            visible: rows.count > 0 && (showKeys || showCounter)
            Label {
                id: keys
                visible: keyHints.showKeys
                textFormat: Text.PlainText
                text: qsTr("↑↓ Select   Tab Complete   Enter Run   Esc Close")
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
            }
            Item { Layout.fillWidth: true }
            Label {
                id: counter
                visible: keyHints.showCounter
                textFormat: Text.PlainText
                text: (rows.currentIndex + 1) + " / " + rows.count
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
            }
        }
    }
    contentItem: ListView {
        id: rows
        clip: true
        model: menu.results
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ThemedScrollBar {}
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
            height: Theme.rowHeight
            padding: 0
            horizontalPadding: Theme.spaceSmall
            focusPolicy: Qt.NoFocus
            hoverEnabled: true
            text: "/" + modelData.key + "  " + modelData.label
            Accessible.name: text
            highlighted: ListView.isCurrentItem
            onClicked: menu.choose(modelData)
            background: Rectangle {
                radius: Theme.toolRadius
                color: row.highlighted ? Theme.rowSelected : row.hovered ? Theme.toolHover : "transparent"
                border.width: Theme.highContrast && row.highlighted ? 1 : 0
                border.color: Theme.focusBorder
            }
            contentItem: RowLayout {
                // A Qt Quick software shape can paint outside a clipped,
                // cached delegate. Keep adjacent rows out of the footer.
                visible: row.y + row.height > rows.contentY && row.y < rows.contentY + rows.height
                spacing: Theme.spaceSmall
                Icon {
                    name: row.modelData.icon
                    color: row.highlighted ? Theme.rowSelectedText : Theme.secondary
                    Layout.preferredWidth: 16; Layout.preferredHeight: 16
                }
                Label {
                    textFormat: Text.PlainText
                    text: "/" + row.modelData.key
                    horizontalAlignment: Text.AlignLeft
                    elide: Text.ElideRight
                    color: row.highlighted ? Theme.rowSelectedText : Theme.menuText
                    font.weight: Font.Medium
                    Layout.preferredWidth: Math.min(96, row.width * 0.29)
                }
                Label {
                    textFormat: Text.PlainText
                    text: row.modelData.label
                    elide: Text.ElideRight
                    color: row.highlighted ? Theme.rowSelectedText : Theme.secondary
                    Layout.fillWidth: true
                    ThemedToolTip { visible: row.hovered && parent.truncated; text: parent.text }
                }
                Icon {
                    visible: row.highlighted && row.width >= 320
                    name: "enter"; color: Theme.rowSelectedText
                    Layout.preferredWidth: 16; Layout.preferredHeight: 16
                }
            }
        }
    }
}
