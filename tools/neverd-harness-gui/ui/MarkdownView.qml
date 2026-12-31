import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

TextEdit {
    id: view
    property Flickable viewport: null
    property string source: ""
    property bool markdown: true
    property string sourceLanguage: ""
    readonly property alias documentModel: renderer
    signal rendered()
    property bool streaming: false
    property bool ready: false
    signal linkRequested(string link)
    property var fileLinkClient: null
    property bool canReference: false
    property bool canAskSide: false
    property bool canFollowUp: false
    signal followUpRequested(string text, int start)
    signal referenceRequested(string text, int start)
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
    font.hintingPreference: Theme.baseFont.hintingPreference
    textFormat: TextEdit.RichText
    Accessible.role: Accessible.StaticText
    // Geometry changes continuously during a stream or resize. Keep copy
    // controls alive (including their focus and confirmation timers).
    property var panelData: []
    readonly property int codeActionSize: Theme.iconFaceSize + Theme.spaceTiny
    readonly property int codeActionInset: Theme.spaceSmall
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
        // A file can be recolored in place. Rebuilding the Qt document
        // momentarily collapses its height; don't let that park the
        // reader at the top. File changes reset the pane before refresh.
        const offset = sourceLanguage && viewport ? Qt.point(viewport.contentX, viewport.contentY) : null
        if (!growing || !markdown || !renderer.extendStream(source, Theme.text, Theme.replySyntax))
            renderer.render(source, markdown, color, Theme.text, Theme.proseLink, Theme.emphasis,
                            view.font, codePointSize, Theme.replySyntax, sourceLanguage)
        Qt.callLater(view.layoutPanels)
        if (last > first && (selectionStart !== first || selectionEnd !== last)) {
            const start = Math.min(first, length)
            const end = Math.min(last, length)
            select(backwards ? end : start, backwards ? start : end)
        }
        if (offset) {
            if (first === last) cursorPosition = Math.min(first, length)
            viewport.contentY = Math.min(offset.y, Math.max(0, height - viewport.height))
            viewport.contentX = Math.min(offset.x, Math.max(0, viewport.contentWidth - viewport.width))
        }
        rendered()
    }
    // A file switch can change the text, font, language and Markdown
    // representation on the same signal. Do not format the previous file
    // with the new language, or delay a chat delta behind another frame.
    function requestRender(growing = false) {
        if (sourceLanguage) Qt.callLater(view.refresh)
        else refresh(growing)
    }
    function outline() { return renderer.outline() }
    function attachSelection() { referenceRequested(selectedText.replace(/\u2029/g, "\n"), selectionStart) }
    function askAboutSelection() { sideQuestionRequested(selectedText.replace(/\u2029/g, "\n")) }
    function followUp() { followUpRequested(selectedText.replace(/\u2029/g, "\n"), selectionStart) }
    function findSelection(row) {
        const text = selectedText
        if (!text.trim() || /[\r\n\u2028\u2029]/.test(text)) return null
        return {row: row, start: selectionStart, text: text}
    }
    // A different file may already be open while its layout is queued.
    function copyMessage() { renderer.copyText(source) }
    function copyParts() { return renderer.copyParts() }
    // The workspace batches deltas already. Show the first chunk now
    // instead of putting another timer between it and the document.
    onSourceChanged: requestRender(streaming)
    onSourceLanguageChanged: requestRender()
    onFontChanged: requestRender()
    onCodePointSizeChanged: requestRender()
    onWidthChanged: if (ready) Qt.callLater(view.layoutPanels)
    onContentHeightChanged: if (ready) Qt.callLater(view.layoutPanels)
    onMarkdownChanged: requestRender()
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
            Row {
                id: caption
                anchors.left: parent.left
                anchors.leftMargin: panel.modelData.padding
                anchors.right: parent.right
                anchors.rightMargin: view.codeActionInset + Theme.spaceSmall
                                     + view.codeActionSize * (view.canReference ? 2 : 1)
                height: panel.modelData.headerHeight
                spacing: Theme.spaceSmall
                Label {
                    id: language
                    width: Math.max(0, Math.min(implicitWidth, caption.width))
                    height: parent.height
                    textFormat: Text.PlainText
                    text: panel.modelData.language || qsTr("Code")
                    elide: Text.ElideRight
                    verticalAlignment: Text.AlignVCenter
                    font.weight: Font.Medium
                    font.pointSize: Theme.basePointSize
                    color: Theme.highContrast || !panel.modelData.language ? Theme.secondary : Theme.activityInk
                }
                Label {
                    visible: language.implicitWidth + caption.spacing + implicitWidth <= caption.width
                    height: parent.height
                    textFormat: Text.PlainText
                    text: "·  " + qsTr("Lines: %1").arg(panel.modelData.lines)
                    verticalAlignment: Text.AlignVCenter
                    font.pointSize: Theme.smallPointSize
                    color: Theme.quiet
                }
            }
            Rectangle {
                y: panel.modelData.headerHeight
                width: parent.width
                height: 1
                color: Theme.softLine
            }
        }
    }
    // Only the actions sit above the editor. Quote the rendered range
    // directly, without changing the user's selection or clipboard.
    component CodeAction: ActionButton {
        required property int index
        required property int inset
        readonly property var modelData: view.panelData[index]
        clipGlyph: Theme.clipsGlyph(this, view.viewport)
        x: view.LayoutMirroring.enabled ? inset : view.width - width - inset
        y: modelData.bounds.y + 3 + (modelData.headerHeight - height) / 2
        groupedTool: true
        width: view.codeActionSize
        height: view.codeActionSize
        z: 1
    }
    Repeater {
        model: view.canReference ? view.panelData.length : 0
        delegate: CodeAction {
            objectName: "quoteCodeButton"
            inset: view.codeActionInset + view.codeActionSize
            glyph: "quote"
            hint: qsTr("Attach as reference")
            onClicked: view.referenceRequested(view.getText(modelData.position, modelData.end).replace(/\u2029/g, "\n"), modelData.position)
        }
    }
    Repeater {
        model: view.panelData.length
        delegate: CodeAction {
            objectName: "copyCodeButton"
            inset: view.codeActionInset
            glyph: copied.running ? "check" : "copy"
            glyphColor: copied.running ? Theme.resultInk : commandInk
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
            // Use the actual Markdown destination, not a guessed filename
            // from the label or the last link the mouse happened to cross.
            const link = view.linkAt(mouse.x, mouse.y)
            messageMenu.link = link
            messageMenu.filePath = link && typeof view.fileLinkClient?.fileLinkPath === "function"
                                   ? view.fileLinkClient.fileLinkPath(link) : ""
            // Keep the file name in sight above its menu.
            const line = messageMenu.filePath ? view.positionToRectangle(messageMenu.codePosition) : null
            messageMenu.popup(view, mouse.x, line ? line.y + line.height : mouse.y)
        }
    }
    ThemedMenu {
        id: messageMenu
        objectName: "renderedTextMenu"
        property int codePosition: 0
        property string link: ""
        property string filePath: ""
        // A link with no text selected needs only the file actions and
        // the original message, not a stack of unavailable selection tools.
        readonly property bool showSelection: !filePath || view.selectedText.length > 0
        ThemedMenuItem {
            objectName: "showLinkedFile"
            visible: !!messageMenu.filePath
            enabled: visible
            glyph: "folder"
            wrapLabel: true
            text: qsTr("Show in folder")
            onTriggered: view.fileLinkClient?.revealFileLink(messageMenu.link, messageMenu.filePath)
        }
        ThemedMenuItem {
            objectName: "copyLinkedPath"
            visible: !!messageMenu.filePath
            enabled: visible
            glyph: "copy"
            wrapLabel: true
            text: qsTr("Copy file path")
            onTriggered: {
                if (view.fileLinkClient?.fileLinkPath(messageMenu.link) === messageMenu.filePath)
                    renderer.copyText(messageMenu.filePath)
            }
        }
        ThemedSeparator { visible: !!messageMenu.filePath }
        ThemedMenuItem {
            visible: messageMenu.showSelection
            text: qsTr("Copy selected text")
            enabled: view.selectedText.length > 0
            onTriggered: view.copy()
        }
        ThemedMenuItem {
            visible: !messageMenu.filePath || enabled
            text: qsTr("Copy code block")
            enabled: renderer.hasCodeAt(messageMenu.codePosition)
            onTriggered: renderer.copyCodeAt(messageMenu.codePosition)
        }
        ThemedMenuItem {
            glyph: messageMenu.filePath ? "file" : ""
            text: qsTr("Copy original text")
            onTriggered: view.copyMessage()
        }
        ThemedSeparator { visible: messageMenu.showSelection && (view.canReference || view.canAskSide) }
        ThemedMenuItem {
            visible: view.canReference && messageMenu.showSelection
            text: qsTr("Attach as reference")
            enabled: view.selectedText.length > 0
            onTriggered: view.attachSelection()
        }
        ThemedMenuItem {
            visible: view.canFollowUp && messageMenu.showSelection
            text: qsTr("Ask about this passage")
            glyph: "comment"
            enabled: visible && !!view.selectedText.trim()
            onTriggered: view.followUp()
        }
        ThemedMenuItem {
            visible: view.canAskSide && messageMenu.showSelection
            text: qsTr("Follow up in side chat")
            enabled: view.selectedText.length > 0
            onTriggered: view.askAboutSelection()
        }
    }
}
