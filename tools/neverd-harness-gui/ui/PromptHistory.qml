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
                                        + 2 * Theme.spaceTiny
                                        + (hint.visible ? hint.implicitHeight + 1 + 3 * Theme.spaceTiny : 0)
    readonly property real room: (parent.parent?.mapToItem(null, parent.x, parent.y).y ?? parent.y)
                                 - chromeHeight - 2 * margins
    readonly property int visibleRows: Math.max(1, Math.min(5, matchCount, Math.floor(room / rows.rowHeight)))
    // Grow away from the editor. Preview only with the space left after
    // allocating whole rows, so cycling never moves the results or query.
    readonly property int spare: Math.floor(room - visibleRows * rows.rowHeight) - 2 * Theme.spaceTiny - 1
    readonly property int lineHeight: Math.ceil(Theme.baseMetrics.height * 1.25)
    readonly property int previewLines: Math.min(4, Math.floor(spare / lineHeight))
    height: chromeHeight + visibleRows * rows.rowHeight
            + (preview.visible ? preview.Layout.preferredHeight + 2 * Theme.spaceTiny + 1 : 0)
    // Recall is deduplicated and inserts. The index lists occurrences and
    // treats the whole row, including Enter, as a jump.
    property bool navigating: false
    property bool rewinding: false
    property var prompts: []
    readonly property var words: search.text.trim().toLowerCase().split(/\s+/)
    readonly property var matches: !words[0] ? prompts
        : prompts.filter(p => words.every(word => p.folded.includes(word)))
    readonly property int matchCount: matches.length

    // Only shorten a visible preview if its leading text would hide the
    // term being typed. Keep the ending when it fits, or show some lead-in.
    function excerpt(line, width) {
        const term = words[words.length - 1]
        if (!term || width <= 0) return line
        const at = line.toLowerCase().indexOf(term)
        if (at <= 0) return line
        const metrics = Theme.baseMetrics
        const room = width - metrics.advanceWidth("…")
        if (metrics.advanceWidth(line.slice(0, at + term.length)) <= room
                || metrics.advanceWidth(line) <= width) return line
        const tail = line.slice(at)
        const before = Math.max(width / 3, width - metrics.advanceWidth(tail))
        const budget = Math.min(before, room - metrics.advanceWidth(term))
        return metrics.elidedText(line.slice(0, at), Qt.ElideLeft, Math.max(0, Math.floor(budget))) + tail
    }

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
        radius: Theme.controlRadius
        color: Theme.pickerPaper
        border.color: Theme.pickerEdge
    }
    contentItem: ColumnLayout {
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: Theme.spaceTiny
        RowLayout {
            id: preview
            visible: history.previewLines >= 2 && !!rows.currentItem?.needsPreview
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spaceSmall
            Layout.preferredHeight: Math.min(history.previewLines * history.lineHeight, previewText.implicitHeight)
            Layout.maximumHeight: Layout.preferredHeight
            spacing: Theme.spaceSmall
            Icon {
                name: "quote"
                color: Theme.activityInk
                Layout.alignment: Qt.AlignTop
            }
            ScrollPane {
                id: passage
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 0
                Layout.minimumHeight: 0
                contentWidth: availableWidth
                ScrollBar.vertical.policy: previewText.implicitHeight > height ? ScrollBar.AlwaysOn : ScrollBar.AsNeeded
                Label {
                    id: previewText
                    objectName: "promptPreview"
                    width: passage.availableWidth
                    textFormat: Text.PlainText
                    lineHeightMode: Text.FixedHeight
                    lineHeight: history.lineHeight
                    text: preview.visible ? rows.currentItem?.modelData.text ?? "" : ""
                    color: Theme.secondary
                    wrapMode: Text.Wrap
                    onTextChanged: passage.scrollToStart()
                }
            }
        }
        Rectangle { visible: preview.visible; Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        RowLayout {
            id: header
            spacing: Theme.spaceSmall
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceTiny
            QueryField {
                id: search
                objectName: "promptQuery"
                glyph: history.rewinding ? "clock" : "search"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                inset: 0
                background: null
                horizontalAlignment: TextInput.AlignLeft
                placeholderText: history.rewinding ? qsTranslate("ChatComposer", "Rewind to a question")
                               : history.navigating ? qsTr("Jump to question") : qsTr("Search prompts in this chat")
                Keys.onPressed: event => {
                    if (inputMethodComposing) return
                    const modifiers = event.modifiers & ~Qt.KeypadModifier
                    if (event.key === Qt.Key_R && (modifiers & ~Qt.ShiftModifier) === Qt.ControlModifier) {
                        event.accepted = rows.navigate((modifiers & Qt.ShiftModifier) ? Qt.Key_Up : Qt.Key_Down)
                        return
                    }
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
                visible: history.matchCount > 1 && history.availableWidth >= Math.max(320,
                    Theme.baseMetrics.advanceWidth(search.placeholderText) + implicitWidth + 2 * Theme.controlHeight + 4 * Theme.spaceSmall)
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
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        PickerList {
            id: rows
            Layout.fillWidth: true; Layout.fillHeight: true
            rowHeight: Theme.navigationHeight
            model: history.matches
            onHeightChanged: if (currentIndex >= 0)
                positionViewAtIndex(currentIndex, ListView.Contain)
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
                readonly property bool needsPreview: title.truncated || title.text !== title.line
                                                     || modelData.text.includes("\n")
                width: rows.width - (history.matchCount > history.visibleRows ? Theme.spaceSmall : 0)
                height: rows.rowHeight
                padding: 0; horizontalPadding: Theme.spaceSmall
                focusPolicy: Qt.NoFocus
                hoverEnabled: true
                highlighted: ListView.isCurrentItem
                Accessible.selected: highlighted
                Accessible.name: history.navigating ? modelData.number + ". " + modelData.text : modelData.text
                onClicked: history.choose(modelData)
                background: Rectangle {
                    radius: Theme.controlRadius - Theme.spaceTiny
                    color: row.highlighted ? Theme.pickerRow : row.down ? Theme.pressed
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
                        id: title
                        objectName: "promptLine:" + row.modelData.id
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        horizontalAlignment: Text.AlignLeft
                        textFormat: Text.PlainText
                        readonly property string line: row.modelData.text.trim().replace(/\s+/g, " ")
                        text: history.excerpt(line, width)
                        elide: Text.ElideRight
                        color: row.highlighted ? Theme.pickerTitle : Theme.menuText
                        ThemedToolTip {
                            visible: row.hovered && !jumpButton.hovered && row.needsPreview
                                     && !(row.highlighted && preview.visible)
                            text: row.modelData.text
                        }
                    }
                    Label {
                        visible: text.length > 0 && implicitWidth * 3 <= row.width
                                 && row.availableWidth >= Theme.baseMetrics.height * 18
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
                        clipGlyph: Theme.clipsGlyph(this, rows)
                        objectName: "jumpToPrompt:" + row.modelData.id
                        glyph: "forward"
                        glyphSize: Theme.iconSize - 2
                        glyphColor: Theme.highContrast ? (row.highlighted ? Theme.rowSelectedText : Theme.menuText)
                                                       : Theme.navigationInk
                        hint: qsTr("Go to question") + " · " + history.jumpShortcut
                        opacity: row.highlighted || row.hovered || hovered ? 1 : 0
                        focusPolicy: Qt.NoFocus
                        implicitHeight: 28
                        onClicked: history.jump(row.modelData)
                    }
                }
            }
        }
        Rectangle { visible: hint.visible; Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        Label {
            id: hint
            Layout.topMargin: Theme.spaceTiny
            visible: !history.navigating && history.matchCount > 0 && implicitWidth + Theme.spaceMedium <= history.availableWidth
            Layout.leftMargin: Theme.spaceSmall
            textFormat: Text.PlainText
            text: qsTr("Enter  Add to draft     %1  Go to question").arg(history.jumpShortcut)
            color: Theme.quiet
            font.pointSize: Theme.smallPointSize
        }
    }
}
