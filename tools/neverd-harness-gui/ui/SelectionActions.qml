import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// One strip per viewport, never one per message. Keep focus and Ctrl+C
// in the document unless the reader explicitly tabs into the actions.
Pane {
    id: bar
    objectName: "selectionActions"
    property MarkdownView source: null
    property real anchorX: 0
    x: Math.round(Math.max(gutter, Math.min(anchorX - width / 2, parent.width - gutter - width)))
    visible: !!source
    z: 3
    padding: Theme.spaceTiny
    font.pointSize: Theme.smallPointSize
    Accessible.role: Accessible.ToolBar
    readonly property int gutter: Theme.spaceSmall
    readonly property bool withSide: !!source?.canAskSide
    property bool showLabels: true

    function showFor(body) {
        if (!body?.activeFocus || !body.visible || !body.canReference || !body.selectedText.trim()) return
        const a = body.positionToRectangle(body.selectionStart)
        const b = body.positionToRectangle(body.selectionEnd)
        const top = body.mapToItem(parent, a.x, a.y)
        const bottom = body.mapToItem(parent, b.x, b.y + b.height)
        source = body
        // Measure the actual localized controls before dropping the labels.
        showLabels = true
        actions.forceLayout()
        showLabels = actions.implicitWidth + 2 * (padding + gutter) <= parent.width
        // Never cover the selection, even in a very short side pane.
        const gap = Theme.spaceSmall
        const below = bottom.y + gap
        const limit = parent.height - height
        if (bottom.y >= 0 && below <= limit) {
            // In a wrapped answer, spare the last line when there's room
            // right after it. Stay near the selection in longer messages.
            const last = body.positionToRectangle(body.length)
            const end = body.mapToItem(parent, last.x, last.y + last.height).y
            const nearEnd = end > bottom.y && end < below + height && end <= limit
            y = Math.round(nearEnd ? Math.min(end + gap, limit) : below)
        } else if (top.y <= parent.height && top.y >= height + gap)
            y = Math.round(top.y - gap - height)
        else {
            source = null
            return
        }
        anchorX = a.y === b.y ? (top.x + bottom.x) / 2
               : body.cursorPosition === body.selectionStart ? top.x : bottom.x
    }
    function focusFirst() { attach.forceActiveFocus(Qt.TabFocusReason) }
    function dismiss() {
        if (activeFocus && source) source.forceActiveFocus()
        source = null
    }
    Keys.onEscapePressed: dismiss()
    onSourceChanged: copied.stop()
    Connections {
        target: bar.source
        function onSelectedTextChanged() { bar.dismiss() }
        function onVisibleChanged() { if (!bar.source?.visible) bar.dismiss() }
    }
    Connections {
        target: bar.visible ? bar.Window.window : null
        function onActiveFocusItemChanged() {
            if (!bar.activeFocus && !bar.source?.activeFocus) bar.source = null
        }
    }
    background: Rectangle {
        radius: Theme.radius
        color: Theme.pickerPaper
        border.color: Theme.pickerEdge
    }
    contentItem: Row {
        id: actions
        spacing: 0
        ActionButton {
            id: attach
            objectName: "quoteSelected"
            glyph: "quote"
            groupedTool: !bar.showLabels
            glyphSize: Theme.iconSize - 2
            text: bar.showLabels ? qsTr("Quote") : ""
            hint: qsTranslate("MarkdownView", "Attach as reference")
            implicitHeight: Theme.navigationHeight
            focusPolicy: Qt.TabFocus
            Keys.onBacktabPressed: bar.dismiss()
            onClicked: {
                const body = bar.source
                bar.dismiss()
                body.attachSelection()
            }
        }
        ActionButton {
            objectName: "askPassage"
            visible: !!bar.source?.canFollowUp
            glyph: "comment"
            glyphColor: Theme.activityInk
            groupedTool: !bar.showLabels
            glyphSize: Theme.iconSize - 2
            text: bar.showLabels ? qsTr("Ask separately") : ""
            hint: qsTranslate("MarkdownView", "Ask about this passage")
            implicitHeight: Theme.navigationHeight
            focusPolicy: Qt.TabFocus
            onClicked: {
                const body = bar.source
                bar.dismiss()
                body.followUp()
            }
        }
        ActionButton {
            objectName: "askSelected"
            visible: bar.withSide
            glyph: bar.source?.canFollowUp ? "chats" : "comment"
            glyphColor: Theme.workspaceInk(glyph)
            groupedTool: !bar.showLabels
            glyphSize: Theme.iconSize - 2
            text: bar.showLabels ? qsTr("Ask in side chat") : ""
            hint: qsTranslate("MarkdownView", "Follow up in side chat")
            implicitHeight: Theme.navigationHeight
            focusPolicy: Qt.TabFocus
            onClicked: {
                const body = bar.source
                bar.dismiss()
                body.askAboutSelection()
            }
        }
        Rectangle {
            id: rule
            width: 1
            height: Theme.iconSize
            anchors.verticalCenter: parent.verticalCenter
            color: Theme.inputLine
        }
        ActionButton {
            id: copyButton
            objectName: "copySelected"
            groupedTool: true
            glyph: copied.running ? "check" : "copy"
            glyphColor: copied.running ? Theme.resultInk : commandInk
            hint: copied.running ? qsTranslate("ChatTranscript", "Copied") : qsTranslate("MarkdownView", "Copy selected text")
            implicitHeight: Theme.navigationHeight
            focusPolicy: Qt.TabFocus
            onClicked: { bar.source.copy(); copied.restart() }
            Timer { id: copied; interval: 1400 }
        }
    }
}
