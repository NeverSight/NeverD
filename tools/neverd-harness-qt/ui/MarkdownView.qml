import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

TextEdit {
    id: view
    property string source: ""
    property bool markdown: true
    property bool streaming: false
    property bool ready: false
    signal linkRequested(string link)
    property bool canReference: false
    property bool canAskSide: false
    signal referenceRequested(string text)
    signal sideQuestionRequested(string text)
    readOnly: true
    selectByMouse: true
    persistentSelection: true
    wrapMode: TextEdit.Wrap
    color: markdown ? Theme.prose : Theme.text
    selectedTextColor: Theme.passageSelectionText
    selectionColor: Theme.passageSelection
    readonly property real codePointSize: Theme.codePointSize
    font.pointSize: markdown ? Theme.bodyPointSize : codePointSize
    font.hintingPreference: Font.PreferNoHinting
    textFormat: TextEdit.RichText
    Accessible.role: Accessible.StaticText
    // Geometry changes continuously during a stream or resize. Keep copy
    // controls alive (including their focus and confirmation timers).
    property var panelData: []
    function layoutPanels() {
        if (!ready) return
        panelData = renderer.codePanels()
        quoteBars.model = renderer.quoteBars()
        inlineBackgrounds.model = renderer.inlineCodeRects()
        headers.model = renderer.tableHeaders()
        rules.model = renderer.tableRules()
    }
    function refresh(growing = false) {
        if (!ready) return
        const first = selectionStart
        const last = selectionEnd
        const backwards = cursorPosition === first
        if (!growing || !markdown || !renderer.extendStream(source, Theme.text, Theme.replySyntax))
            renderer.render(source, markdown, color, Theme.text, Theme.proseLink, Theme.emphasis,
                            view.font, codePointSize, Theme.replySyntax)
        Qt.callLater(view.layoutPanels)
        if (last > first && (selectionStart !== first || selectionEnd !== last)) {
            const start = Math.min(first, length)
            const end = Math.min(last, length)
            select(backwards ? end : start, backwards ? start : end)
        }
    }
    function attachSelection() { referenceRequested(selectedText.replace(/\u2029/g, "\n")) }
    function askAboutSelection() { sideQuestionRequested(selectedText.replace(/\u2029/g, "\n")) }
    function copyMessage() { renderer.copySource() }
    function copyParts() { return renderer.copyParts() }
    // The workspace batches deltas already. Show the first chunk now
    // instead of putting another timer between it and the document.
    onSourceChanged: refresh(streaming)
    onFontChanged: refresh()
    onCodePointSizeChanged: refresh()
    onWidthChanged: if (ready) Qt.callLater(view.layoutPanels)
    onContentHeightChanged: if (ready) Qt.callLater(view.layoutPanels)
    onMarkdownChanged: refresh()
    // Qt's full Markdown grammar always owns the finished answer.
    onStreamingChanged: if (!streaming) refresh()
    Component.onCompleted: { ready = true; refresh() }
    onLinkActivated: link => linkRequested(link)
    MarkdownDocument { id: renderer; document: view.textDocument }
    Repeater {
        id: quoteBars
        delegate: Rectangle {
            required property rect modelData
            x: view.LayoutMirroring.enabled ? view.width - width - 2 : 2
            y: modelData.y + 1
            width: 3
            height: Math.max(0, modelData.height - 2)
            radius: 1
            color: Theme.highContrast ? Theme.text : Theme.tint(Theme.secondary, 0.65)
        }
    }
    Repeater {
        id: headers
        delegate: Rectangle {
            required property rect modelData
            x: Math.round(modelData.x)
            y: Math.round(modelData.y)
            width: Math.round(modelData.width)
            // Meet the first divider without doubling its contrast line.
            height: Math.round(modelData.height) + border.width
            topLeftRadius: Theme.toolRadius
            topRightRadius: Theme.toolRadius
            color: Theme.replyHeader
            border.width: Theme.highContrast ? 1 : 0
            border.color: Theme.tableRule
            z: -1
        }
    }
    Repeater {
        id: rules
        delegate: Rectangle {
            required property rect modelData
            x: Math.round(modelData.x)
            y: Math.round(modelData.y)
            width: Math.round(modelData.width)
            height: modelData.height
            color: Theme.tableRule
            z: -1
        }
    }
    Repeater {
        id: inlineBackgrounds
        delegate: Rectangle {
            required property rect modelData
            x: Math.round(modelData.x)
            y: Math.round(modelData.y)
            width: Math.round(modelData.width)
            height: Math.round(modelData.height)
            z: -1
            radius: Math.min(5, height / 3)
            color: Theme.inlineCode
            border.width: Theme.highContrast ? 1 : 0
            border.color: Theme.emphasis
        }
    }
    Repeater {
        model: view.panelData.length
        delegate: Item {
            id: panel
            required property int index
            readonly property var modelData: view.panelData[index]
            x: modelData.bounds.x
            y: modelData.bounds.y + 3
            width: modelData.bounds.width
            height: Math.max(0, modelData.bounds.height - 6)
            z: -1
            Rectangle {
                anchors.fill: parent
                radius: Theme.radius
                color: Theme.code
                border.width: 1
                border.color: Theme.softLine
            }
            Rectangle {
                x: 1; y: 1
                width: Math.max(0, parent.width - 2)
                height: panel.modelData.headerHeight - 1
                topLeftRadius: Theme.radius - 1
                topRightRadius: Theme.radius - 1
                color: Theme.replyHeader
            }
            // Software Shapes can escape an empty ancestor clip as a
            // code header scrolls out of view. Isolate just its two small
            // glyphs, not the message or the scrolling surface.
            Icon {
                layer.enabled: GraphicsInfo.api === GraphicsInfo.Software
                anchors.left: parent.left
                anchors.leftMargin: 12
                y: (panel.modelData.headerHeight - height) / 2
                name: "code"
                color: Theme.quiet
            }
            Label {
                anchors.left: parent.left
                anchors.leftMargin: 36
                anchors.right: parent.right
                anchors.rightMargin: 42
                height: panel.modelData.headerHeight
                textFormat: Text.PlainText
                text: panel.modelData.language || qsTr("Code")
                horizontalAlignment: Text.AlignLeft
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                font.weight: Font.Medium
                font.pointSize: Theme.smallPointSize
                color: Theme.secondary
            }
            Rectangle {
                y: panel.modelData.headerHeight
                width: parent.width
                height: 1
                color: Theme.softLine
            }
        }
    }
    // Only the button sits above the editor so dragging over code still
    // selects text and the normal context menu remains available.
    Repeater {
        model: view.panelData.length
        delegate: ActionButton {
            id: copyCode
            clipGlyph: true
            objectName: "copyCodeButton"
            required property int index
            readonly property var modelData: view.panelData[index]
            x: view.LayoutMirroring.enabled ? 6 : view.width - width - 6
            y: modelData.bounds.y + 3 + (modelData.headerHeight - height) / 2
            width: 30
            height: 28
            z: 1
            glyph: copied.running ? "check" : "copy"
            hint: copied.running ? qsTranslate("ChatTranscript", "Copied") : qsTr("Copy code block")
            onClicked: {
                renderer.copyCodeAt(modelData.position)
                copied.restart()
            }
            Timer { id: copied; interval: 1400 }
        }
    }
    Connections { target: Theme; function onModeChanged() { Qt.callLater(view.refresh) } }
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.RightButton
        onClicked: mouse => {
            messageMenu.codePosition = view.positionAt(mouse.x, mouse.y)
            messageMenu.popup()
        }
    }
    ThemedMenu {
        id: messageMenu
        property int codePosition: 0
        ThemedMenuItem { text: qsTr("Copy selected text"); enabled: view.selectedText.length > 0; onTriggered: view.copy() }
        ThemedMenuItem { text: qsTr("Copy code block"); enabled: renderer.hasCodeAt(messageMenu.codePosition); onTriggered: renderer.copyCodeAt(messageMenu.codePosition) }
        ThemedMenuItem { text: qsTr("Copy original text"); onTriggered: view.copyMessage() }
        ThemedSeparator { visible: view.canReference || view.canAskSide }
        ThemedMenuItem { visible: view.canReference; text: qsTr("Attach as reference"); enabled: view.selectedText.length > 0; onTriggered: view.attachSelection() }
        ThemedMenuItem { visible: view.canAskSide; text: qsTr("Follow up in side chat"); enabled: view.selectedText.length > 0; onTriggered: view.askAboutSelection() }
    }
}
