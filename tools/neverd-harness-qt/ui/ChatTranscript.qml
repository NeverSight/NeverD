import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ListView {
    id: messageList
    property var messages: []
    // Keep the reading measure while accepting wheel input in both
    // gutters. This also moves the desktop scrollbar off the last column.
    property real readingInset: 0
    property bool compact: false
    property bool allowQuote: false
    property var backend: null
    property bool sideContext: false
    // Keep unsaved text outside virtualized rows and separate from the composer.
    property string editingId: ""
    property string editBuffer: ""
    property bool editorHovered: false
    readonly property var owner: sideContext ? backend?.sideChat : backend
    readonly property bool canEdit: !!owner && !owner.running && !backend.reviewBusy
    function closeEditor() {
        editingId = ""
        editBuffer = ""
        followTail = atYEnd
    }
    signal linkRequested(string link)
    signal focusComposerRequested()
    signal quoteRequested(string messageId)
    signal reuseRequested(string prompt)
    function previewBranch(id) {
        const preview = backend.previewBranch(id, sideContext)
        if (!preview?.revision) return
        branch.selector = id
        branch.preview = preview
        branch.open()
    }
    Dialog {
        id: branch
        objectName: "branchPreview"
        property string selector: ""
        property var preview: ({})
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(460, parent ? parent.width - 48 : 460)
        modal: true
        focus: true
        padding: Theme.dialogPadding
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        onAccepted: messageList.backend.branchFromMessage(selector, messageList.sideContext, preview.revision)
        contentItem: ColumnLayout {
            spacing: Theme.spaceMedium
            Label {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                color: Theme.text; wrapMode: Text.Wrap
                text: branch.selector ? qsTr("Branch from this message")
                                      : qsTr("Branch before last compaction")
            }
            Label {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                color: Theme.secondary; wrapMode: Text.Wrap
                maximumLineCount: 3; elide: Text.ElideRight
                text: branch.preview.excerpt || ""
            }
            Label {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                color: Theme.text; wrapMode: Text.Wrap
                text: qsTr("Original messages: %1 · Summarized: %2 · Omitted: %3 (%4 later)")
                    .arg(branch.preview.kept || 0).arg(branch.preview.summarized || 0).arg(branch.preview.omitted || 0)
                    .arg(branch.preview.later || 0)
            }
            Label {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                color: Theme.secondary; wrapMode: Text.Wrap
                text: qsTr("Only public text through this message is copied. No model request is sent and no actions are undone.")
            }
            GridLayout {
                Layout.alignment: Qt.AlignRight
                columns: rejectButton.implicitWidth + acceptButton.implicitWidth + columnSpacing <= branch.availableWidth ? 2 : 1
                ActionButton {
                    id: rejectButton
                    Layout.alignment: Qt.AlignRight
                    text: qsTranslate("Main", "Cancel")
                    onClicked: branch.reject()
                }
                ActionButton {
                    id: acceptButton
                    objectName: "confirmBranch"
                    text: qsTr("Create branch")
                    primary: true
                    onClicked: branch.accept()
                }
            }
        }
    }
    function isPrompt(entry) {
        return entry.role === "user" && !entry.inherited && !entry.goalId
               && entry.status !== "pending" && entry.text.trim().length > 0
    }
    // Take a snapshot only on opening the picker, not on every stream update.
    function promptHistory() {
        const result = [], seen = new Set()
        const items = messages
        for (let i = items.length - 1; i >= 0; --i) {
            const entry = items[i]
            if (!isPrompt(entry) || seen.has(entry.text)) continue
            seen.add(entry.text)
            result.push({id: entry.id, text: entry.text, folded: entry.text.toLowerCase(), createdAt: entry.createdAt})
        }
        return result
    }
    function jumpToPrompt(messageId) {
        // The picker is a snapshot; the visible rows can change while open.
        const row = messages.findIndex(entry => entry.id === messageId)
        if (row < 0) return
        cancelFlick()
        followTail = false
        positionViewAtIndex(row, ListView.Beginning)
        followTail = atYEnd
    }
    ListModel { id: messageModel }
    function refreshMessages() {
        const items = messages
        let reset = messageModel.count > items.length
        for (let i = 0; !reset && i < messageModel.count; ++i)
            reset = messageModel.get(i).entry.id !== items[i].id
        if (reset) {
            if (editingId && !items.some(item => item.id === editingId)) closeEditor()
            tailMotion.stop()
            messageList.followTail = true
            messageModel.clear()
        }
        // Insert new messages in one batch so the view lays out once, not once per row.
        const known = messageModel.count
        if (items.length > known) {
            const added = items.slice(known)
            if (!followTail && added.some(entry => entry.role === "assistant" && entry.text))
                newReply = true
            messageModel.append(added.map(entry => ({entry: entry})))
        }
        for (let i = 0; i < known; ++i) {
            const old = messageModel.get(i).entry
            // A status change, a local edit or an updated usage count isn't
            // new answer text. Count a streaming tail only while paused.
            if (!followTail && old.status === "running" && items[i].role === "assistant"
                    && items[i].text && old.text !== items[i].text)
                newReply = true
            if (old.text !== items[i].text || old.edited !== items[i].edited || old.status !== items[i].status || old.runId !== items[i].runId
                    || old.turnUsage?.elapsedMs !== items[i].turnUsage?.elapsedMs)
                messageModel.setProperty(i, "entry", items[i])
        }
        scheduleFollow()
    }
    Component.onCompleted: refreshMessages()
    onMessagesChanged: refreshMessages()
    onHeightChanged: { selection.dismiss(); scheduleFollow() }
    // A conversation of several turns is laid out from its first message, so
    // the end is found by going there again as the content is measured.
    // The messages near the end have to outlive those moves: one created
    // anew starts short, the estimated content height collapses with it, and
    // the view chases an end that keeps moving.
    cacheBuffer: 20000
    onContentHeightChanged: scheduleFollow()

    property bool followTail: true
    property bool newReply: false
    function scheduleFollow() {
        if (!editingId && followTail && !followTimer.running) followTimer.start()
    }
    onFollowTailChanged: {
        if (followTail) {
            newReply = false
            restoreReadingPosition = null
        } else {
            followTimer.stop()
            tailMotion.stop()
        }
    }
    // Ease a few newly wrapped lines into view. Never animate a history
    // jump or fight wheel, trackpad, scrollbar or touch input.
    NumberAnimation {
        id: tailMotion
        target: messageList
        property: "contentY"
        duration: 90
        easing.type: Easing.OutCubic
        onFinished: messageList.scheduleFollow()
    }
    Timer {
        id: followTimer
        interval: 0
        onTriggered: {
            if (!messageList.followTail || messageList.atYEnd) return
            const end = messageList.originY + messageList.contentHeight - messageList.height
            const distance = end - messageList.contentY
            const last = messageList.messages[messageList.messages.length - 1]
            if (last?.status === "running" && distance > 1 && distance < messageList.height / 3) {
                if (tailMotion.running && tailMotion.to === end) return
                tailMotion.to = end
                tailMotion.restart()
            } else {
                tailMotion.stop()
                messageList.positionViewAtEnd()
            }
        }
    }
    FontMetrics { id: bodyMetrics; font.pointSize: Theme.bodyPointSize }
    // Wait for the layout pass: a text document reflows before the
    // delegates above it have reported their new heights to the view.
    property var restoreReadingPosition: null
    Connections {
        target: messageList.restoreReadingPosition ? messageList.Window.window : null
        function onFrameSwapped() {
            const restore = messageList.restoreReadingPosition
            messageList.restoreReadingPosition = null
            if (restore) restore()
        }
    }
    // When reading history, keep the line near the top under the eye
    // rather than preserving a pixel offset through a Markdown reflow.
    Connections {
        target: appearance
        function onReadingSizeAboutToChange() {
            if (!messageList.visible || messageList.followTail || messageList.editingId
                    || messageList.restoreReadingPosition) return
            const y = bodyMetrics.lineSpacing
            const x = messageList.width / 2
            const row = messageList.itemAt(x, messageList.contentY + y)
                     || messageList.itemAt(x, messageList.contentY + y + messageList.spacing)
            const body = row?.messageBody
            if (!body) return
            const pos = body.positionAt(0, Math.max(0, body.mapFromItem(messageList, 0, y).y))
            const lineY = () => body.mapToItem(messageList, 0, body.positionToRectangle(pos).y).y
            const before = lineY()
            messageList.restoreReadingPosition = () => {
                messageList.forceLayout()
                if (!body) return
                const top = messageList.originY
                const end = top + Math.max(0, messageList.contentHeight - messageList.height)
                messageList.contentY = Math.max(top, Math.min(end, messageList.contentY + lineY() - before))
            }
        }
    }
    // Mouse wheels can send a tiny pixel hint alongside an angle. A
    // trackpad, on the other hand, already includes system acceleration
    // and momentum. Apply exactly one delta, even for partial notches.
    WheelHandler {
        id: readingWheel
        enabled: !messageList.editorHovered
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.NoModifier
        onWheel: event => {
            const pixels = event.pixelDelta.y
            const angle = event.angleDelta.y
            const precise = pixels && (!angle || event.phase !== Qt.NoScrollPhase
                                        || event.device.type === PointerDevice.TouchPad)
            // Two lines of prose per system scroll line, with overlap on
            // short panes. Angle deltas are eighths of a degree (15°/step).
            const step = Math.min(messageList.height * 0.75,
                                  2 * bodyMetrics.lineSpacing * Math.max(1, Qt.styleHints.wheelScrollLines))
            const dy = precise ? pixels : angle / 120 * step
            if (!dy) return
            event.accepted = true
            messageList.cancelFlick()
            const top = messageList.originY
            const end = top + Math.max(0, messageList.contentHeight - messageList.height)
            messageList.followTail = false
            messageList.contentY = Math.max(top, Math.min(end, messageList.contentY - dy))
            messageList.followTail = messageList.atYEnd
        }
    }
    onMovementStarted: followTail = false
    onMovementEnded: followTail = atYEnd
    clip: true
    spacing: Theme.spaceSmall + Theme.spaceTiny
    onWidthChanged: { selection.dismiss(); scheduleFollow() }
    model: messageModel
    ScrollBar.vertical: ThemedScrollBar {
        active: readingWheel.active || pressed || hovered || messageList.moving
        onPressedChanged: messageList.followTail = !pressed && messageList.atYEnd
    }
    ActionButton {
        id: latest
        objectName: "jumpToLatest"
        parent: messageList
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spaceSmall
        z: 2
        visible: !messageList.editingId && !messageList.followTail && !messageList.atYEnd && messageList.contentHeight > messageList.height
        glyph: "latest"
        round: true
        font.pointSize: Theme.smallPointSize
        text: messageList.newReply ? qsTr("New reply") : ""
        leftPadding: labelled ? Theme.spaceSmall + Theme.spaceTiny : 7
        rightPadding: labelled ? Theme.spaceMedium : 7
        width: Math.min(implicitWidth, Math.max(0, messageList.width - 2 * Theme.spaceSmall))
        hint: qsTr("Jump to latest")
        Accessible.description: text
        onClicked: {
            messageList.cancelFlick()
            messageList.followTail = true
            messageList.positionViewAtEnd()
            messageList.scheduleFollow()
        }
        background: Rectangle {
            radius: height / 2
            color: latest.down ? Qt.tint(Theme.menu, Theme.pressed)
                 : latest.hovered ? Qt.tint(Theme.menu, Theme.toolHover) : Theme.menu
            border.color: latest.visualFocus || (latest.hovered && Theme.highContrast) ? Theme.focusBorder
                        : Theme.highContrast ? Theme.borderStrong : Theme.inputLine
        }
    }
    SelectionActions {
        id: selection
        parent: messageList
    }
    onContentYChanged: if (selection.visible) selection.dismiss()
    delegate: Item {
        id: messageRow
        readonly property alias messageBody: messageText
        required property var entry
        required property int index
        readonly property bool editing: !!messageList.editingId && messageList.editingId === entry.id
        function finishEdit() {
            messageList.closeEditor()
            if (editButton.visible) editButton.forceActiveFocus()
        }
        readonly property bool fromUser: entry.role === "user"
        // Who spoke shows by where a message stands: the person's in a
        // bubble at the trailing edge, the answer plain across the column.
        // A name is written only where it says more than that.
        readonly property string speaker: (entry.inherited ? qsTr("%1 · Main conversation") : "%1").arg(
            fromUser ? (entry.goalId ? qsTr("Goal") : qsTr("You"))
                     : entry.goalRound > 0 ? qsTr("NeverD · Goal round %1").arg(entry.goalRound) : "NeverD")
        readonly property bool named: !!entry.inherited || !!entry.goalId || entry.goalRound > 0
        readonly property string interruptionText: entry.contextSkipped
            ? qsTr("Interrupted. This draft was not added to the model context. Copy any text you want to reuse.")
            : qsTr("Interrupted. This turn will not resume automatically.")
        readonly property string statusText: ({running: execution.visible ? "" : qsTr("Analyzing…"), partial: qsTr("Partially completed"), failed: qsTr("Not completed"), cancelled: qsTr("Stopped"), interrupted: interruptionText, snapshot: qsTr("Partial reply captured when the side chat was created"), pending: qsTr("Will be added to the task when the current call finishes")}[entry.status] || (entry.inputKind === "steer" ? qsTr("Added to the current task") : ""))
        width: messageList.width
        height: messageColumn.implicitHeight
        onHeightChanged: {
            if (index === messageList.count - 1) messageList.scheduleFollow()
        }
        Accessible.role: Accessible.Paragraph
        Accessible.name: speaker
        HoverHandler { id: messageHover }
        ColumnLayout {
            id: messageColumn
            // Leave room for both ends of a code span at a wrapped line edge.
            x: Math.max(messageList.readingInset, messageRow.fromUser ? 0 : Theme.spaceTiny)
            width: Math.max(0, parent.width - 2 * x)
            spacing: Theme.spaceTiny
            Label {
                textFormat: Text.PlainText
                visible: messageRow.named
                text: messageRow.speaker
                color: Theme.quiet
                font.pointSize: Theme.smallPointSize
                Layout.alignment: messageRow.fromUser ? Qt.AlignRight : Qt.AlignLeft
                Layout.leftMargin: messageRow.fromUser ? 0 : 2
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
            }
            Loader {
                Layout.fillWidth: true
                active: messageRow.editing
                visible: active
                sourceComponent: Pane {
                    id: editPanel
                    objectName: "messageEditPanel"
                    padding: Theme.spaceSmall + Theme.spaceTiny
                    // Include the button's lower hit inset in the visible gutter.
                    bottomPadding: padding - Theme.spaceTiny
                    background: Rectangle {
                        radius: Theme.largeRadius
                        color: Theme.userBubble
                        border.width: Theme.highContrast ? 1 : 0
                        border.color: body.activeFocus ? Theme.focusBorder : Theme.bubbleBorder
                    }
                    property bool failed: false
                    function save() {
                        if (!saveButton.enabled) return
                        if (messageList.backend.editMessage(messageRow.entry.id, body.text, messageList.sideContext)) {
                            messageRow.finishEdit()
                            return
                        }
                        failed = true
                        body.forceActiveFocus()
                    }
                    contentItem: ColumnLayout {
                        spacing: 0
                        ScrollView {
                            Layout.fillWidth: true
                            // Keep the scroll bar in the gutter and the actions outside the scroll area.
                            Layout.leftMargin: -editPanel.padding
                            Layout.rightMargin: -editPanel.padding
                            Layout.preferredHeight: Math.max(44, Math.min(Math.ceil(body.contentHeight),
                                                                        Math.floor(messageList.height * 0.45)))
                            clip: true
                            contentWidth: availableWidth
                            ScrollBar.vertical: ThemedScrollBar {}
                            TextArea {
                                id: body
                                objectName: "messageEditor"
                                Accessible.name: qsTr("Edit message")
                                hoverEnabled: true
                                Binding {
                                    target: messageList
                                    property: "editorHovered"
                                    value: body.hovered
                                }
                                ContextMenu.menu: EditMenu { editor: body }
                                textFormat: TextEdit.PlainText
                                selectByMouse: true
                                wrapMode: TextEdit.Wrap
                                font.pointSize: Theme.bodyPointSize
                                color: Theme.text
                                selectionColor: Theme.passageSelection
                                selectedTextColor: Theme.passageSelectionText
                                padding: 0
                                leftPadding: editPanel.padding
                                rightPadding: editPanel.padding
                                background: null
                                Component.onCompleted: {
                                    text = messageList.editBuffer
                                    if (messageRow.fromUser) cursorPosition = length
                                    forceActiveFocus()
                                }
                                onTextChanged: {
                                    if (messageRow.editing) messageList.editBuffer = text
                                    editPanel.failed = false
                                }
                                Keys.onPressed: event => {
                                    if (inputMethodComposing) return
                                    if (event.key === Qt.Key_Escape) {
                                        event.accepted = true
                                        messageRow.finishEdit()
                                    } else if ((event.key === Qt.Key_Enter || event.key === Qt.Key_Return)
                                               && (event.modifiers & Qt.ControlModifier)) {
                                        event.accepted = true
                                        editPanel.save()
                                    }
                                }
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: editPanel.failed
                            textFormat: Text.PlainText
                            text: qsTr("Could not save this edit.")
                            wrapMode: Text.Wrap
                            color: Theme.error
                            font.pointSize: Theme.smallPointSize
                        }
                        GridLayout {
                            id: editActions
                            // Equal shares of the *sum* can still clip the longer translation.
                            readonly property real buttonWidth: Math.max(cancelButton.implicitWidth, saveButton.implicitWidth)
                            // The loader has the column width before the pane is polished.
                            columns: 2 * buttonWidth + columnSpacing + 2 * editPanel.padding <= messageColumn.width ? 2 : 1
                            columnSpacing: 6
                            rowSpacing: 0 // The two vertical insets already leave a small gap.
                            Layout.alignment: Qt.AlignRight
                            Layout.fillWidth: false
                            Keys.onEscapePressed: messageRow.finishEdit()
                            ActionButton {
                                id: cancelButton
                                compactFace: true
                                font.pointSize: Theme.smallPointSize
                                objectName: "cancelMessageEdit"
                                Layout.preferredWidth: editActions.buttonWidth
                                Layout.fillWidth: true
                                text: qsTranslate("Main", "Cancel")
                                hint: text + " · Esc"
                                onClicked: messageRow.finishEdit()
                            }
                            ActionButton {
                                id: saveButton
                                compactFace: true
                                font.pointSize: Theme.smallPointSize
                                objectName: "saveMessage"
                                Layout.preferredWidth: editActions.buttonWidth
                                Layout.fillWidth: true
                                text: qsTranslate("FunctionModesEditor", "Save")
                                hint: text + " · " + (Qt.platform.os === "osx" ? "⌘↵" : "Ctrl+↵")
                                primary: true
                                enabled: messageList.canEdit && body.text.trim().length > 0
                                onClicked: editPanel.save()
                            }
                        }
                    }
                }
                onLoaded: {
                    messageList.forceLayout()
                    messageList.positionViewAtIndex(messageRow.index, ListView.Contain)
                }
            }
            Rectangle {
                id: bubble
                visible: !messageRow.editing
                TextMetrics { id: userMetrics; text: messageRow.fromUser ? messageRow.entry.text : ""; font: messageText.font }
                // The person's words are as wide as they are, within four
                // fifths of the column; an answer takes the column.
                Layout.preferredWidth: messageRow.fromUser
                    ? Math.min(messageColumn.width * 0.8, Math.max(64, Math.ceil(userMetrics.advanceWidth) + 2 * Theme.spaceMedium + 2))
                    : messageColumn.width
                Layout.alignment: messageRow.fromUser ? Qt.AlignRight : Qt.AlignLeft
                implicitHeight: bubbleContent.implicitHeight + (messageRow.fromUser ? 22 : 0)
                radius: messageRow.fromUser ? Math.min(Theme.largeRadius, height / 2) : 0
                color: messageRow.fromUser ? Theme.userBubble : Theme.assistantBubble
                // High contrast, whose fills are one, outlines the bubble.
                border.width: messageRow.fromUser ? 1 : 0
                border.color: Theme.bubbleBorder
                antialiasing: true
                ColumnLayout {
                    id: bubbleContent
                    anchors.left: parent.left; anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.leftMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                    anchors.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                    anchors.topMargin: messageRow.fromUser ? 11 : 0
                    spacing: Theme.spaceMedium - Theme.spaceTiny
                    MarkdownView {
                        id: messageText
                        Layout.fillWidth: true
                        source: messageRow.entry.text
                        visible: messageRow.fromUser || source.length > 0
                        canReference: messageList.backend !== null
                        canAskSide: messageList.backend !== null && !messageList.sideContext
                        onReferenceRequested: text => {
                            messageList.backend.attachSelection(text, qsTr("Conversation selection"), messageList.sideContext)
                            messageList.focusComposerRequested()
                        }
                        // TextEdit finalizes the selection on release. Wait for it,
                        // and never treat a find hit or stream reflow as a gesture.
                        PointHandler {
                            acceptedButtons: Qt.LeftButton
                            onActiveChanged: {
                                if (active) selection.dismiss()
                                else Qt.callLater(selection.showFor, messageText)
                            }
                        }
                        Keys.onReleased: event => {
                            if (event.modifiers & Qt.ShiftModifier || event.matches(StandardKey.SelectAll))
                                Qt.callLater(selection.showFor, messageText)
                        }
                        Keys.onTabPressed: event => {
                            event.accepted = selection.source === messageText
                            if (event.accepted) selection.focusFirst()
                        }
                        Keys.onEscapePressed: event => {
                            event.accepted = selection.source === messageText
                            if (event.accepted) selection.dismiss()
                        }
                        onSideQuestionRequested: text => messageList.backend.createSideChatFromSelection(text)
                        streaming: messageRow.entry.status === "running"
                        onLinkRequested: link => messageList.linkRequested(link)
                        onContentHeightChanged: {
                            if (messageRow.index === messageList.count - 1) messageList.scheduleFollow()
                        }
                    }
                    ExecutionView {
                        id: execution
                        // Old conversations predate hasExecution. Keep their
                        // logs accessible without opening each one to count it.
                        visible: !!runId && !messageRow.fromUser && backend !== null
                                 && (active || messageRow.entry.turnUsage?.hasExecution !== false)
                        hasReply: messageText.source.length > 0
                        Layout.fillWidth: true
                        backend: messageList.backend
                        runId: messageRow.entry.runId || ""
                        active: messageRow.entry.status === "running"
                        usage: {
                            if (!active || !backend) return {}
                            const owner = messageList.sideContext ? backend.sideChat : backend
                            return owner ? owner.contextUsage : {}
                        }
                        onOpened: {
                            if (messageRow.index === messageList.count - 1) messageList.scheduleFollow()
                        }
                    }
                }
            }
            // A long interruption notice needs the full width, especially
            // next to elapsed time and the three actions in a side chat.
            Label {
                objectName: "messageStatus"
                Layout.fillWidth: true
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                textFormat: Text.PlainText
                visible: !messageRow.editing && messageRow.statusText.length > 0
                text: messageRow.statusText
                color: messageRow.entry.status === "failed" ? Theme.error : Theme.secondary
                font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap
                horizontalAlignment: messageRow.fromUser ? Text.AlignRight : Text.AlignLeft
            }
            // Under a message, reveal its time and actions on hover or focus.
            RowLayout {
                visible: !messageRow.editing
                Layout.fillWidth: true
                Layout.leftMargin: messageRow.fromUser ? 0 : -Math.min(6, messageColumn.x)
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceSmall : 0
                layoutDirection: messageRow.fromUser ? Qt.RightToLeft : Qt.LeftToRight
                spacing: 2
                readonly property bool shown: messageHover.hovered || copyButton.activeFocus || quoteButton.activeFocus
                                              || copyButton.hovered || quoteButton.hovered || copyTimer.running
                                              || editButton.hovered || editButton.activeFocus
                                              || branchButton.hovered || branchButton.activeFocus
                                              || reuseButton.hovered || reuseButton.activeFocus
                // Keep timing visible, and the full accounting one click
                // away. Reserve the whole column for it, even in side chat.
                ActionButton {
                    id: usageToggle
                    clipGlyph: true
                    objectName: "usageToggle"
                    visible: stats.elapsed.length > 0
                    implicitHeight: Math.max(28, implicitContentHeight + 2 * Theme.spaceTiny)
                    chip: true
                    checkable: true
                    glyph: "clock"
                    text: stats.elapsed
                    font.pointSize: Theme.smallPointSize
                    hint: checked ? qsTr("Hide token usage") : qsTr("Show token usage")
                    Accessible.description: stats.text
                }
                // Keep the actions beside the bubble, even after an edit.
                Label {
                    visible: !!messageRow.entry.edited
                    textFormat: Text.PlainText
                    text: qsTr("Edited")
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                    Layout.leftMargin: 6
                    Layout.rightMargin: 6
                    Layout.maximumWidth: messageColumn.width / 3
                    elide: Text.ElideRight
                }
                Item { visible: !messageRow.fromUser; Layout.fillWidth: true }
                ActionButton {
                    id: copyButton
                    clipGlyph: true
                    glyph: copyTimer.running ? "check" : "copy"
                    hint: copyTimer.running ? qsTr("Copied") : qsTr("Copy")
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: { messageText.copyMessage(); copyTimer.restart() }
                    Timer { id: copyTimer; interval: 1500 }
                }
                ActionButton {
                    id: branchButton
                    clipGlyph: true
                    objectName: "branchMessage:" + messageRow.entry.id
                    glyph: "graph"
                    hint: qsTr("Branch from this message")
                    visible: !!messageList.backend && !!messageRow.entry.id && !messageList.editingId
                             && messageRow.entry.text.trim().length > 0
                             && (messageRow.fromUser ? messageRow.entry.status === "saved"
                                : messageRow.entry.role === "assistant" &&
                                  (messageRow.entry.status === "succeeded" || messageRow.entry.status === "partial"))
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: messageList.previewBranch(messageRow.entry.id)
                }
                ActionButton {
                    id: editButton
                    clipGlyph: true
                    objectName: "editMessage:" + messageRow.entry.id
                    visible: !!messageRow.entry.id && !messageRow.entry.inherited && !messageRow.entry.goalId
                             && messageRow.entry.inputKind !== "steer" && messageRow.entry.status !== "snapshot"
                             && messageRow.entry.status !== "running" && messageRow.entry.status !== "pending"
                             && messageList.canEdit && !messageList.editingId
                    glyph: "edit"
                    hint: qsTr("Edit message")
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: {
                        messageList.followTail = false
                        messageList.editBuffer = messageRow.entry.text
                        messageList.editingId = messageRow.entry.id
                    }
                }
                ActionButton {
                    id: reuseButton
                    clipGlyph: true
                    objectName: "reusePrompt"
                    visible: messageList.isPrompt(messageRow.entry)
                    glyph: "reuse"
                    hint: qsTr("Add to draft")
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: messageList.reuseRequested(messageRow.entry.text)
                }
                ActionButton {
                    id: quoteButton
                    clipGlyph: true
                    visible: messageList.allowQuote && !messageRow.fromUser && messageRow.entry.status !== "running"
                    glyph: "quote"
                    hint: qsTr("Quote in the main conversation draft")
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: messageList.quoteRequested(messageRow.entry.id)
                }
                Label {
                    textFormat: Text.PlainText
                    opacity: parent.shown ? 1 : 0
                    visible: messageColumn.width >= 360 || (!messageRow.entry.edited && !usageToggle.visible)
                    elide: Text.ElideRight
                    text: new Date(messageRow.entry.createdAt).toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                    Layout.leftMargin: 6
                    Layout.rightMargin: 6
                }
                Item { visible: messageRow.fromUser; Layout.fillWidth: true }
            }
            TurnUsageLabel {
                id: stats
                objectName: "turnUsage"
                visible: !messageRow.editing && usageToggle.checked && text.length > 0
                Layout.fillWidth: true
                lineWidth: messageColumn.width
                compact: messageList.compact
                usage: messageRow.fromUser || messageRow.entry.status === "running"
                       ? null : messageRow.entry.turnUsage || null
            }
        }
    }
}
