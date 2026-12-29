import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: view
    function findInChat() { findBar.open() }
    function focusComposer() { composer.forceActiveFocus() }
    readonly property bool canLeave: !composer.inputMethodComposing && !messageList.editingId
    required property var backend
    signal contextRequested()
    property ShortcutGuide shortcutGuide
    signal effortRequested()
    signal chatModelRequested()
    signal exportRequested(string sideChatId)
    signal renameRequested(string sideChatId, string title, string suggestion)
    readonly property var chat: backend.sideChat
    readonly property var objectApproval: chat ? backend.analysisObjectApprovals.find(
        request => request.projectId === backend.activeId && request.sessionId === backend.activeProject.sessionId && request.sideChatId === chat.id) || null : null
    readonly property var chatsWaiting: backend.analysisObjectApprovals.filter(
        request => request.projectId === backend.activeId && request.sessionId === backend.activeProject.sessionId && !!request.sideChatId)
    property bool showInherited: false
    spacing: 12
    function selectCurrent() {
        syncChooser()
        composer.restoreDraft(chat ? chat.draft : "")
    }
    function syncChooser() { chooser.currentIndex = chat ? chooser.indexOfValue(chat.id) : -1 }
    onChatChanged: { showInherited = false; Qt.callLater(selectCurrent) }
    Component.onCompleted: selectCurrent()
    RowLayout {
        Layout.fillWidth: true
        spacing: 0
        ChoiceField {
            id: chooser
            Layout.rightMargin: Theme.spaceTiny
            objectName: "sideChatChooser"
            Layout.fillWidth: true
            // The session title is part of this toolbar, not a form field.
            // The list can borrow the space under the neighbouring actions.
            quiet: true
            elide: Text.ElideMiddle
            popup.width: parent.width
            popup.x: mirrored ? width - popup.width : 0
            textRole: "label"; valueRole: "id"
            model: view.backend.sideChats.map(item => ({id: item.id, label:
                view.chatsWaiting.some(request => request.sideChatId === item.id)
                    ? qsTr("%1 · Waiting for approval").arg(item.title) : item.title}))
            onModelChanged: Qt.callLater(view.syncChooser)
            onActivated: view.backend.selectSideChat(currentValue)
            Accessible.name: qsTr("Side chat history")
        }
        ActionButton {
            groupedTool: true
            glyph: "search"
            hint: qsTranslate("ChatFindBar", "Find in chat")
            visible: findBar.available
            focusPolicy: Qt.TabFocus
            onClicked: findBar.open()
        }
        ActionButton {
            groupedTool: true
            glyph: "edit"
            glyphColor: Theme.chrome("IconEdit")
            hint: qsTranslate("Main", "Rename conversation")
            enabled: !!view.chat
            onClicked: view.renameRequested(view.chat.id, view.chat.title, "")
        }
        ActionButton {
            groupedTool: true
            glyph: "file_produce"
            hint: qsTranslate("Main", "Export conversation…")
            enabled: !!view.chat
            onClicked: view.exportRequested(view.chat.id)
        }
        ActionButton {
            groupedTool: true
            glyph: "plus"
            glyphColor: Theme.activityInk
            hint: qsTr("New side chat from the main conversation")
            onClicked: view.backend.createSideChat()
        }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spaceTiny
        ActionButton {
            objectName: "toggleInherited"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            glyph: view.showInherited ? "chevron_down" : "chevron_right"
            text: view.chat && view.chat.inheritedMessages.length > 0
                  ? qsTr("Inherited messages: %1").arg(view.chat.inheritedMessages.length)
                  : qsTr("No main conversation history · Starts independently here")
            enabled: view.chat && view.chat.inheritedMessages.length > 0
            font.pointSize: Theme.smallPointSize
            palette.buttonText: Theme.secondary
            background: Rectangle { radius: Theme.toolRadius; color: parent.hovered ? Theme.toolHover : "transparent" }
            onClicked: view.showInherited = !view.showInherited
            ThemedToolTip {
                visible: parent.hovered
                text: view.chat && view.chat.forkedAt
                    ? qsTr("Inherited on %1. Both conversations continue separately, and side answers can be quoted back into the main conversation.").arg(new Date(view.chat.forkedAt).toLocaleString(Qt.locale(), Locale.ShortFormat)) : ""
            }
        }
        Item {
            id: sideNavigation
            // Do not hide the host when empty: Row measures visible
            // buttons to reveal the outline as the answer grows.
            Layout.preferredWidth: messageList.navigationWidth
            Layout.preferredHeight: Theme.navigationHeight
        }
    }
    ChatFindBar {
        id: findBar
        Layout.fillWidth: true
        transcript: messageList
        editor: composer
        sessionKey: composer.conversationKey
    }
    ChatTranscript {
        id: messageList
        sessionKey: composer.conversationKey
        onReuseRequested: prompt => composer.insertPrompt(prompt)
        onFocusComposerRequested: composer.forceActiveFocus()
        backend: view.backend
        sideContext: true
        navigationDock: sideNavigation
        Layout.fillWidth: true; Layout.fillHeight: true
        compact: true; allowQuote: true
        sourceMessages: view.chat ? (view.showInherited ? view.chat.inheritedMessages.concat(view.chat.messages) : view.chat.messages) : []
        onLinkRequested: link => view.backend.openTextLink(link)
        onQuoteRequested: messageId => view.backend.quoteSideAnswer(messageId)
        Label {
            textFormat: Text.PlainText
            anchors.centerIn: parent; width: parent.width - 24
            visible: messageList.messages.length === 0 && !view.showInherited
            text: qsTr("Ask a question here using the inherited context.")
            horizontalAlignment: Text.AlignHCenter
            color: Theme.secondary; wrapMode: Text.Wrap
        }
    }
    ExpertTeam {
        id: experts
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        backend: view.backend
        side: true
    }
    InputQueue {
        id: inputQueue
        backend: view.backend
        side: true
        Layout.fillWidth: true
        inputs: view.chat ? view.chat.pendingInputs : []
        active: view.chat && view.chat.running
        paused: view.chat && view.chat.queuePaused
        onDiscardRequested: id => view.chat.discardQueuedInput(id)
        onResumeRequested: view.chat.resumeQueue()
    }
    ContextChips {
        Layout.fillWidth: true
        transcript: messageList
        references: view.chat ? view.chat.draftContext : []
        onRemoveRequested: index => view.backend.removeContext(index, true)
    }
    ObjectApprovalCard {
        id: approval
        visible: view.objectApproval !== null
        Layout.fillWidth: true
        Layout.bottomMargin: Theme.spaceSmall - view.spacing
        request: view.objectApproval
        onDecision: (id, allow) => view.backend.resolveAnalysisObjectApproval(id, allow)
    }
    ComposerSurface {
        id: composerBox
        editor: composer
        Layout.fillWidth: true
        // Two lines at rest, four before scrolling. Keep one full line
        // beside an approval and reserve both tool rows if they wrap.
        Layout.preferredHeight: composer.heightForLines(approval.visible ? 1 : Math.min(4, Math.max(2, composer.lineCount)))
                                + composerColumn.spacing + 2 * composerColumn.anchors.margins
                                + composerActions.implicitHeight
                                + (draftImages.visible ? draftImages.implicitHeight + composerColumn.spacing : 0)
                                + (imageWarning.visible ? imageWarning.implicitHeight + composerColumn.spacing : 0)
        ColumnLayout {
            id: composerColumn
            anchors.fill: parent; anchors.margins: 10; spacing: Theme.spaceSmall
            ImageStrip {
                id: draftImages
                Layout.fillWidth: true
                removable: true
                rootPath: view.backend?.activeProject?.imageRoot || ""
                references: view.chat ? view.chat.draftContext : []
                onRemoveRequested: index => view.backend.removeContext(index, true)
            }
            Label {
                id: imageWarning
                textFormat: Text.PlainText
                visible: composer.imageBlocked
                Layout.fillWidth: true
                color: Theme.attention
                wrapMode: Text.Wrap
                text: qsTr("Choose a model with image input or remove the images.")
            }
            ScrollPane {
                Layout.fillWidth: true; Layout.fillHeight: true; clip: true
                ChatComposer {
                    id: composer
                    objectName: "sideChatComposer"
                    commandAnchor: composerBox
                    shortcutGuide: view.shortcutGuide
                    persistentSelection: effortMenu.popup.visible || !!shortcutGuide?.visible
                    transcript: messageList
                    conversationKey: view.chat ? view.chat.id : ""
                    commands: [
                        {key: "new", icon: "plus", label: qsTr("New side chat from the main conversation"),
                         run: () => view.backend.createSideChat()},
                        {key: "context", aliases: ["attach"], icon: "link", label: qsTr("Add context…"),
                         run: () => view.contextRequested()},
                        composer.renameCommand, composer.rewindCommand, composer.advisorCommand, composer.exportCommand, experts.command, experts.batchCommand, composer.compactCommand, composer.copyCommand, composer.helpCommand,
                        effortMenu.command(() => view.effortRequested()),
                        {key: "prompts", icon: "search", label: qsTranslate("PromptHistory", "Search prompts in this chat"),
                         acceptsText: true, run: query => composer.searchPrompts(query)},
                        {key: "history", icon: "chats", label: qsTr("Side chat history"),
                         run: () => chooser.popup.open()}
                    ].concat(composer.chatRunning ? [
                        {key: "stop", icon: "stop", label: qsTr("Stop and pause the queue"), run: () => view.chat.cancel()}
                    ] : [])
                    font.pointSize: Theme.bodyPointSize
                    enabled: view.chat !== null
                    placeholderText: qsTr("Ask here · / for commands")
                    placeholderTextColor: Theme.quiet; color: Theme.text
                    selectByMouse: true; wrapMode: TextEdit.Wrap; background: null
                    onTextChanged: {
                        if (sending) return
                        if (view.chat) view.chat.setDraft(text)
                        if (activeFocus && text.endsWith("@") && !insertingPrompt && !editingCommandArgument()) { text = text.slice(0, -1); view.contextRequested() }
                    }
                    onRenameRequested: suggestion => view.renameRequested(view.chat.id, view.chat.title, suggestion)
                    onExportRequested: fileName => view.backend.exportCurrentSession(fileName, true)
                    contextUsage: view.chat ? view.chat.contextUsage : ({})
                    chatRunning: !!view.chat && view.chat.running
                    onCompactionAction: (run, action) => view.backend.manageCompaction(true, run, action)
                    onBranchBeforeRequested: messageList.previewBranch("")
                    onCompactRequested: view.backend.compactSession(true)
                    onSubmitRequested: postInput()
                    onQueueRequested: view.backend.sendSideRequest()
                }
            }
            GridLayout {
                id: composerActions
                Layout.fillWidth: true
                // Keep the send group together when the two groups no longer fit.
                columns: inputTools.implicitWidth + columnSpacing + sendTools.implicitWidth <= composerColumn.width ? 2 : 1
                columnSpacing: Theme.spaceTiny
                rowSpacing: Theme.spaceTiny
                RowLayout {
                    id: inputTools
                    Layout.fillWidth: true
                    spacing: composerActions.columnSpacing
                    RowLayout {
                        spacing: 0
                        AttachmentButton { side: true; onContextRequested: view.contextRequested() }
                        ActionButton {
                            visible: messageList.count > 2
                            objectName: "browseQuestions"
                            groupedTool: true
                            glyph: "clock"
                            hint: qsTranslate("PromptHistory", "Jump to question") + (Qt.platform.os === "osx" ? " · ⇧⌘O" : " · Ctrl+Shift+O")
                            enabled: !messageList.editingId && composer.enabled
                            onClicked: composer.browseQuestions()
                        }
                    }
                    ActionButton {
                        id: chatModel
                        objectName: "sideComposerModel"
                        glyph: "options"
                        groupedTool: true
                        hint: qsTranslate("Conversation", "Model settings… · %1").arg(
                                  view.backend.sideSessionModel?.model || qsTranslate("Conversation", "Not configured"))
                        onClicked: view.chatModelRequested()
                    }
                    ReasoningChoice {
                        id: effortMenu
                        side: true
                        objectName: "sideQuickEffort"
                        editor: composer
                        backend: view.backend
                        compact: composerColumn.width < 360
                        onPicked: composer.forceActiveFocus()
                        Layout.maximumWidth: composerColumn.width / 2
                    }
                    // With a configured model and no live run both the status
                    // and TPS may disappear. Keep the two groups on opposite
                    // edges rather than clustering Send beside the input tools.
                    Item { visible: !runState.visible; Layout.fillWidth: true }
                    Label {
                        id: runState
                        visible: !view.backend.modelConfigured || !!view.objectApproval || !!view.chat?.running
                        textFormat: Text.PlainText
                        text: view.objectApproval ? qsTr("Waiting for approval")
                              : view.chat && view.chat.running && view.chat.contextUsage.run?.revision > 0
                                ? qsTr("Analyzing…") : qsTr("Side chat")
                        color: Theme.quiet; font.pointSize: Theme.smallPointSize
                        Layout.fillWidth: true
                        Layout.preferredWidth: Math.min(implicitWidth, composerColumn.width / 3)
                        elide: Text.ElideRight
                    }
                }
                RowLayout {
                    id: sendTools
                    Layout.alignment: Qt.AlignRight
                    Layout.fillWidth: false
                    Layout.maximumWidth: composerColumn.width
                    spacing: composerActions.columnSpacing
                    OutputRateLabel {
                        session: view.chat
                        Layout.fillWidth: true
                        elide: Text.ElideRight
                    }
                    ContextMeter {
                        usage: view.chat ? view.chat.contextUsage : ({})
                        sessionBackend: view.backend
                        sideContext: true
                        onBranchRequested: id => messageList.previewBranch(id)
                        onQuoteRequested: text => composer.insertPrompt(text)
                        onSourceRequested: id => {
                            if (view.chat.inheritedMessages.some(m => m.id === id))
                                view.showInherited = true
                            Qt.callLater(() => messageList.jumpToPrompt(id))
                        }
                    }
                    ActionButton {
                        visible: view.chat && view.chat.running
                        glyph: "stop"
                        glyphColor: Theme.workspaceInk(glyph)
                        hint: qsTr("Stop and pause the queue")
                        onClicked: view.chat.cancel()
                    }
                    ActionButton {
                        primary: true
                        round: true
                        objectName: "sideSend"
                        glyph: inputQueue.queueing && !composer.canSteer ? "clock" : "send"
                        hint: composer.canSteer ? qsTr("Add to the current task") : inputQueue.queueing
                              ? qsTr("Enter to queue for the next round · Shift+Enter for a new line")
                              : qsTr("Enter to send · Shift+Enter for a new line")
                        enabled: composer.canSubmit
                        onClicked: composer.submitRequested()
                    }
                    ActionButton {
                        visible: view.chat && view.chat.running
                        glyph: "chevron_down"; hint: qsTr("Send options"); enabled: composer.canSubmit
                        onClicked: sideSendMode.open()
                        ThemedMenu {
                            id: sideSendMode; y: -height - 8
                            ThemedMenuItem {
                                text: qsTr("Add to the current task")
                                keyHint: view.backend.shortcutText("Return")
                                enabled: composer.canSteer && composer.canSubmit
                                onTriggered: composer.submitRequested()
                            }
                            ThemedMenuItem {
                                text: qsTr("Queue for the next round")
                                keyHint: view.backend.shortcutText("Ctrl+Shift+Return")
                                onTriggered: composer.queueRequested()
                            }
                        }
                    }
                }
            }
        }
        ComposerFocusArea {
            editor: composer
            y: draftImages.visible ? composerColumn.y + draftImages.y + draftImages.height : 0
            height: composerColumn.y + composerActions.y - y
        }
    }
    DraftButton {
        editor: composer
        Layout.maximumWidth: view.width
        Layout.topMargin: Theme.spaceTiny - view.spacing
    }
    Connections { target: view.chat; function onDraftChanged() { composer.restoreDraft(view.chat.draft) } }
}
