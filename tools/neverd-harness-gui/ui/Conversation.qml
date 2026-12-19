import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Surface {
    id: conversation
    readonly property alias canFind: findBar.available
    function findInChat() { findBar.open() }
    readonly property bool canLeave: !composer.inputMethodComposing && !messageList.editingId
    readonly property alias canSwitchByKey: nextChat.enabled
    function focusComposer() { composer.forceActiveFocus() }
    required property var backend
    readonly property var objectApproval: backend.analysisObjectApprovals.find(
        request => request.projectId === backend.activeId && request.sessionId === backend.activeProject.sessionId && !request.sideChatId) || null
    readonly property bool approvalVisible: objectApproval !== null && backend.previewTitle.length === 0
    signal createRequested()
    signal openRequested()
    signal addObjectRequested()
    signal filesRequested()
    signal modelSettingsRequested()
    property ShortcutGuide shortcutGuide
    signal effortRequested()
    signal renameRequested(string suggestion)
    signal resumeRequested(string query)
    signal goalRequested(string objective)
    signal settingsRequested()
    signal panelRequested(string kind)
    signal contextRequested()
    color: Theme.content
    radius: Theme.workspaceRadius

    // Follow sidebar order even if the projects column is folded. The
    // original conversation has an empty id, not a missing selection.
    function cycleChat(step) {
        const project = backend.projects.find(p => p.id === backend.activeId)
        if (!project || project.sessions.length < 2) return
        const chats = project.sessions
        const index = chats.findIndex(chat => chat.id === backend.activeProject.sessionId)
        if (index < 0) return
        backend.selectSession(project.id, chats[(index + step + chats.length) % chats.length].id)
    }
    Shortcut {
        id: nextChat
        // Qt maps Control to Command on macOS. Keep Command+Tab for the OS.
        sequence: Qt.platform.os === "osx" ? "Meta+Tab" : "Ctrl+Tab"
        enabled: composer.activeFocus && !composer.localCommand && conversation.canLeave
        autoRepeat: false
        onActivated: conversation.cycleChat(1)
    }
    Shortcut {
        sequence: Qt.platform.os === "osx" ? "Meta+Shift+Tab" : "Ctrl+Shift+Tab"
        enabled: nextChat.enabled
        autoRepeat: false
        onActivated: conversation.cycleChat(-1)
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.topMargin: Theme.spaceMedium
        anchors.bottomMargin: Theme.spaceSmall
        // One reading column, in the middle of the pane.
        anchors.leftMargin: Math.max(Theme.spaceLarge, (parent.width - Theme.readingWidth) / 2)
        anchors.rightMargin: Math.max(Theme.spaceLarge, (parent.width - Theme.readingWidth) / 2)
        spacing: Theme.spaceMedium
        RowLayout {
            // The window's top strip names the project; a file being read
            // names itself here, with the ways back.
            visible: conversation.backend.previewTitle.length > 0
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                Label {
                    text: conversation.backend.previewTitle
                    textFormat: Text.PlainText
                    color: Theme.text
                    font.weight: Font.Medium
                    font.pointSize: Theme.titlePointSize
                    Layout.fillWidth: true
                    elide: Text.ElideMiddle
                }
                Label {
                    textFormat: Text.PlainText
                    text: qsTr("Project file preview")
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                }
            }
            ActionButton {
                text: qsTr("Attach file")
                onClicked: conversation.backend.attachPreview()
            }
            ActionButton {
                text: qsTr("Back to conversation")
                onClicked: conversation.backend.closePreview()
            }
        }
        GoalStrip {
            visible: !!conversation.backend.goal.id && conversation.backend.previewTitle.length === 0
            Layout.fillWidth: true
            backend: conversation.backend
            onEditRequested: conversation.goalRequested("")
        }
        ScrollPane {
            id: previewPane
            visible: conversation.backend.previewTitle.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            MarkdownView {
                viewport: previewPane.contentItem
                width: parent.width
                source: conversation.backend.previewText
                markdown: /\.(md|markdown)$/i.test(conversation.backend.previewTitle)
                onLinkRequested: link => conversation.backend.openTextLink(link)
                canReference: true; canAskSide: true
                onReferenceRequested: text => conversation.backend.attachSelection(text, conversation.backend.previewTitle)
                onSideQuestionRequested: text => conversation.backend.createSideChatFromSelection(text)
            }
        }
        Item {
            visible: conversation.backend.previewTitle.length === 0 && conversation.backend.messages.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            // What the window is for, in its one large line, in the middle
            // of the pane and a little above it.
            ColumnLayout {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.verticalCenter: parent.verticalCenter
                anchors.verticalCenterOffset: -parent.height / 12
                width: Math.min(parent.width, 600)
                spacing: Theme.spaceMedium - Theme.spaceTiny
                Label {
                    textFormat: Text.PlainText
                    text: conversation.backend.activeId ? qsTr("Bring your leads together here") : qsTr("Your next research project starts here")
                    color: Theme.text
                    font.pointSize: Theme.heroPointSize
                    font.weight: Font.Medium
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Label {
                    textFormat: Text.PlainText
                    text: conversation.backend.activeId
                          ? qsTr("Add related programs, libraries or drivers, and keep questions, notes and object memory in one project.")
                          : qsTr("One project, one working directory. Keep related analysis objects together and leave a research log you can build on.")
                    color: Theme.secondary
                    font.pointSize: Theme.bodyPointSize
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                    // Let a short translation fit on one line. Keep the
                    // narrower measure for text that needs to wrap.
                    Layout.maximumWidth: implicitWidth <= parent.width ? parent.width : 480
                    Layout.alignment: Qt.AlignHCenter
                }
                RowLayout {
                    spacing: Theme.spaceSmall
                    Layout.topMargin: Theme.spaceSmall
                    Layout.alignment: Qt.AlignHCenter
                    ActionButton {
                        // The window's main button until it has something
                        // to send: then the composer's is.
                        primary: !conversation.backend.activeId || (conversation.backend.activeProject.objects || []).length === 0
                        text: conversation.backend.activeId ? qsTr("Add analysis object…") : qsTr("New project")
                        onClicked: conversation.backend.activeId ? conversation.addObjectRequested() : conversation.createRequested()
                    }
                    ActionButton {
                        text: conversation.backend.activeId ? qsTr("Project files") : qsTr("Open project…")
                        onClicked: conversation.backend.activeId ? conversation.filesRequested() : conversation.openRequested()
                    }
                }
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
            readingInset: parent.anchors.leftMargin
            Layout.leftMargin: -readingInset
            Layout.rightMargin: -readingInset
            onReuseRequested: prompt => composer.insertPrompt(prompt)
            onFocusComposerRequested: composer.forceActiveFocus()
            backend: conversation.backend
            visible: conversation.backend.previewTitle.length === 0 && conversation.backend.messages.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            messages: conversation.backend.messages
            onLinkRequested: link => conversation.backend.openTextLink(link)
        }
        InputQueue {
            id: inputQueue
            backend: conversation.backend
            Layout.fillWidth: true
            inputs: conversation.backend.pendingInputs
            active: conversation.backend.running
            paused: conversation.backend.queuePaused
            onDiscardRequested: inputId => conversation.backend.discardQueuedInput(inputId)
            onResumeRequested: conversation.backend.resumeInputQueue()
        }
        ContextChips {
            Layout.fillWidth: true
            transcript: messageList
            references: conversation.backend.draftContext
            onRemoveRequested: index => conversation.backend.removeContext(index)
        }
        ObjectApprovalCard {
            visible: conversation.approvalVisible
            Layout.fillWidth: true
            Layout.bottomMargin: Theme.spaceSmall - Theme.spaceMedium
            request: conversation.objectApproval
            onDecision: (id, allow) => conversation.backend.resolveAnalysisObjectApproval(id, allow)
        }
        Rectangle {
            id: composerBox
            visible: conversation.backend.activeId.length > 0 && conversation.backend.previewTitle.length === 0
            Layout.fillWidth: true
            implicitHeight: composerColumn.implicitHeight + 2 * composerColumn.anchors.margins
            color: Theme.composer
            radius: Theme.chatRadius
            border.width: 1
            border.color: composer.activeFocus ? Theme.draftFocus : Theme.inputLine
            antialiasing: true
            Behavior on border.color { ColorAnimation { duration: 140 } }
            ColumnLayout {
                id: composerColumn
                anchors.fill: parent
                anchors.margins: Theme.spaceMedium - Theme.spaceTiny
                spacing: Theme.spaceSmall
                ScrollPane {
                    Layout.fillWidth: true
                    // Two lines to begin with, eight before it scrolls, by
                    // the lines as they are laid out: a line of mixed
                    // scripts is taller than the font's.
                    Layout.preferredHeight: Math.min(Math.max(composer.implicitHeight, Math.ceil(composer.linePitch * 2) + 8),
                                                     Math.ceil(composer.linePitch * 8) + 8)
                    clip: true
                    ChatComposer {
                        id: composer
                        objectName: "requestComposer"
                        commandAnchor: composerBox
                        shortcutGuide: conversation.shortcutGuide
                        persistentSelection: effortMenu.popup.visible || !!shortcutGuide?.visible
                        transcript: messageList
                        conversationKey: scope.sessionKey()
                        commands: [
                            {key: "new", icon: "plus", label: qsTranslate("ProjectSidebar", "New conversation"),
                             run: () => conversation.backend.createSession(conversation.backend.activeId)},
                            {key: "model", icon: "options", label: qsTranslate("ModelSettings", "Model and analysis settings"),
                             run: () => conversation.modelSettingsRequested()},
                            effortMenu.command(() => conversation.effortRequested()),
                            {key: "history", icon: "search", label: qsTranslate("PromptHistory", "Search prompts in this chat"),
                             acceptsText: true, run: query => composer.searchPrompts(query)},
                            {key: "goal", icon: "bookmark", label: qsTranslate("GoalEditor", "Persistent goal"),
                             acceptsText: !composer.chatRunning, run: value => conversation.goalRequested(value)},
                            {key: "context", aliases: ["attach"], icon: "link", label: qsTr("Add context… · @"),
                             run: () => conversation.contextRequested()},
                            {key: "side", aliases: ["chat"], icon: "comment", label: qsTranslate("Main", "Side chat"),
                             run: () => conversation.panelRequested("chat")},
                            {key: "files", icon: "folder", label: qsTr("Project files"), run: () => conversation.filesRequested()},
                            composer.renameCommand, composer.rewindCommand, composer.advisorCommand,
                            {key: "resume", icon: "clock", label: qsTranslate("Main", "Search projects and conversations"),
                             acceptsText: true, run: query => conversation.resumeRequested(query)},
                            composer.exportCommand, composer.compactCommand, composer.copyCommand, composer.helpCommand,
                            {key: "progress", icon: "graph", label: qsTranslate("Main", "Analysis progress"),
                             run: () => conversation.panelRequested("progress")},
                            {key: "research", aliases: ["log"], icon: "file", label: qsTranslate("Main", "Research log"),
                             run: () => conversation.panelRequested("research")},
                            {key: "evidence", icon: "search", label: qsTranslate("Main", "Function evidence"),
                             run: () => conversation.panelRequested("evidence")},
                            {key: "review", icon: "review", label: qsTranslate("Main", "Change review"),
                             run: () => conversation.panelRequested("review")},
                            {key: "memory", icon: "archive", label: qsTranslate("Main", "Object memory"),
                             run: () => conversation.panelRequested("memory")},
                            {key: "settings", aliases: ["config"], icon: "settings", label: qsTranslate("ProjectSidebar", "Workspace settings…"),
                             run: () => conversation.settingsRequested()}
                        ].concat(composer.chatRunning ? [
                            {key: "stop", icon: "stop", label: qsTr("Stop the current task and pause the queue"),
                             run: () => conversation.backend.cancelRun()}
                        ] : [])
                        readonly property real linePitch: contentHeight / Math.max(1, lineCount)
                        placeholderText: qsTr("Ask a question, or type / for commands")
                        placeholderTextColor: Theme.quiet
                        color: Theme.text
                        selectByMouse: true
                        wrapMode: TextEdit.Wrap
                        font.pointSize: Theme.bodyPointSize
                        topPadding: 4
                        bottomPadding: 4
                        leftPadding: 6
                        rightPadding: 6
                        background: null
                        onTextChanged: {
                            conversation.backend.setDraft(text)
                            if (activeFocus && text.endsWith("@") && !insertingPrompt && !editingCommandArgument()) {
                                text = text.slice(0, -1)
                                conversation.contextRequested()
                            }
                        }
                        Component.onCompleted: restoreDraft(conversation.backend.draft)
                        onRenameRequested: suggestion => conversation.renameRequested(suggestion)
                        onExportRequested: fileName => conversation.backend.exportCurrentSession(fileName, false)
                        contextUsage: conversation.backend.contextUsage
                        chatRunning: conversation.backend.running
                        onCompactionAction: (run, action) => conversation.backend.manageCompaction(false, run, action)
                        onBranchBeforeRequested: messageList.previewBranch("")
                        onCompactRequested: conversation.backend.compactSession(false)
                        onSubmitRequested: conversation.backend.sendRequest(scope.currentIndex > 0 ? scope.currentValue : "")
                    }
                }
                GridLayout {
                    id: composerActions
                    objectName: "requestActions"
                    Layout.fillWidth: true
                    // Wrap whole groups, not individual actions. At maximum
                    // text size even the two left groups may need separate rows.
                    // Show as much of the model ID as survives between the two
                    // fixed groups. Shrink its name before adding another row.
                    readonly property real modelSpace: composerColumn.width - inputTools.implicitWidth
                        - sendTools.implicitWidth - 3 * columnSpacing
                        - (effortMenu.visible ? effortMenu.implicitWidth + columnSpacing : 0)
                    readonly property real leftWidth: inputTools.implicitWidth + columnSpacing + analysisTools.implicitWidth
                    columns: leftWidth > composerColumn.width ? 1
                           : leftWidth + columnSpacing + sendTools.implicitWidth > composerColumn.width ? 2 : 3
                    columnSpacing: Theme.spaceTiny
                    rowSpacing: Theme.spaceTiny
                    RowLayout {
                        id: inputTools
                        spacing: composerActions.columnSpacing
                        ActionButton { glyph: "plus"; hint: qsTr("Add context… · @"); onClicked: conversation.contextRequested() }
                        ActionButton {
                            visible: messageList.count > 2
                            objectName: "browseQuestions"
                            glyph: "clock"
                            hint: qsTranslate("PromptHistory", "Jump to question") + (Qt.platform.os === "osx" ? " · ⇧⌘O" : " · Ctrl+Shift+O")
                            enabled: !messageList.editingId && composer.enabled
                            onClicked: composer.browseQuestions()
                        }
                        ChoiceField {
                            id: scope
                            objectName: "requestScope"
                            quiet: true
                            font.pointSize: Theme.smallPointSize
                            // Allow more room on a narrow pane where model and send
                            // actions can wrap onto their own row.
                            TextMetrics { id: scopeText; font: scope.font; text: scope.displayText }
                            Layout.preferredWidth: Math.min(Math.ceil(scopeText.advanceWidth) + scope.leftPadding + scope.rightPadding + 6,
                                                            composerColumn.width * (composerColumn.width < 480 ? 0.60 : 1 / 3))
                            popup.y: -popup.height - Theme.spaceTiny
                            textRole: "name"
                            valueRole: "id"
                            model: [{id: "", name: qsTr("Whole project")}].concat(conversation.backend.activeProject.objects || [])
                            // Sidebar titles and run status also refresh the workspace.
                            // Keep the user's scope with its own conversation.
                            property var selections: ({})
                            function sessionKey() {
                                const project = conversation.backend.activeProject
                                return project.id + "/" + project.sessionId
                            }
                            onActivated: {
                                selections[sessionKey()] = currentValue
                                composer.forceActiveFocus()
                            }
                            onModelChanged: {
                                const id = selections[sessionKey()]
                                currentIndex = id ? Math.max(0, model.findIndex(item => item.id === id)) : 0
                            }
                            palette.text: Theme.text
                            palette.buttonText: Theme.text
                            palette.button: Theme.raised
                            palette.base: Theme.raised
                            Accessible.name: qsTr("Analysis scope for this request")
                        }
                    }
                    RowLayout {
                        id: analysisTools
                        Layout.fillWidth: true
                        spacing: composerActions.columnSpacing
                        Item { Layout.fillWidth: true }
                        ActionButton {
                            objectName: "composerModel"
                            chip: text.length > 0
                            font.pointSize: Theme.smallPointSize
                            elideMode: Text.ElideMiddle
                            text: composerActions.modelSpace >= 128 ? (conversation.backend.modelConfigured ? conversation.backend.modelSettings.model : qsTr("Configure model…")) : ""
                            glyph: "options"
                            hint: qsTr("Model settings… · %1").arg(conversation.backend.modelSettings.model || qsTr("Not configured"))
                            Layout.maximumWidth: text ? Math.min(200, composerActions.modelSpace) : implicitWidth
                            onClicked: conversation.modelSettingsRequested()
                        }
                        ReasoningChoice {
                            id: effortMenu
                            objectName: "quickEffort"
                            editor: composer
                            backend: conversation.backend
                            compact: composerColumn.width < 585
                            onPicked: composer.forceActiveFocus()
                        }
                    }
                    RowLayout {
                        id: sendTools
                        Layout.columnSpan: composerActions.columns === 2 ? 2 : 1
                        Layout.alignment: Qt.AlignRight
                        Layout.fillWidth: false
                        Layout.maximumWidth: composerColumn.width
                        spacing: composerActions.columnSpacing
                        OutputRateLabel {
                            session: conversation.backend
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                        }
                        ContextMeter {
                            usage: conversation.backend.contextUsage
                            sessionBackend: conversation.backend
                            compact: conversation.width < 660
                            onBranchRequested: id => messageList.previewBranch(id)
                            onSourceRequested: id => messageList.jumpToPrompt(id)
                        }
                        ActionButton {
                            visible: conversation.backend.running
                            glyph: "stop"; hint: qsTr("Stop the current task and pause the queue")
                            onClicked: conversation.backend.cancelRun()
                        }
                        ActionButton {
                            objectName: "requestSend"
                            glyph: inputQueue.queueing ? "clock" : "send"
                            hint: inputQueue.queueing ? qsTr("Queue for the next round · Enter") : qsTr("Send · Enter")
                            primary: true
                            round: true
                            enabled: composer.canSubmit
                            onClicked: composer.submitRequested()
                        }
                        ActionButton {
                            visible: conversation.backend.running
                            glyph: "chevron_down"; hint: qsTr("Send options")
                            enabled: composer.canSubmit
                            onClicked: sendMode.open()
                            ThemedMenu {
                                id: sendMode
                                y: -height - 8
                                ThemedMenuItem { text: qsTr("Add to the current task"); onTriggered: conversation.backend.submitRequest(scope.currentIndex > 0 ? scope.currentValue : "", "steer") }
                                ThemedMenuItem { text: qsTr("Queue for the next round"); onTriggered: conversation.backend.submitRequest(scope.currentIndex > 0 ? scope.currentValue : "", "queue") }
                            }
                        }
                    }
                }
            }
            ComposerFocusArea {
                editor: composer
                height: composerColumn.y + composerActions.y
            }
        }
        // Never let a long hint widen the composer. Allocate from the
        // pane inward: drop the key reminder first, then elide the status.
        Item {
            id: composerFooter
            visible: composerBox.visible
            readonly property bool busy: conversation.approvalVisible
                || (conversation.backend.running && conversation.backend.contextUsage.run?.revision > 0)
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.navigationHeight
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceMedium
            Layout.topMargin: Theme.spaceTiny - Theme.spaceMedium
            DraftButton {
                id: parked
                editor: composer
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, composerFooter.busy ? parent.width / 2 : parent.width)
            }
            Label {
                id: composerStatus
                visible: !parked.visible || composerFooter.busy
                anchors.left: parked.visible ? parked.right : parent.left
                anchors.leftMargin: Theme.spaceSmall
                anchors.right: keys.visible ? keys.left : parent.right
                anchors.rightMargin: keys.visible ? Theme.spaceSmall : 0
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.PlainText
                text: conversation.approvalVisible ? qsTr("Waiting for approval")
                      : composerFooter.busy ? qsTr("Analyzing · Object progress is in the sidebar.")
                      : qsTr("Conversations and evidence are saved in the current project.")
                color: Theme.quiet
                font.pointSize: Theme.smallPointSize
                elide: Text.ElideRight
            }
            Label {
                id: keys
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.PlainText
                visible: !composer.localCommand && (composerStatus.visible ? composerStatus.implicitWidth : 0)
                         + (parked.visible ? parked.implicitWidth : 0) + implicitWidth + 2 * Theme.spaceSmall <= parent.width
                text: inputQueue.queueing ? qsTranslate("SideChatView", "Enter to queue for the next round · Shift+Enter for a new line")
                                          : qsTr("Enter to send · Shift+Enter for a new line")
                color: Theme.quiet; font.pointSize: Theme.smallPointSize
            }
        }
    }
    Connections {
        target: conversation.backend
        function onConversationChanged() { composer.restoreDraft(conversation.backend.draft) }
    }
}
