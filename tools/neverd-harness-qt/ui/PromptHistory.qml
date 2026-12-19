import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Unlike slash completion, the query belongs to the picker. Neither searching
// nor moving through results changes the draft, attachments or send queue.
Popup {
    id: history
    objectName: "promptHistory"
    required property var editor
    parent: editor.commandAnchor
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    margins: Theme.spaceSmall
    padding: Theme.spaceSmall
    width: Math.min(560, parent.width)
    x: editor.LayoutMirroring.enabled ? parent.width - width : 0
    y: -height - Theme.spaceSmall
    readonly property int chromeHeight: 2 * padding + header.implicitHeight + 1
                                        + 2 * Theme.spaceTiny + (hint.visible ? hint.implicitHeight + Theme.spaceTiny : 0)
    height: chromeHeight + Math.min(Math.max(1, Math.min(5, matchCount)) * Theme.rowHeight,
                                    Math.max(Theme.rowHeight, parent.mapToItem(null, 0, 0).y - chromeHeight - 16))
    // Recall is deduplicated and inserts. The index lists occurrences and
    // treats the whole row, including Enter, as a jump.
    property bool navigating: false
    property bool rewinding: false
    property var prompts: []
    readonly property var matches: {
        const query = search.text.trim().toLowerCase()
        if (!query) return prompts
        const words = query.split(/\s+/)
        return prompts.filter(p => words.every(word => p.folded.includes(word)))
    }
    readonly property int matchCount: matches.length

    function showPrompts(items, query, navigate = false, rewind = false) {
        rewinding = rewind
        navigating = navigate
        prompts = items
        search.text = query
        open()
    }
    onOpened: {
        search.forceActiveFocus()
        search.cursorPosition = search.length
    }
    onClosed: {
        prompts = []
        search.clear()
    }
    readonly property string jumpShortcut: Qt.platform.os === "osx" ? "⌘↵" : "Ctrl+↵"
    function jump(prompt) {
        close()
        editor.forceActiveFocus()
        if (rewinding) editor.transcript.previewBranch(prompt.id, true)
        else editor.transcript.jumpToPrompt(prompt.id)
    }
    function choose(prompt) {
        if (navigating) {
            jump(prompt)
            return
        }
        close()
        editor.insertPrompt(prompt.text)
    }
    background: Rectangle {
        radius: Theme.radius
        color: Theme.menu
        border.color: Theme.pickerEdge
    }
    contentItem: ColumnLayout {
        spacing: Theme.spaceTiny
        RowLayout {
            id: header
            spacing: Theme.spaceSmall
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceTiny
            Icon { name: history.rewinding ? "clock" : "search" }
            Field {
                id: search
                objectName: "promptQuery"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                leftPadding: 0; rightPadding: 0
                background: null
                placeholderText: history.rewinding ? qsTranslate("ChatComposer", "Rewind to a question")
                               : history.navigating ? qsTr("Jump to question") : qsTr("Search prompts in this chat")
                Accessible.name: placeholderText
                Keys.onPressed: event => {
                    if (inputMethodComposing) return
                    const modifiers = event.modifiers & ~Qt.KeypadModifier
                    if (modifiers === Qt.ControlModifier && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                        event.accepted = true
                        if (rows.currentIndex >= 0 && !event.isAutoRepeat)
                            history.jump(history.matches[rows.currentIndex])
                        return
                    }
                    if (modifiers !== Qt.NoModifier) return
                    if (rows.navigate(event.key)) {
                        event.accepted = true
                        return
                    }
                    if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Tab) {
                        if (rows.currentIndex >= 0 && !event.isAutoRepeat)
                            history.choose(history.matches[rows.currentIndex])
                    } else return
                    event.accepted = true
                }
            }
            Label {
                visible: history.matchCount > 0 && history.availableWidth >= 400
                textFormat: Text.PlainText
                text: (rows.currentIndex + 1) + " / " + history.matchCount
                color: Theme.quiet
                font.pointSize: Theme.smallPointSize
            }
            ActionButton {
                glyph: "close_small"
                hint: qsTranslate("WindowControl", "Close")
                onClicked: history.close()
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.softLine }
        PickerList {
            id: rows
            Layout.fillWidth: true; Layout.fillHeight: true
            model: history.matches
            onModelChanged: {
                currentIndex = count ? 0 : -1
                positionViewAtBeginning()
            }
            Label {
                anchors.centerIn: parent
                width: parent.width - Theme.spaceMedium
                horizontalAlignment: Text.AlignHCenter
                elide: Text.ElideRight
                visible: !rows.count
                textFormat: Text.PlainText
                text: history.prompts.length ? qsTranslate("WorkspaceSettings", "No matches") : qsTr("No previous prompts")
                color: Theme.secondary
            }
            delegate: ItemDelegate {
                id: row
                required property var modelData
                width: rows.width - (rows.contentHeight > rows.height ? Theme.spaceSmall : 0)
                height: Theme.rowHeight
                padding: 0; horizontalPadding: Theme.spaceSmall
                focusPolicy: Qt.NoFocus
                hoverEnabled: true
                highlighted: ListView.isCurrentItem
                Accessible.selected: highlighted
                Accessible.name: history.navigating ? modelData.number + ". " + modelData.text : modelData.text
                onClicked: history.choose(modelData)
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: row.highlighted ? Theme.rowSelected : row.down ? Theme.pressed
                         : row.hovered ? Theme.chip : "transparent"
                    border.width: Theme.highContrast && (row.highlighted || row.hovered) ? 1 : 0
                    border.color: row.highlighted ? Theme.focusBorder : Theme.toolHoverBorder
                }
                contentItem: RowLayout {
                    spacing: Theme.spaceSmall
                    Label {
                        id: ordinal
                        visible: history.navigating
                        textFormat: Text.PlainText
                        text: String(row.modelData.number || "")
                        color: row.highlighted && Theme.highContrast ? Theme.rowSelectedText : Theme.quiet
                        font.pointSize: Theme.smallPointSize
                        horizontalAlignment: Text.AlignRight
                        Layout.minimumWidth: Math.max(Theme.iconSize, questionWidth.advanceWidth)
                        TextMetrics { id: questionWidth; font: ordinal.font; text: String(history.prompts.length) }
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.PlainText
                        text: row.modelData.text.trim().replace(/\s+/g, " ")
                        elide: Text.ElideRight
                        color: row.highlighted ? Theme.pickerTitle : Theme.menuText
                        ThemedToolTip { visible: row.hovered && !jumpButton.hovered && parent.truncated; text: row.modelData.text }
                    }
                    Label {
                        visible: text.length > 0 && implicitWidth * 3 <= row.width
                        font.pointSize: Theme.smallPointSize
                        textFormat: Text.PlainText
                        text: {
                            if (!row.modelData.createdAt) return ""
                            const time = new Date(row.modelData.createdAt)
                            return time.toDateString() === new Date().toDateString()
                                ? time.toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                                : time.toLocaleString(Qt.locale(), Locale.ShortFormat)
                        }
                        color: row.highlighted && Theme.highContrast ? Theme.rowSelectedText : Theme.quiet
                    }
                    ActionButton {
                        id: jumpButton
                        visible: !history.navigating
                        clipGlyph: true
                        objectName: "jumpToPrompt:" + row.modelData.id
                        glyph: "forward"
                        hint: qsTr("Go to question") + " · " + history.jumpShortcut
                        opacity: row.highlighted || row.hovered || hovered ? 1 : 0
                        focusPolicy: Qt.NoFocus
                        implicitHeight: 28
                        onClicked: history.jump(row.modelData)
                    }
                }
            }
        }
        Label {
            id: hint
            visible: !history.navigating && history.matchCount > 0 && implicitWidth + Theme.spaceMedium <= history.availableWidth
            Layout.leftMargin: Theme.spaceSmall
            textFormat: Text.PlainText
            text: qsTr("Enter  Add to draft     %1  Go to question").arg(history.jumpShortcut)
            color: Theme.quiet
            font.pointSize: Theme.smallPointSize
        }
    }
}
