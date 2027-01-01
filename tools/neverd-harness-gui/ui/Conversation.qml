import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Surface {
    id: conversation
    readonly property alias canFind: findBar.available
    readonly property alias finding: findBar.opened
    readonly property alias transcript: messageList
    signal passageRequested(var anchor, Item origin)
    readonly property bool readingFile: previewBody.activeFocus || (findBar.inFile && findBar.activeFocus)
    function findInChat() {
        sourceBar.cancel()
        findBar.open()
    }
    // The client updates previewPath on a successful read, then notifies
    // bindings. Never apply a location to the previous or a subsequent file.
    property var pendingLocation: null
    function openFile(path, lines) {
        pendingLocation = null
        if (lines && backend.previewPath === path) {
            locate(path, lines)
            return
        }
        backend.previewFile(path)
        if (lines && backend.previewPath === path) pendingLocation = {path, lines}
    }
    function locate(path, lines) {
        if (backend.previewPath !== path) return
        if (findBar.opened) findBar.dismiss()
        // Rendered paragraphs have different offsets. An explicit line
        // address in a Markdown file refers to the literal source.
        if (previewBody.markdown) previewBody.overrideId = "plain"
        Qt.callLater(function() {
            if (conversation.backend.previewPath === path) sourceBar.showLocation(lines)
        })
    }
    required property string previewLabel
    readonly property bool canLeave: !composer.inputMethodComposing && !messageList.editingId
    readonly property alias canSwitchByKey: nextChat.enabled
    function focusComposer() { composer.forceActiveFocus() }
    function focusContent() {
        if (previewBody.visible) previewBody.forceActiveFocus()
        else if (canLeave) focusComposer()
    }
    required property var backend
    readonly property var objectApproval: backend.analysisObjectApprovals.find(
        request => request.projectId === backend.activeId && request.sessionId === backend.activeProject.sessionId && !request.sideChatId) || null
    readonly property bool approvalVisible: objectApproval !== null && backend.previewTitle.length === 0
    signal createRequested()
    signal openRequested()
    signal addObjectRequested()
    signal filesRequested()
    signal editRequested(string path, string location)
    signal modelSettingsRequested()
    property ShortcutGuide shortcutGuide
    signal effortRequested()
    signal chatModelRequested()
    signal renameRequested(string suggestion)
    signal resumeRequested(string query)
    signal goalRequested(string objective)
    signal settingsRequested()
    signal panelRequested(string kind)
    signal contextRequested()
    color: Theme.conversationBackground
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
        // Prose keeps a comfortable measure; source can use the full pane.
        anchors.leftMargin: previewBody.numbered ? Theme.spaceMedium
                            : Math.max(Theme.spaceLarge, (parent.width - Theme.readingWidth) / 2)
        anchors.rightMargin: anchors.leftMargin
        spacing: Theme.spaceMedium
        RowLayout {
            id: fileHeading
            visible: !!conversation.backend.previewTitle
            Layout.fillWidth: true
            spacing: Theme.spaceTiny
            ActionButton {
                objectName: "backFromPreview"
                glyph: "back"
                hint: qsTr("Back to conversation")
                onClicked: conversation.backend.closePreview()
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                objectName: "previewLocation"
                text: conversation.previewLabel
                horizontalAlignment: Text.AlignLeft
                textFormat: Text.PlainText
                color: Theme.text
                font.weight: Font.Medium
                elide: Text.ElideMiddle
                Accessible.description: qsTr("Project file preview")
                HoverHandler { id: titleHover }
                ThemedToolTip { visible: titleHover.hovered && parent.truncated; text: parent.text }
            }
            ActionButton {
                objectName: "previewLanguage"
                readonly property string modeName: previewBody.modeName(previewBody.sourceLanguage)
                hint: qsTr("Select language mode: %1").arg(modeName)
                glyph: Theme.fileGlyph(conversation.backend.previewTitle, previewBody.sourceLanguage)
                glyphColor: Theme.fileInk(glyph)
                text: Theme.baseMetrics.advanceWidth(modeName) + Theme.iconSize + 24 < fileHeading.width / 3
                      && fileHeading.width >= 480 ? modeName : ""
                font.pointSize: Theme.smallPointSize
                Layout.maximumWidth: Math.max(implicitHeight, fileHeading.width / 3)
                focusPolicy: Qt.TabFocus
                onClicked: languages.show()

                SearchPicker {
                    id: languages
                    filterName: "languageModeFilter"
                    listName: "languageModeResults"
                    width: Math.min(conversation.width - 2 * margins,
                                    Math.max(312, Theme.baseMetrics.advanceWidth(placeholder) + 80))
                    x: Math.round((parent.width - width) / 2)
                    maximumRows: Math.max(2, Math.min(8, Math.floor((conversation.height - 140) / Theme.rowHeight)))
                    placeholder: qsTr("Search languages or extensions")
                    emptyMessage: qsTr("No matching languages")
                    titleRole: "name"
                    detailRole: "detail"
                    matches: {
                        const automatic = {id: "", name: qsTranslate("ModelSettings", "Automatic"),
                                           aliases: "auto", detail: previewBody.modeName(previewBody.detected)}
                        const modes = [automatic].concat(previewBody.modes)
                        if (!query) return modes
                        const key = query.replace(/^\./, "")
                        const direct = [], partial = []
                        for (const mode of modes) {
                            const aliases = (mode.aliases || "").trim().split(" ")
                            const name = mode.name.toLowerCase()
                            if (mode.id === key || name === key || aliases.includes(key))
                                direct.push(mode)
                            else if (name.includes(key) || aliases.some(alias => alias.startsWith(key)))
                                partial.push(mode)
                        }
                        return direct.concat(partial)
                    }
                    checkedIndex: matches.findIndex(mode => mode.id === previewBody.overrideId)
                    onChosen: mode => {
                        if (findBar.opened) findBar.dismiss()
                        sourceBar.reset()
                        if (previewBody.markdown !== ((mode.id || previewBody.detected) === "markdown")) {
                            previewBody.cursorPosition = 0
                            previewPane.contentItem.contentX = 0
                            previewPane.scrollToStart()
                        }
                        previewBody.overrideId = mode.id
                        previewBody.forceActiveFocus()
                    }
                }
            }
            ActionButton {
                objectName: "editPreview"
                glyph: "edit"
                hint: qsTranslate("EditorWorkspace", "Edit file")
                focusPolicy: Qt.TabFocus
                onClicked: conversation.editRequested(conversation.backend.previewPath,
                                                      previewBody.numbered ? previewBody.range : "1")
            }
            ActionButton {
                objectName: "copyPreview"
                glyph: copyTimer.running ? "check" : "copy"
                glyphColor: copyTimer.running ? Theme.resultInk : commandInk
                hint: copyTimer.running ? qsTranslate("ChatTranscript", "Copied")
                                        : qsTranslate("MarkdownView", "Copy original text")
                focusPolicy: Qt.TabFocus
                onClicked: {
                    previewBody.copyMessage()
                    copyTimer.restart()
                    if (!findBar.opened) previewBody.forceActiveFocus()
                }
                Timer { id: copyTimer; interval: 1500 }
            }
            ActionButton {
                glyph: "link"
                hint: qsTr("Attach file")
                text: fileHeading.width >= 520 && Theme.baseMetrics.advanceWidth(hint) + Theme.iconSize + 24 < fileHeading.width / 3 ? hint : ""
                Layout.maximumWidth: Math.max(implicitHeight, fileHeading.width / 3)
                onClicked: conversation.backend.attachPreview()
            }
        }
        GoalStrip {
            visible: !!conversation.backend.goal.id && conversation.backend.previewTitle.length === 0
            Layout.fillWidth: true
            backend: conversation.backend
            onEditRequested: conversation.goalRequested("")
        }
        ChatFindBar {
            id: findBar
            Layout.fillWidth: true
            transcript: messageList
            preview: previewBody
            editor: inFile ? previewBody : composer
            sessionKey: composer.conversationKey
        }
        ScrollPane {
            id: previewPane
            visible: conversation.backend.previewTitle.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            bottomPadding: previewBody.unwrapped ? horizontal.implicitHeight : 0
            ScrollBar.horizontal: ThemedScrollBar {
                id: horizontal
                objectName: "sourceHorizontalBar"
                parent: previewPane
                x: previewPane.leftPadding + previewBody.leftPadding
                y: previewPane.height - height
                width: previewPane.availableWidth - previewBody.leftPadding
                active: hovered || pressed || lateral.scrolling || shifted.active || readerViewport.moving
                onPressedChanged: if (pressed) lateral.stop()
            }
            // Bind both extents on the actual Flickable. A width change
            // can reflow the document while ScrollView updates its child;
            // forwarding a second extent then left the last lines clipped.
            contentItem: Flickable {
                id: readerViewport
                clip: true
                contentWidth: previewBody.unwrapped
                            ? Math.max(width, Math.ceil(previewBody.contentWidth) + previewBody.leftPadding + Theme.spaceSmall)
                            : width
                contentHeight: previewBody.height
                WheelScroll {
                    id: lateral
                    viewport: readerViewport
                    orientation: Qt.Horizontal
                    step: Math.min(previewPane.wheelInput.step, readerViewport.width * 0.75)
                }
                VerticalWheel {
                    id: shifted
                    enabled: lateral.enabled
                    step: lateral.step
                    acceptedModifiers: Qt.ShiftModifier
                    onScroll: (distance, precise) => lateral.advance(distance, precise)
                }
                onContentWidthChanged: lateral.stop()
                onMovementStarted: lateral.stop()
                FilePreview {
                    id: previewBody
                    objectName: "previewDocument"
                    fileLinkClient: conversation.backend
                    viewport: readerViewport
                    Keys.onEscapePressed: {
                        if (findBar.opened) findBar.dismiss(true)
                        else conversation.backend.closePreview()
                    }
                    width: parent.width
                    source: conversation.backend.previewText
                    fileName: conversation.backend.previewTitle
                    pathLabel: conversation.previewLabel
                    onSeeking: {
                        previewPane.stopWheel()
                        lateral.stop()
                    }
                    onLinkRequested: link => conversation.backend.openTextLink(link)
                    canReference: true; canAskSide: true
                    onReferenceRequested: text => conversation.backend.attachSelection(
                        text, numbered ? location : conversation.backend.previewTitle)
                    onSideQuestionRequested: text => conversation.backend.createSideChatFromSelection(text)
                }
            }
        }
        SourceBar {
            id: sourceBar
            Layout.fillWidth: true
            preview: previewBody
            findBar: findBar
        }
        Item {
            id: welcomePane
            visible: conversation.backend.previewTitle.length === 0 && conversation.backend.messages.length === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Component {
                id: darkMark
                Image {
                    source: "qrc:/harness/icons/brand.svg"
                    sourceSize.height: Theme.welcomeMarkHeight
                    fillMode: Image.PreserveAspectFit
                    Accessible.ignored: true
                }
            }
            Component {
                id: lightMark
                Image {
                    source: "qrc:/harness/icons/brand-light.svg"
                    sourceSize.height: Theme.welcomeMarkHeight
                    fillMode: Image.PreserveAspectFit
                    Accessible.ignored: true
                }
            }
            // Keep the actions in view. Give up the optical lift before
            // letting long translations scroll, never the window caption.
            ColumnLayout {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.verticalCenter: parent.verticalCenter
                anchors.verticalCenterOffset: -Math.min(parent.height / 12, (parent.height - height) / 2)
                width: Math.min(parent.width, 600)
                height: Math.min(parent.height, implicitHeight)
                spacing: Theme.spaceMedium - Theme.spaceTiny
                // The mark belongs to the workspace, not to a conversation.
                // On short windows give the text and both actions priority.
                Loader {
                    objectName: "welcomeMark"
                    active: !conversation.backend.activeId
                    sourceComponent: Theme.light ? lightMark : darkMark
                    visible: (item as Image)?.status === Image.Ready
                             && welcomePane.height >= introText.implicitHeight + start.implicitHeight + 3 * implicitHeight
                    Layout.alignment: Qt.AlignHCenter
                    Layout.bottomMargin: Theme.spaceTiny
                    // The crescent carries more ink on the right, even in RTL.
                    transform: Translate { x: -Theme.spaceTiny }
                }
                ScrollPane {
                    id: introduction
                    objectName: "welcomeIntroduction"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: 0
                    Layout.preferredHeight: introText.implicitHeight
                    Layout.leftMargin: -bar.width
                    Layout.rightMargin: -bar.width
                    leftPadding: bar.width
                    rightPadding: bar.width
                    contentWidth: availableWidth
                    contentHeight: introText.implicitHeight
                    focusPolicy: contentHeight > availableHeight ? Qt.StrongFocus : Qt.NoFocus
                    ColumnLayout {
                        id: introText
                        width: parent.width
                        spacing: Theme.spaceMedium - Theme.spaceTiny
                        // Only balance a line that would already wrap. Leave
                        // some room for a word to fall on either side.
                        function measure(natural, limit) {
                            return natural <= width ? width : Math.min(limit, Math.ceil(natural * 0.6))
                        }
                        Label {
                            objectName: "welcomeTitle"
                            textFormat: Text.PlainText
                            text: conversation.backend.activeId ? qsTr("Bring your leads together here") : qsTr("Your next research project starts here")
                            color: Theme.text
                            font.pointSize: Theme.heroPointSize
                            font.weight: Font.Medium
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.maximumWidth: introText.measure(implicitWidth, introText.width)
                            Layout.alignment: Qt.AlignHCenter
                        }
                        Label {
                            objectName: "welcomeNote"
                            textFormat: Text.PlainText
                            text: conversation.backend.activeId
                                  ? qsTr("Drop binaries, scripts or bytecode here to add them to this project.")
                                  : qsTr("Each project has a working directory and its own chats.")
                            color: Theme.secondary
                            font.pointSize: Theme.basePointSize
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            Layout.maximumWidth: introText.measure(implicitWidth, 480)
                            Layout.alignment: Qt.AlignHCenter
                        }
                    }
                }
                GridLayout {
                    id: start
                    readonly property real labelsWidth: create.bareWidth + columnSpacing + open.bareWidth
                    readonly property bool withKeys: !conversation.backend.activeId
                        && labelsWidth + create.hintWidth + open.hintWidth <= parent.width
                    columns: labelsWidth <= parent.width ? 2 : 1
                    columnSpacing: Theme.spaceSmall
                    rowSpacing: columnSpacing
                    Layout.fillWidth: false
                    Layout.maximumWidth: parent.width
                    Layout.minimumHeight: implicitHeight
                    Layout.topMargin: Theme.spaceSmall
                    Layout.alignment: Qt.AlignHCenter
                    // Keep both labels whole before showing keyboard hints.
                    // Project-specific actions don't have these bindings.
                    component WelcomeAction: ActionButton {
                        id: action
                        required property string keyHint
                        required property bool showKey
                        wrapLabel: true
                        readonly property real bareWidth: Math.ceil(implicitContentWidth) + 2 * Theme.spaceMedium
                        readonly property real hintWidth: Math.ceil(key.implicitWidth) + Theme.spaceMedium
                        leftPadding: Theme.spaceMedium + (showKey && LayoutMirroring.enabled ? hintWidth : 0)
                        rightPadding: Theme.spaceMedium + (showKey && !LayoutMirroring.enabled ? hintWidth : 0)
                        Layout.fillWidth: true
                        Accessible.description: keyHint
                        Text {
                            id: key
                            objectName: "welcomeKey"
                            anchors.right: parent.right
                            anchors.rightMargin: Theme.spaceMedium
                            anchors.verticalCenter: parent.verticalCenter
                            visible: action.showKey
                            text: action.keyHint
                            textFormat: Text.PlainText
                            font.pointSize: Theme.smallPointSize
                            color: action.foreground
                            opacity: Theme.highContrast ? 1 : 0.78
                        }
                    }
                    WelcomeAction {
                        id: create
                        objectName: "welcomeCreate"
                        showKey: start.withKeys
                        keyHint: conversation.backend.activeId ? "" : conversation.backend.shortcutText("Ctrl+N")
                        // The window's main button until it has something
                        // to send: then the composer's is.
                        primary: !conversation.backend.activeId || (conversation.backend.activeProject.objects || []).length === 0
                        text: conversation.backend.activeId ? qsTr("Add analysis object…") : qsTr("New project")
                        onClicked: conversation.backend.activeId ? conversation.addObjectRequested() : conversation.createRequested()
                    }
                    WelcomeAction {
                        id: open
                        objectName: "welcomeOpen"
                        showKey: start.withKeys
                        keyHint: conversation.backend.activeId ? "" : conversation.backend.shortcutText("Ctrl+O")
                        text: conversation.backend.activeId ? qsTr("Project files") : qsTr("Open project…")
                        onClicked: conversation.backend.activeId ? conversation.filesRequested() : conversation.openRequested()
                    }
                }
            }
        }
        ChatTranscript {
            id: messageList
            objectName: "requestTranscript"
            sessionKey: composer.conversationKey
            readingInset: parent.anchors.leftMargin
            navigationDock: composerFooter
            Layout.leftMargin: -readingInset
            Layout.rightMargin: -readingInset
            onReuseRequested: prompt => composer.insertPrompt(prompt)
            onPassageRequested: (anchor, origin) => conversation.passageRequested(anchor, origin || composer)
            onArchivedQuoteRequested: ref => draftReferences.previewReference(ref, true)
            onResearchRequested: conversation.panelRequested("research")
            onFocusComposerRequested: composer.forceActiveFocus()
            backend: conversation.backend
            visible: conversation.backend.previewTitle.length === 0 && conversation.backend.messages.length > 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            sourceMessages: conversation.backend.messages
            onLinkRequested: link => conversation.backend.openTextLink(link)
        }
        ExpertTeam {
            id: experts
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            backend: conversation.backend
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
            id: draftReferences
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
            onDecision: (id, allow, remember) => {
                if (remember) conversation.backend.rememberAnalysisObjectApproval(id, allow)
                else conversation.backend.resolveAnalysisObjectApproval(id, allow)
            }
        }
        FollowUpActions {
            id: followUps
            editor: composer
            Layout.bottomMargin: Theme.spaceSmall - Theme.spaceMedium
        }
        ComposerSurface {
            id: composerBox
            editor: composer
            visible: conversation.backend.activeId.length > 0 && conversation.backend.previewTitle.length === 0
            Layout.fillWidth: true
            implicitHeight: composerColumn.implicitHeight + 2 * composerColumn.anchors.margins
            ColumnLayout {
                id: composerColumn
                anchors.fill: parent
                anchors.margins: Theme.spaceMedium - Theme.spaceTiny
                spacing: Theme.spaceSmall
                ImageStrip {
                    id: draftImages
                    Layout.fillWidth: true
                    removable: true
                    rootPath: conversation.backend?.activeProject?.imageRoot || ""
                    references: conversation.backend.draftContext
                    onRemoveRequested: index => conversation.backend.removeContext(index)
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
                    Layout.fillWidth: true
                    // Two lines to begin with, eight before it scrolls, by
                    // the lines as they are laid out: a line of mixed
                    // scripts is taller than the font's.
                    Layout.preferredHeight: composer.heightForLines(Math.min(8, Math.max(2, composer.lineCount)))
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
                            {key: "resume", icon: "chats", label: qsTranslate("Main", "Search projects and conversations"),
                             acceptsText: true, run: query => conversation.resumeRequested(query)},
                            composer.exportCommand, experts.command, experts.batchCommand, composer.compactCommand, composer.copyCommand, composer.helpCommand,
                            {key: "progress", icon: "sync", label: qsTranslate("Main", "Analysis progress"),
                             run: () => conversation.panelRequested("progress")},
                            {key: "research", aliases: ["log"], icon: "outline", label: qsTranslate("Main", "Research log"),
                             run: () => conversation.panelRequested("research")},
                            {key: "evidence", icon: "link", label: qsTranslate("Main", "Function evidence"),
                             run: () => conversation.panelRequested("evidence")},
                            {key: "review", icon: "review", label: qsTranslate("Main", "Change review"),
                             run: () => conversation.panelRequested("review")},
                            {key: "memory", icon: "bookmark", label: qsTranslate("Main", "Object memory"),
                             run: () => conversation.panelRequested("memory")},
                            {key: "settings", aliases: ["config"], icon: "settings", label: qsTranslate("ProjectSidebar", "Workspace settings…"),
                             run: () => conversation.settingsRequested()}
                        ].concat(composer.chatRunning ? [
                            {key: "stop", icon: "stop", label: qsTr("Stop the current task and pause the queue"),
                             run: () => conversation.backend.cancelRun()}
                        ] : [])
                        placeholderText: qsTr("Ask a question, or type / for commands")
                        placeholderTextColor: Theme.quiet
                        color: Theme.text
                        selectByMouse: true
                        wrapMode: TextEdit.Wrap
                        font.pointSize: Theme.bodyPointSize
                        background: null
                        onTextChanged: {
                            if (sending) return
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
                        targetObjectId: scope.currentIndex > 0 ? scope.currentValue : ""
                        onSubmitRequested: postInput()
                    }
                }
                GridLayout {
                    id: composerActions
                    objectName: "requestActions"
                    Layout.fillWidth: true
                    // Keep Send with the model and effort. If the icon no
                    // longer fits, give the context tools their own row
                    // and measure the model name again on the second row.
                    readonly property int modelMinimum: 128
                    readonly property real groupSpace: composerColumn.width - inputTools.implicitWidth
                                                       - sendTools.implicitWidth - 3 * columnSpacing
                    readonly property real effortWidth: effortMenu.visible ? effortMenu.implicitWidth + columnSpacing : 0
                    readonly property real secondLineSpace: composerColumn.width - sendTools.implicitWidth
                                                            - effortWidth - 2 * columnSpacing
                    readonly property real modelSpace: columns === 3 ? groupSpace - effortWidth
                        : columns === 2 ? secondLineSpace : composerColumn.width - effortWidth - columnSpacing
                    columns: groupSpace >= Theme.rowHeight + effortWidth ? 3
                           : secondLineSpace >= Theme.rowHeight ? 2 : 1
                    columnSpacing: Theme.spaceTiny
                    rowSpacing: Theme.spaceTiny
                    RowLayout {
                        id: inputTools
                        Layout.columnSpan: composerActions.columns === 2 ? 2 : 1
                        spacing: composerActions.columnSpacing
                        RowLayout {
                            spacing: 0
                            AttachmentButton { onContextRequested: conversation.contextRequested() }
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
                        ChoiceField {
                            id: scope
                            objectName: "requestScope"
                            quiet: true
                            font.pointSize: Theme.smallPointSize
                            // Allow more room on a narrow pane where model and send
                            // actions can wrap onto their own row.
                            Layout.preferredWidth: Math.min(Math.ceil(implicitContentWidth) + leftPadding + rightPadding + Theme.spaceTiny,
                                                            composerColumn.width * (currentIndex === 0 || composerColumn.width < 480 ? 0.60 : 1 / 3))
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
                        Item { Layout.fillWidth: true; visible: composerActions.columns === 3 }
                        ActionButton {
                            id: modelAction
                            objectName: "composerModel"
                            readonly property string currentModel: conversation.backend.sessionModel?.model || conversation.backend.modelSettings.model || ""
                            chip: text.length > 0
                            font.pointSize: Theme.smallPointSize
                            elideMode: Text.ElideMiddle
                            TextMetrics {
                                id: configureText
                                font: modelAction.font
                                renderType: Text.NativeRendering
                                text: qsTr("Configure model…")
                            }
                            // Model IDs may elide in the middle. A translated
                            // command ending in an ellipsis must fit as a whole.
                            text: conversation.backend.modelConfigured
                                ? (composerActions.modelSpace >= composerActions.modelMinimum ? modelAction.currentModel : "")
                                : (configureText.advanceWidth + Theme.iconSize + 28 <= composerActions.modelSpace
                                   ? configureText.text : "")
                            glyph: "options"
                            glyphColor: Theme.workspaceInk(glyph)
                            hint: qsTr("Model settings… · %1").arg(modelAction.currentModel || qsTr("Not configured"))
                                  + (conversation.backend.sessionModel?.activeProtocol
                                     ? " · " + conversation.backend.sessionModel.activeProtocol : "")
                            Layout.maximumWidth: text ? composerActions.modelSpace : implicitWidth
                            onClicked: conversation.chatModelRequested()
                        }
                        ReasoningChoice {
                            id: effortMenu
                            objectName: "quickEffort"
                            editor: composer
                            backend: conversation.backend
                            compact: composerActions.groupSpace < captionWidth + composerActions.modelMinimum
                                                                     + composerActions.columnSpacing
                            triggerLimit: Math.max(160, composerColumn.width - sendTools.implicitWidth
                                                   - Theme.rowHeight - 3 * composerActions.columnSpacing)
                            onPicked: composer.forceActiveFocus()
                        }
                        Item { Layout.fillWidth: true; visible: composerActions.columns < 3 }
                    }
                    RowLayout {
                        id: sendTools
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
                            onQuoteRequested: text => composer.insertPrompt(text)
                            onSourceRequested: id => messageList.jumpToPrompt(id)
                        }
                        ComposerButtons {
                            editor: composer
                            queueing: inputQueue.queueing
                            onStopRequested: conversation.backend.cancelRun()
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
        // Never let a long hint widen the composer. Allocate from the
        // pane inward: drop the key reminder first, then elide the status.
        Item {
            id: composerFooter
            visible: composerBox.visible
            readonly property real available: Math.max(0, width - messageList.navigationWidth
                                                  - (messageList.navigationWidth ? Theme.spaceSmall : 0))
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
                width: Math.min(implicitWidth, composerFooter.busy ? composerFooter.available / 2 : composerFooter.available)
            }
            Label {
                id: composerStatus
                visible: !parked.visible || composerFooter.busy
                anchors.left: parked.visible ? parked.right : parent.left
                anchors.leftMargin: Theme.spaceSmall
                anchors.right: keys.visible ? keys.left : parent.right
                anchors.rightMargin: keys.visible ? Theme.spaceSmall : parent.width - parent.available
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
                visible: !messageList.navigationWidth && !composer.localCommand && !followUps.visible
                         && (composerStatus.visible ? composerStatus.implicitWidth : 0)
                         + (parked.visible ? parked.implicitWidth : 0) + implicitWidth + 2 * Theme.spaceSmall <= parent.width
                text: composer.chatRunning
                      ? (composer.steerOnEnter ? qsTr("Add to the current task") : qsTr("Queue for the next round"))
                        + " · " + conversation.backend.shortcutText("Return")
                      : inputQueue.queueing ? qsTranslate("SideChatView", "Enter to queue for the next round · Shift+Enter for a new line")
                                            : qsTr("Enter to send · Shift+Enter for a new line")
                color: Theme.quiet; font.pointSize: Theme.smallPointSize
            }
        }
    }
    Connections {
        target: conversation.backend
        function onConversationChanged() { composer.restoreDraft(conversation.backend.draft) }
        function onPreviewChanged() {
            findBar.opened = false
            copyTimer.stop()
            languages.close()
            sourceBar.reset()
            previewBody.overrideId = ""
            previewBody.cursorPosition = 0
            previewPane.contentItem.contentX = 0
            previewPane.scrollToStart()
            const destination = conversation.pendingLocation
            conversation.pendingLocation = null
            if (destination) Qt.callLater(conversation.locate, destination.path, destination.lines)
            if (conversation.backend.previewTitle) previewBody.forceActiveFocus()
            else composer.forceActiveFocus()
        }
    }
}
