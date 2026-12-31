import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness
import "ConversationHistory.js" as ConversationHistory

ApplicationWindow {
    id: window
    objectName: "harnessWindow"
    width: Math.min(1360, Screen.desktopAvailableWidth * 0.92)
    height: Math.min(900, Screen.desktopAvailableHeight * 0.92)
    minimumWidth: 800
    minimumHeight: 560
    visible: false
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.NoDropShadowWindowHint
           | Qt.WindowMinimizeButtonHint | Qt.WindowMaximizeButtonHint | Qt.WindowCloseButtonHint
    title: "NeverD Harness" + (backend.activeProject.name ? " — " + backend.activeProject.name : "")
    color: "transparent"
    font: appearance.interfaceFont
    // The workbench's palette roles, as its Theme builds the application's.
    palette.window: Theme.chrome("Window")
    palette.windowText: Theme.chrome("WindowText")
    palette.text: Theme.chrome("Text")
    palette.base: Theme.chrome("Base")
    palette.alternateBase: Theme.chrome("AlternateBase")
    palette.button: Theme.chrome("Button")
    palette.buttonText: Theme.chrome("ButtonText")
    palette.highlight: Theme.chrome("Highlight")
    palette.highlightedText: Theme.chrome("HighlightedText")
    palette.dark: Theme.chrome("Dark")
    palette.mid: Theme.chrome("Mid")
    palette.midlight: Theme.chrome("Midlight")
    palette.light: Theme.chrome("Light")
    palette.shadow: Theme.chrome("Shadow")
    palette.toolTipBase: Theme.chrome("ToolTipBase")
    palette.toolTipText: Theme.chrome("ToolTipText")
    palette.placeholderText: Theme.chrome("PlaceholderText")
    palette.link: Theme.chrome("Link")
    palette.accent: Theme.chrome("Accent")

    QtObject {
        id: fallbackUpdates
        property bool busy: false
        property bool failed: false
        property bool updateAvailable: false
        property string availableReleaseId: ""
        property string status: ""
        property string currentReleaseId: ""
        property string channel: "nightly"
        property bool autoCheck: false
        property string installCommand: ""
        function check(manual) {}
        function skipAvailable() {}
        function downloadAndApply() {}
        function copyInstallCommand() {}
        function setChannel(value) { channel = value }
    }
    readonly property var updates: (typeof updater !== "undefined" && updater)
                                   ? updater : fallbackUpdates
    readonly property bool compactColumns: width < 1100
    // An empty workspace has one set of start actions. A missing folder
    // still needs its entry in the list for retry and removal.
    readonly property bool emptyWorkspace: !backend.activeId && backend.projects.length === 0
                                           && backend.unavailableProjects.length === 0
    property bool projectsExpanded: true
    readonly property bool projectsVisible: !emptyWorkspace && projectsExpanded
    property bool sideOpen: false
    onSideOpenChanged: if (!sideOpen) {
        if (details.activeView.kind === "passage") {
            details.passage.flush()
            mainChat.transcript.keepReadingLine(true)
            resumeReading(details.passage.origin)
        }
        backend.dismissPendingViews()
    }
    property string menuObject: ""
    property string removeName: ""
    property string removeDirectory: ""
    // Whether that folder holds Harness state the removal could also delete.
    property bool removeHasRecords: false
    property string lastProject: ""
    property string lastSession: ""
    property var conversationVisits: ConversationHistory.empty()
    property int pendingVisit: -1
    readonly property int previousVisit: ConversationHistory.neighbor(conversationVisits, -1, backend.projects)
    readonly property int nextVisit: ConversationHistory.neighbor(conversationVisits, 1, backend.projects)
    readonly property bool canVisit: !!backend.activeId && pendingVisit < 0 && switchButton.enabled
            && !editingFiles && !settingsDialog.visible && !chatSwitcher.visible && !filePicker.visible

    function rememberConversation(projectId, sessionId) {
        const destination = window.pendingVisit
        if (destination >= 0 && !ConversationHistory.matches(conversationVisits.entries[destination], projectId, sessionId))
            window.pendingVisit = -1
        window.conversationVisits = ConversationHistory.visit(conversationVisits, projectId, sessionId, window.pendingVisit)
    }
    function retraceConversation(index) {
        if (!canVisit || (index !== previousVisit && index !== nextVisit) || index < 0) return
        if (!details.passage.flush()) return
        const entry = conversationVisits.entries[index]
        pendingVisit = index
        try {
            if (backend.selectSession(entry.projectId, entry.sessionId)
                    && ConversationHistory.matches(entry, backend.activeId, backend.activeProject.sessionId || "")) {
                // The workspace change usually records this synchronously; the
                // repeated visit is harmless and preserves the forward path.
                rememberConversation(backend.activeId, backend.activeProject.sessionId || "")
                mainChat.focusComposer()
            }
        } finally {
            pendingVisit = -1
        }
    }
    property string noticeText: ""
    property var sideViews: []
    property int sideIndex: 0
    property string beforePassage: ""
    property string memoryObject: ""
    property string memoryRecordId: ""

    function popupAt(menu, origin) {
        const point = origin.mapToItem(Overlay.overlay, 0, origin.height)
        menu.fit()
        menu.x = Math.min(point.x, window.width - menu.width - 12)
        menu.y = point.y
        menu.open()
    }
    function toggleSide() {
        if (sideOpen) sideOpen = false
        else if (sideViews.length) sideOpen = true
        else popupAt(viewMenu, panelToggle)
    }
    // The client updates its selection before it notifies QML. When a menu
    // command selects a project and opens a panel in one action, clear the
    // previous chat's tabs first, not after opening the requested view.
    function syncConversation(requestedView = "") {
        const session = backend.activeProject.sessionId || ""
        const changedProject = lastProject !== backend.activeId
        if (changedProject || lastSession !== session) {
            chatSwitcher.close()
            filePicker.close()
            lastProject = backend.activeId
            lastSession = session
            rememberConversation(lastProject, lastSession)
            details.passage.clear()
            sideViews = []
            sideIndex = 0
            if (!backend.activeId || !changedProject) sideOpen = false
            else if (sideOpen && !requestedView) requestedView = "files"
        }
        if (requestedView) openSide(requestedView, "")
    }
    function resumeReading(origin) {
        if (origin?.visible) origin.forceActiveFocus()
        else mainChat.focusContent()
    }
    function openPassage(anchor, origin) {
        if (!details.passage.openFor(anchor, origin)) {
            noticeText = details.passage.error
            noticeTimer.restart()
            return
        }
        if (!sideOpen || details.activeView.kind !== "passage") {
            beforePassage = sideOpen ? details.activeView.key : ""
            mainChat.transcript.keepReadingLine()
        }
        openSide("passage", "")
        details.passage.focusQuestion()
    }
    // A changed answer version is a different source, even if the excerpt
    // is identical. Retire the old tab; its saved conversation stays put.
    Connections {
        target: mainChat.transcript
        function onMessagesChanged() {
            const anchor = details.passage.anchor
            if (!anchor || mainChat.transcript.messages.some(row => row.id === anchor.messageId
                    && (row.replyVersion || 1) === anchor.version)) return
            const index = window.sideViews.findIndex(view => view.kind === "passage")
            details.passage.clear()
            if (index >= 0) window.dismissSide(index)
        }
    }
    function openSide(kind, objectId) {
        if (!backend.activeId) return
        if (kind === "chat" && !backend.sideChat && !backend.createSideChat()) return
        if (objectId) backend.selectObject(objectId)
        const key = kind + ":" + (objectId || "")
        const found = sideViews.findIndex(v => v.key === key)
        if (found >= 0) sideIndex = found
        else {
            // The panel names a view from its kind when it shows it, so the
            // name follows the interface language.
            sideViews = sideViews.concat([{key: key, kind: kind, objectId: objectId || "",
                objectName: backend.selectedObject.name || ""}])
            sideIndex = sideViews.length - 1
        }
        sideOpen = true
        if (kind === "files") backend.refreshFiles()
        if (kind === "chat") details.focusChat()
    }
    function selectSide(index) {
        const view = sideViews[index]
        if (!view) return
        sideIndex = index
        if (view.objectId) backend.selectObject(view.objectId)
        if (view.kind === "evidence" && view.evidenceId && backend.evidence.id !== view.evidenceId)
            backend.openEvidence(view.evidenceId)
    }
    function dismissSide(index) {
        if (!sideViews[index]) return
        const passage = sideViews[index].kind === "passage"
        const origin = passage && sideOpen && sideIndex === index ? details.passage.origin : null
        if (passage) {
            if (!details.passage.flush()) return
            if (origin) mainChat.transcript.keepReadingLine(true)
            details.passage.clear()
        }
        const selected = sideIndex
        const remaining = sideViews.slice()
        remaining.splice(index, 1)
        sideViews = remaining
        if (!remaining.length) {
            sideOpen = false
            sideIndex = 0
            if (!origin) mainChat.focusContent()
        } else if (index !== selected) {
            sideIndex = selected > index ? selected - 1 : selected
        } else {
            const previous = origin ? remaining.findIndex(view => view.key === beforePassage) : -1
            selectSide(previous >= 0 ? previous : Math.min(index, remaining.length - 1))
            if (origin && !beforePassage) sideOpen = false
        }
        if (origin) resumeReading(origin)
    }
    function showSettings() {
        if (!window.editingFiles && !settingsDialog.visible) settingsDialog.open()
    }
    function confirmDeleteSession(projectId, sessionId, name) {
        deleteSessionDialog.projectId = projectId
        deleteSessionDialog.sessionId = sessionId
        deleteSessionDialog.sessionTitle = name
        deleteSessionDialog.open()
    }
    function showToolCenter() { if (!startupError && !toolCenter.visible) toolCenter.open() }
    function showModelSettings() { modelSettingsDialog.open() }
    function showContextPicker(side) { contextPicker.side = side; contextPicker.open() }
    function showEvidence(id, title) {
        const key = "evidence:" + id
        const found = sideViews.findIndex(v => v.key === key)
        if (found >= 0) sideIndex = found
        else {
            const entry = {key:key, kind:"evidence", evidenceId:id, objectId:backend.evidence.objectId, title:title}
            // Only consume a blank tab for this object, not an unfinished
            // query on another object in the same project.
            let empty = sideViews.findIndex(v => v.kind === "evidence" && !v.evidenceId && v.objectId === entry.objectId)
            if (empty < 0) empty = sideViews.findIndex(v => v.kind === "evidence" && !v.evidenceId && !v.objectId)
            if (empty >= 0) { const updated = sideViews.slice(); updated[empty] = entry; sideViews = updated; sideIndex = empty }
            else { sideViews = sideViews.concat([entry]); sideIndex = sideViews.length - 1 }
        }
        sideOpen = true
    }
    function confirmRemove(name, directory, records) {
        removeName = name
        removeDirectory = directory
        removeHasRecords = records
        removeDialog.open()
    }
    function showContext(projectId, objectId, origin) {
        const point = origin.mapToItem(Overlay.overlay, 0, origin.height)
        // Inspecting a project's menu (including its prompt) is not a visit.
        // Object commands still depend on the workbench selection.
        if (objectId && !backend.selectProject(projectId)) return
        contextMenu.projectId = projectId
        menuObject = objectId
        if (objectId) backend.selectObject(objectId)
        contextMenu.fit()
        contextMenu.x = Math.min(point.x, window.width - contextMenu.width - 12)
        contextMenu.y = point.y
        contextMenu.open()
    }

    Component.onCompleted: {
        Theme.backdrop = workspaceBackdrop
        lastProject = backend.activeId
        lastSession = backend.activeProject.sessionId || ""
        rememberConversation(lastProject, lastSession)
        if (startupError) {
            failureText.text = startupError
            failureDialog.open()
        }
        if (initialSidePanel) openSide(initialSidePanel, "")
    }
    readonly property bool editingFiles: !!editorHost.item?.visible
    function beginEditing(path, location, git, reason = Qt.ShortcutFocusReason) {
        if (!backend.activeProject.directory || editingFiles) return
        editorHost.active = true
        editorHost.item.begin(path, location, git, reason)
    }
    onClosing: close => {
        if (editingFiles) {
            close.accepted = false
            editorHost.item.requestExit(true)
        } else close.accepted = details.passage.flush() && backend.prepareClose()
    }
    Loader {
        id: editorHost
        active: false
        sourceComponent: EditorWorkspace {
            id: desktop
            parent: Overlay.overlay
            width: shell.width
            height: shell.height
            appWindow: window
            frame: windowFrame
            backend: window.backend
            onClosed: {
                const exit = quitting
                if (projectId === backend.activeId) {
                    backend.refreshFiles()
                    if (!exit && savedPreview && savedPreview === backend.previewPath) {
                        // A saved file can outgrow the reader limit. Never
                        // leave a stale pre-edit preview behind on failure.
                        backend.closePreview()
                        mainChat.openFile(savedPreview, savedLine > 1 ? String(savedLine) : "")
                    }
                }
                mainChat.focusContent()
                Qt.callLater(function() {
                    if (!window.editingFiles) editorHost.active = false
                    if (exit) window.close()
                })
            }
        }
    }

    ShortcutGuide { id: shortcuts; backend: window.backend }
    Shortcut {
        id: showShortcuts
        sequence: "Ctrl+/"
        autoRepeat: false
        enabled: !startupError && !window.editingFiles && !settingsDialog.visible && !shortcuts.visible
                 && !window.activeFocusItem?.inputMethodComposing
        onActivated: shortcuts.open()
    }
    Shortcut {
        id: switchChat
        sequence: "Ctrl+K"
        enabled: mainChat.canSwitchByKey && switchButton.enabled && !window.editingFiles && !settingsDialog.visible
        autoRepeat: false
        onActivated: chatSwitcher.browse(projectSidebar.conversationChoices())
    }
    // Jump to the filtered switcher, never to an approval action.
    function browseApprovals() {
        const chats = projectSidebar.conversationChoices()
        if (chats.some(chat => chat.status === "waiting")) {
            chatSwitcher.browse(chats, "", "waiting")
        } else {
            noticeText = qsTr("No conversations need approval.")
            noticeTimer.restart()
        }
    }
    Shortcut {
        id: pendingChats
        sequence: "Ctrl+Alt+A"
        autoRepeat: false
        enabled: switchChat.enabled && !chatSwitcher.visible
        onActivated: window.browseApprovals()
    }
    Shortcut {
        sequence: chatSwitcher.pinSequence
        autoRepeat: false
        enabled: switchChat.enabled && !chatSwitcher.visible
        onActivated: backend.setSessionPinned(backend.activeId, backend.activeProject.sessionId,
                                               !backend.activeProject.sessionPinned)
    }
    ConversationPicker {
        id: chatSwitcher
        parent: heading
        backend: window.backend
        width: Math.min(480, window.width - 2 * margins)
        margins: windowFrame.shadowMargin + Theme.spaceSmall
        x: heading.LayoutMirroring.enabled ? heading.width - width : 0
        onChosen: chat => {
            if (backend.selectSession(chat.projectId, chat.sessionId)) mainChat.focusComposer()
        }
        onRenameRequested: chat => nameDialog.begin(chat.projectId, chat.sessionId, "", chat.title)
    }
    readonly property string projectPrefix: {
        const root = backend.activeProject.directory || ""
        return root.endsWith("/") ? root : root + "/"
    }
    function projectFileLabel(path, name) {
        return path?.startsWith(projectPrefix) ? path.slice(projectPrefix.length) : name
    }
    readonly property string previewLabel: backend.previewTitle
            ? projectFileLabel(backend.previewPath, backend.previewTitle) : ""
    Shortcut {
        id: quickFiles
        sequence: "Ctrl+P"
        autoRepeat: false
        enabled: switchButton.enabled && !window.editingFiles && !settingsDialog.visible && !filePicker.visible
                 && (mainChat.canSwitchByKey || mainChat.readingFile)
                 && !window.activeFocusItem?.inputMethodComposing
        onActivated: filePicker.browse()
    }
    Shortcut {
        id: fileTreeKey
        sequence: "Ctrl+Shift+E"
        autoRepeat: false
        enabled: quickFiles.enabled
        onActivated: window.toggleFiles()
    }
    Shortcut {
        // When Find is open, this chord still means Previous match.
        sequence: "Ctrl+Shift+G"
        autoRepeat: false
        enabled: quickFiles.enabled && !mainChat.finding
        onActivated: window.beginEditing("", 1, true)
    }
    function toggleFiles() {
        if (sideOpen && details.browsingFiles) {
            sideOpen = false
            mainChat.focusContent()
        } else openSide("files", "")
    }
    ProjectFilePicker {
        id: filePicker
        parent: heading
        width: chatSwitcher.width
        margins: chatSwitcher.margins
        x: heading.LayoutMirroring.enabled ? heading.width - width : 0
        backend: window.backend
        currentPath: backend.previewPath
        prefix: window.projectPrefix
        onChosen: file => mainChat.openFile(file.path, file.lines)
    }
    RenameConversation {
        id: nameDialog
        parent: Overlay.overlay
        backend: window.backend
    }
    Shortcut {
        sequence: "Ctrl+F"
        enabled: !window.editingFiles && !settingsDialog.visible && !filePicker.visible && !chatSwitcher.visible
        onActivated: {
            if (!details.findInFocusedView()) mainChat.findInChat()
        }
    }
    Shortcut {
        id: openSideChat
        sequence: "Ctrl+Alt+S"
        enabled: !window.editingFiles && !settingsDialog.visible && backend.activeId.length > 0
        onActivated: window.openSide("chat", "")
    }
    function zoomReading(step) {
        zoomNotice.pixels = appearance.adjustReadingSize(step)
        zoomNotice.restart()
    }
    Shortcut { enabled: !window.editingFiles && !settingsDialog.visible; sequences: ["Ctrl++", "Ctrl+="]; onActivated: window.zoomReading(1) }
    Shortcut { enabled: !window.editingFiles && !settingsDialog.visible; sequence: "Ctrl+-"; onActivated: window.zoomReading(-1) }
    Shortcut { enabled: !window.editingFiles && !settingsDialog.visible; sequence: "Ctrl+0"; onActivated: window.zoomReading(0) }
    Shortcut { enabled: !window.editingFiles && !settingsDialog.visible; sequence: "Ctrl+N"; onActivated: createDialog.open() }
    Shortcut { enabled: !window.editingFiles && !settingsDialog.visible; sequence: "Ctrl+O"; onActivated: openProjectDialog.open() }
    Shortcut {
        id: settingsShortcut
        enabled: !window.editingFiles
        sequence: "Ctrl+,"
        onActivated: window.showSettings()
    }
    Shortcut {
        enabled: !!backend.activeId && !window.editingFiles && !settingsDialog.visible
        sequence: "Ctrl+B"
        autoRepeat: false
        onActivated: window.toggleSide()
    }
    Shortcut {
        id: toggleProjects
        enabled: !window.emptyWorkspace && !window.editingFiles && !settingsDialog.visible && !startupError
        sequence: "Ctrl+Shift+B"
        onActivated: projectToggle.click()
    }

    Item {
        id: shell
        anchors.fill: parent
        anchors.margins: windowFrame.shadowMargin
        // Rings fading away from the edge, then the edge's hairline, as the
        // workbench frames its window.
        Repeater {
            model: windowFrame.shadowMargin
            Rectangle {
                required property int index
                readonly property real fade: 1 - index / Math.max(1, windowFrame.shadowMargin)
                anchors.fill: parent
                anchors.margins: -(index + 2)
                color: "transparent"
                border.width: 1
                border.color: Qt.rgba(Theme.windowShadow.r, Theme.windowShadow.g, Theme.windowShadow.b,
                                      Theme.windowShadow.a * fade * fade)
            }
        }
        Rectangle {
            visible: windowFrame.shadowMargin > 0
            anchors.fill: parent
            anchors.margins: -1
            color: "transparent"
            border.width: 1
            border.color: Theme.windowEdge
        }
    }
    Backdrop {
        id: workspaceBackdrop
        anchors.fill: shell
        cornerRadius: 0
    }
    component SidebarGrip: PaneGrip {
        required property string preference
        preferred: appearance.preferences[preference] || 0
        onAdjusted: value => {
            const prefs = Object.assign({}, appearance.preferences)
            prefs[preference] = value
            const error = appearance.save(prefs)
            if (error) {
                window.noticeText = error
                noticeTimer.restart()
            }
        }
    }

    // Two columns: the side list, and the conversation under the strip that
    // carries the project's name, its commands and the window's controls.
    RowLayout {
        anchors.fill: shell
        spacing: 0
        enabled: !startupError
        ProjectSidebar {
            id: projectSidebar
            objectName: "projectSidebar"
            visible: window.projectsVisible
            Layout.preferredWidth: splitter.sidebarWidth
            Layout.minimumWidth: splitter.sidebarWidth
            Layout.maximumWidth: splitter.sidebarWidth
            Layout.fillHeight: true
            backend: controller
            windowActive: window.active
            onCreateRequested: createDialog.open()
            onOpenRequested: openProjectDialog.open()
            onAddObjectRequested: objectFileDialog.open()
            onSettingsRequested: window.showSettings()
            approvalHint: pendingChats.nativeText
            canBrowseApprovals: switchButton.enabled
            onApprovalsRequested: window.browseApprovals()
            shortcutHint: showShortcuts.nativeText
            onShortcutsRequested: shortcuts.open()
            onMenuRequested: (projectId, objectId, origin) => window.showContext(projectId, objectId, origin)
            onSessionMenuRequested: (projectId, sessionId, title, busy, pinned, origin) => {
                sessionMenu.projectId = projectId
                sessionMenu.sessionId = sessionId
                sessionMenu.sessionTitle = title
                sessionMenu.busy = busy
                sessionMenu.pinned = pinned
                window.popupAt(sessionMenu, origin)
            }
            onUnavailableMenuRequested: (name, directory, records, origin) => {
                window.removeName = name
                window.removeDirectory = directory
                window.removeHasRecords = records
                window.popupAt(unavailableMenu, origin)
            }
        }
        Rectangle {
            id: splitter
            visible: window.projectsVisible
            Layout.fillHeight: true
            Layout.preferredWidth: 1
            z: 1
            color: Theme.navigationLine
            readonly property int sidebarWidth: grip.panelWidth
            SidebarGrip {
                id: grip
                objectName: "projectSidebarResize"
                anchors.centerIn: parent
                height: parent.height
                preference: "sidebarWidth"
                panelOnLeft: projectSidebar.x < splitter.x
                automaticWidth: window.compactColumns ? Theme.sidebarNarrowWidth : Theme.sidebarWidth
                minimum: Theme.sidebarMinimumWidth
                // The title tools span the chat and dock. Keep the whole strip
                // out of the projects column, including at large text sizes.
                maximum: Math.min(Theme.sidebarMaximumWidth,
                    shell.width - splitter.width - Math.max(titleActions.implicitWidth,
                        Theme.conversationMinimumWidth + (sideSlot.visible ? sideSlot.Layout.preferredWidth : 0)))
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: Theme.conversationBackground
            ColumnLayout {
                anchors.fill: parent
                spacing: 0
                Item {
                    id: titleBar
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.topBarHeight
                    WindowDrag { anchors.fill: parent }
                    Item {
                        id: heading
                        anchors.left: parent.left
                        anchors.leftMargin: window.emptyWorkspace ? Theme.spaceMedium
                                            : window.projectsVisible ? Theme.spaceLarge : Theme.captionButtonSize + Theme.spaceSmall
                        anchors.right: titleActions.left
                        anchors.rightMargin: Theme.spaceMedium
                        anchors.verticalCenter: parent.verticalCenter
                        height: parent.height
                        visible: width > 0
                        // Keep the thread identifiable even when its project has a long name.
                        readonly property string session: backend.activeProject.sessionTitle || ""
                        readonly property string project: backend.activeProject.name || ""
                        readonly property string path: project + (session ? "  /  " + session : "")
                        readonly property real titleWidth: width - (switchButton.visible ? switchButton.width : 0)
                        readonly property bool pinned: !!backend.activeProject.sessionPinned
                        // The tree already marks the project with a folder.
                        // Reserve title space only for conversation state.
                        readonly property int pinSpace: pinned ? Theme.iconSize + Theme.spaceSmall : 0
                        readonly property real prefixWidth: session ? projectLabel.implicitWidth + slash.implicitWidth + 2 * Theme.spaceSmall : 0
                        readonly property bool fits: prefixWidth + titleLabel.implicitWidth + pinSpace <= titleWidth
                        Icon {
                            id: titlePin
                            visible: heading.pinned && heading.fits
                            name: "pin"
                            anchors.left: parent.left
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.activityInk
                        }
                        Label {
                            id: projectLabel
                            visible: heading.fits && !!heading.session
                            textFormat: Text.PlainText
                            anchors.left: parent.left
                            anchors.leftMargin: titlePin.visible ? heading.pinSpace : 0
                            anchors.verticalCenter: parent.verticalCenter
                            text: heading.project
                            font.pointSize: Theme.basePointSize
                            color: Theme.quiet
                        }
                        // Keep punctuation between the two labels even when
                        // both names are LTR in a right-to-left workspace.
                        Label {
                            id: slash
                            visible: projectLabel.visible
                            anchors.left: projectLabel.right
                            anchors.leftMargin: Theme.spaceSmall
                            anchors.verticalCenter: parent.verticalCenter
                            textFormat: Text.PlainText
                            text: "/"
                            color: Theme.quiet
                        }
                        Label {
                            id: titleLabel
                            objectName: "conversationTitle"
                            textFormat: Text.PlainText
                            anchors.left: parent.left
                            anchors.leftMargin: projectLabel.anchors.leftMargin + (projectLabel.visible ? heading.prefixWidth : 0)
                            width: Math.max(0, Math.min(implicitWidth, heading.titleWidth - anchors.leftMargin))
                            anchors.verticalCenter: parent.verticalCenter
                            text: window.emptyWorkspace ? window.title : heading.session || heading.path
                            color: window.active ? Theme.text : Theme.secondary
                            font.weight: Font.Medium
                            font.pointSize: Theme.basePointSize
                            elide: Text.ElideRight
                            HoverHandler { id: titleHover }
                            ThemedToolTip {
                                visible: titleHover.hovered && (titleLabel.truncated || !heading.fits)
                                text: window.emptyWorkspace ? window.title : heading.path
                                margins: windowFrame.shadowMargin + Theme.spaceTiny
                            }
                        }
                        ActionButton {
                            id: switchButton
                            objectName: "switchConversation"
                            anchors.left: titleLabel.right
                            anchors.verticalCenter: parent.verticalCenter
                            width: Theme.iconFaceSize + Theme.spaceTiny
                            height: parent.height
                            visible: !!backend.activeId && heading.width >= 2 * width
                            enabled: !!backend.activeId && mainChat.canLeave && details.canLeaveChat
                            focusPolicy: Qt.TabFocus
                            glyph: "chevron_down"
                            checked: chatSwitcher.visible
                            hint: qsTr("Switch conversation · %1").arg(switchChat.nativeText)
                            onClicked: chatSwitcher.browse(projectSidebar.conversationChoices())
                        }
                    }
                    // Large interface fonts grow the strip, not the width
                    // of icon-only tools at the expense of the conversation.
                    component TitleAction: ActionButton {
                        Layout.preferredWidth: Math.min(implicitWidth, Theme.captionButtonSize)
                    }
                    RowLayout {
                        id: titleActions
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.bottom: parent.bottom
                        spacing: 0
                        readonly property bool inProject: backend.activeId.length > 0 && backend.previewTitle.length === 0
                        TitleAction {
                            objectName: "previousVisitedConversation"
                            visible: !!backend.activeId && window.conversationVisits.entries.length > 1
                            enabled: window.canVisit && window.previousVisit >= 0
                            glyph: "back"
                            hint: qsTr("Back to visited conversation")
                            Accessible.name: hint
                            focusPolicy: Qt.TabFocus
                            onClicked: window.retraceConversation(window.previousVisit)
                        }
                        TitleAction {
                            objectName: "nextVisitedConversation"
                            visible: !!backend.activeId && window.conversationVisits.entries.length > 1
                            enabled: window.canVisit && window.nextVisit >= 0
                            glyph: "forward"
                            hint: qsTr("Forward to visited conversation")
                            Accessible.name: hint
                            focusPolicy: Qt.TabFocus
                            onClicked: window.retraceConversation(window.nextVisit)
                        }
                        TitleAction {
                            visible: mainChat.canFind
                            glyph: "search"
                            hint: backend.previewTitle ? qsTranslate("ChatFindBar", "Find in file")
                                                       : qsTranslate("ChatFindBar", "Find in chat")
                            focusPolicy: Qt.TabFocus
                            onClicked: mainChat.findInChat()
                        }
                        TitleAction {
                            id: coordinationButton
                            objectName: "coordinationButton"
                            readonly property var work: window.backend.activeProject.coordination
                            readonly property var room: window.backend.activeProject.collaboration
                            readonly property bool hasUpdate: !!room?.unread || !!room?.issue || !!work?.peers.some(peer =>
                                !!peer.signal || (peer.related && (peer.phase === "running"
                                                    || peer.batch?.status === "running")))
                            visible: titleActions.inProject && !!work
                            glyph: "chats"
                            hint: qsTranslate("CoordinationDialog", "Chat coordination")
                                + (room?.agent?.enabled ? " · " + room.actor + " ↔ " + room.agent.peer : "")
                            Accessible.name: hint
                            checked: !!room || (!!work && work.mode !== "off")
                            focusPolicy: Qt.TabFocus
                            onClicked: coordinationDialog.showForChat()
                            Rectangle {
                                visible: coordinationButton.hasUpdate
                                anchors.right: parent.right; anchors.top: parent.top
                                anchors.margins: 5
                                width: 6; height: 6; radius: 3; color: Theme.accent
                            }
                        }
                        TitleAction {
                            objectName: "goalButton"
                            visible: titleActions.inProject
                            glyph: "bookmark"
                            Accessible.name: qsTr("Goal")
                            Accessible.description: hint
                            hint: qsTr("Set a persistent goal…")
                            checked: backend.goal.status === "active"
                            onClicked: goalEditor.open()
                        }
                        TitleAction {
                            visible: titleActions.inProject
                            glyph: "file_load"
                            hint: qsTr("Add analysis object…")
                            onClicked: objectFileDialog.open()
                        }
                        TitleAction {
                            objectName: "projectFilesButton"
                            visible: !!backend.activeId
                            glyph: "folder"
                            hint: qsTr("Project files") + " · " + fileTreeKey.nativeText
                            onClicked: window.toggleFiles()
                        }
                        TitleAction {
                            objectName: "sideChatButton"
                            glyph: "comment"
                            readonly property bool waiting: backend.analysisObjectApprovals.some(request =>
                                request.projectId === backend.activeId && request.sessionId === backend.activeProject.sessionId && !!request.sideChatId)
                            hint: (waiting ? qsTr("Side chat · Approval request pending") : qsTr("Side chat"))
                                  + " · " + openSideChat.nativeText
                            visible: backend.activeId.length > 0
                            onClicked: window.openSide("chat", "")
                            Rectangle {
                                visible: parent.waiting
                                anchors.right: parent.right; anchors.top: parent.top
                                anchors.margins: 5
                                width: 6; height: 6; radius: 3; color: Theme.accent
                            }
                        }
                        TitleAction {
                            objectName: "updateAvailableIndicator"
                            visible: window.updates.updateAvailable
                            glyph: "sync"
                            hint: qsTr("Update available")
                            Accessible.name: hint
                            // Show the offer or transfer already in progress.
                            onClicked: updateSheet.open()
                        }
                        TitleAction {
                            objectName: "welcomeShortcuts"
                            visible: window.emptyWorkspace
                            enabled: showShortcuts.enabled
                            focusPolicy: Qt.TabFocus
                            glyph: "keyboard"
                            hint: qsTranslate("ShortcutGuide", "Keyboard shortcuts") + " · " + showShortcuts.nativeText
                            onClicked: shortcuts.open()
                        }
                        TitleAction {
                            objectName: "welcomeSettings"
                            visible: window.emptyWorkspace
                            focusPolicy: Qt.TabFocus
                            glyph: "settings"
                            hint: qsTranslate("ProjectSidebar", "Workspace settings…") + " · " + settingsShortcut.nativeText
                            Layout.rightMargin: Theme.spaceSmall
                            onClicked: window.showSettings()
                        }
                        TitleAction {
                            id: panelToggle
                            glyph: "subviews"
                            hint: qsTr("Show or hide the sidebar · %1").arg(backend.shortcutText("Ctrl+B"))
                            checked: window.sideOpen
                            visible: backend.activeId.length > 0
                            Layout.rightMargin: Theme.spaceSmall
                            onClicked: window.toggleSide()
                        }
                        Rectangle {
                            visible: !!backend.activeId || window.emptyWorkspace
                            Layout.preferredWidth: 1
                            Layout.preferredHeight: Theme.iconSize
                            Layout.rightMargin: Theme.spaceSmall
                            color: Theme.softLine
                        }
                        WindowControl { kind: "minimize"; frame: windowFrame; appWindow: window; Layout.fillHeight: true }
                        WindowControl { kind: "maximize"; frame: windowFrame; appWindow: window; Layout.fillHeight: true }
                        WindowControl { kind: "close"; frame: windowFrame; appWindow: window; Layout.fillHeight: true }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0
                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Conversation {
                            id: mainChat
                            previewLabel: window.previewLabel
                            shortcutGuide: shortcuts
                            anchors.fill: parent
                            backend: controller
                            onCreateRequested: createDialog.open()
                            onOpenRequested: openProjectDialog.open()
                            onAddObjectRequested: objectFileDialog.open()
                            onFilesRequested: window.openSide("files", "")
                            onPassageRequested: (anchor, origin) => window.openPassage(anchor, origin)
                            onEditRequested: (path, location) => window.beginEditing(path, location, false)
                            onModelSettingsRequested: window.showModelSettings()
                            onEffortRequested: sessionModelDialog.showFor(false, true)
                            onChatModelRequested: sessionModelDialog.showFor(false)
                            onRenameRequested: suggestion => nameDialog.begin(backend.activeId, backend.activeProject.sessionId, "",
                                                                             backend.activeProject.sessionTitle, suggestion)
                            onResumeRequested: query => {
                                if (switchButton.enabled) chatSwitcher.browse(projectSidebar.conversationChoices(), query)
                            }
                            onGoalRequested: objective => goalEditor.openWithObjective(objective)
                            onSettingsRequested: window.showSettings()
                            onPanelRequested: kind => window.openSide(kind,
                                ["progress", "evidence", "memory"].includes(kind) ? backend.selectedObjectId : "")
                            onContextRequested: window.showContextPicker(false)
                        }
                        // What the application reports while it works, and
                        // what an action just did: a note that leaves again.
                        Rectangle {
                            id: notice
                            Timer {
                                id: zoomNotice
                                property int pixels: 0
                                interval: 1500
                            }
                            readonly property string message: backend.busy ? qsTr("Reading file fingerprints…")
                                : zoomNotice.running ? qsTr("Reading size · %1 px").arg(zoomNotice.pixels) : window.noticeText
                            visible: message.length > 0 && !objectDrop.containsDrag
                            anchors.horizontalCenter: parent.horizontalCenter
                            anchors.top: parent.top
                            anchors.topMargin: Theme.spaceSmall
                            width: Math.min(parent.width - 2 * Theme.spaceLarge, noticeLabel.implicitWidth + 2 * Theme.spaceMedium)
                            height: Theme.controlHeight
                            radius: height / 2
                            color: Theme.pickerPaper
                            border.width: 1
                            border.color: Theme.pickerEdge
                            Label {
                                textFormat: Text.PlainText
                                id: noticeLabel
                                anchors.fill: parent
                                anchors.leftMargin: Theme.spaceMedium
                                anchors.rightMargin: Theme.spaceMedium
                                text: notice.message
                                color: Theme.menuText
                                font.pointSize: Theme.smallPointSize
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                Accessible.role: Accessible.StatusBar
                                Accessible.name: text
                            }
                            Timer {
                                id: noticeTimer
                                interval: 6000
                                onTriggered: window.noticeText = ""
                            }
                        }
                    }
                    Item {
                        id: sideSlot
                        visible: window.sideOpen && !details.floating
                        Layout.preferredWidth: detailsGrip.panelWidth + Theme.spaceSmall
                        Layout.fillHeight: true
                    }
                }
            }
        }
    }

    function addAnalysisObjects(files) {
        for (const file of files) backend.addObject(file.toString())
    }
    // Only a drop on an input attaches images. Elsewhere keep the project's
    // explicit object import and its existing confirmation behavior.
    DropArea {
        id: objectDrop
        anchors.fill: shell
        property string projectId: ""
        property int imageChat: 0
        function imageTarget(event) {
            return typeof imageInput === "undefined" ? 0
                 : imageInput.dropTarget(objectDrop, event.x, event.y, event.urls)
        }
        // Popup items, including the editor, live on the overlay. The
        // floating side pane is part of this same project, not a dialog.
        readonly property bool blocked: !!startupError || window.editingFiles
            || Overlay.overlay?.visibleChildren.some(item => item !== details)
        PathDirectory { id: droppedFiles }
        // A project change reaches the client before its QML notification.
        // Read the actual selection again when the user releases the files.
        function stillTargeted() {
            return !blocked && !!projectId && projectId === backend.activeId
        }
        function actionFor(event) {
            // Never tell the source to move or delete a file.
            return event.supportedActions & Qt.CopyAction ? Qt.CopyAction
                 : event.supportedActions & Qt.LinkAction ? Qt.LinkAction : Qt.IgnoreAction
        }
        onEntered: drag => {
            drag.accepted = false
            const action = actionFor(drag)
            if (blocked || !action || !drag.hasUrls || !droppedFiles.canDropFiles(drag.urls)) return
            if (!backend.activeId) {
                window.noticeText = qsTr("Open or create a project first.")
                noticeTimer.restart()
                return
            }
            projectId = backend.activeId
            imageChat = imageTarget(drag)
            drag.accept(action)
        }
        onPositionChanged: drag => {
            imageChat = imageTarget(drag)
            const action = actionFor(drag)
            if (stillTargeted() && action) drag.accept(action)
            else drag.accepted = false
        }
        onDropped: drop => {
            drop.accepted = false
            const action = actionFor(drop)
            if (!stillTargeted() || !action || !drop.hasUrls || !droppedFiles.canDropFiles(drop.urls)) return
            drop.accept(action)
            const chat = imageTarget(drop)
            if (chat) imageInput.files(drop.urls, chat === 2)
            else window.addAnalysisObjects(drop.urls)
        }
        Surface {
            visible: objectDrop.containsDrag && objectDrop.stillTargeted()
            glass: true
            anchors.top: parent.top
            anchors.topMargin: Theme.topBarHeight + Theme.spaceMedium
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(parent.width - 2 * Theme.spaceLarge, Theme.readingWidth,
                            info.implicitWidth + 2 * Theme.spaceMedium)
            height: info.implicitHeight + 2 * Theme.spaceSmall
            border.color: Theme.quietFocus
            RowLayout {
                id: info
                anchors.fill: parent
                anchors.topMargin: Theme.spaceSmall
                anchors.bottomMargin: Theme.spaceSmall
                anchors.leftMargin: Theme.spaceMedium
                anchors.rightMargin: Theme.spaceMedium
                spacing: Theme.spaceSmall
                Icon { name: "file_load"; color: Theme.workspaceInk(name) }
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spaceTiny
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.PlainText
                        text: objectDrop.imageChat ? qsTr("Drop images into this conversation")
                                                   : qsTr("Drop files to add analysis objects")
                        color: Theme.emphasis
                        font.weight: Font.Medium
                        wrapMode: Text.Wrap
                    }
                    Label {
                        objectName: "analysisObjectDropTarget"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.PlainText
                        text: backend.activeId ? backend.activeProject.name + " · " + backend.activeProject.directory : ""
                        color: Theme.secondary
                        font.pointSize: Theme.smallPointSize
                        horizontalAlignment: Text.AlignLeft
                        elide: Text.ElideMiddle
                    }
                }
            }
        }
    }

    // Stay in the same corner when the projects column leaves the layout.
    ActionButton {
        id: projectToggle
        objectName: "projectSidebarToggle"
        visible: !window.emptyWorkspace
        anchors.left: shell.left
        anchors.top: shell.top
        width: Theme.captionButtonSize
        height: Theme.topBarHeight
        enabled: toggleProjects.enabled
        focusPolicy: Qt.TabFocus
        glyph: "subviews"
        // The projects pane is opposite the details pane in both directions.
        transform: Scale { origin.x: projectToggle.width / 2; xScale: -1 }
        hint: (window.projectsVisible ? qsTr("Hide projects · %1") : qsTr("Show projects · %1")).arg(toggleProjects.nativeText)
        onClicked: window.projectsExpanded = !window.projectsExpanded
    }
    SidePanel {
        id: details
        shortcutGuide: shortcuts
        // A resize can reparent the rail after a popup has opened. Keep it
        // below the popup and its dimmer regardless of insertion order.
        z: floating ? -1 : 0
        visible: window.sideOpen && !window.editingFiles
        // Measure the compact layout, not the saved widths: docking itself
        // constrains both grips. Hiding projects gives that room back.
        floating: shell.width < Theme.conversationMinimumWidth + Theme.spaceSmall + Theme.detailsCompactWidth
                               + (window.projectsVisible ? Theme.sidebarNarrowWidth + 1 : 0)
        parent: floating ? Overlay.overlay : sideSlot
        objectName: "detailsPanel"
        width: floating ? detailsGrip.panelWidth : parent.width - Theme.spaceSmall
        height: floating ? window.height - Theme.topBarHeight - 2 * windowFrame.shadowMargin - 16
                         : parent.height - Theme.spaceSmall
        readonly property real edgeInset: windowFrame.shadowMargin + 10
        x: floating ? (appearance.rightToLeft ? edgeInset : window.width - width - edgeInset)
                    : appearance.rightToLeft ? Theme.spaceSmall : 0
        y: floating ? windowFrame.shadowMargin + Theme.topBarHeight + 8 : 0
        SidebarGrip {
            id: detailsGrip
            objectName: "detailsResize"
            preference: "detailsWidth"
            panelOnLeft: appearance.rightToLeft
            x: (panelOnLeft ? details.width : 0) - Math.floor(width / 2)
            height: details.height - 2 * details.radius
            y: details.radius
            z: 2
            automaticWidth: window.compactColumns ? Theme.detailsCompactWidth
                          : ["evidence", "review", "research"].includes(details.activeView.kind) ? 520
                          : ["chat", "passage"].includes(details.activeView.kind) ? 380 : 324
            minimum: Theme.detailsMinimumWidth
            maximum: details.floating ? Math.min(Theme.detailsMaximumWidth, shell.width - 32)
                     : Math.min(Theme.detailsMaximumWidth, shell.width - Theme.spaceSmall
                         - Theme.conversationMinimumWidth - (window.projectsVisible ? Theme.sidebarMinimumWidth + 1 : 0))
        }
        backend: controller
        views: window.sideViews
        transcript: mainChat.transcript
        fileSearchHint: filePicker.placeholder + " · " + quickFiles.nativeText
        onSearchFilesRequested: filePicker.browse()
        onEditorRequested: (git, reason) => window.beginEditing(git ? "" : backend.previewPath, 1, git, reason)
        onContextRequested: window.showContextPicker(true)
        onAddObjectRequested: objectFileDialog.open()
        onEffortRequested: sessionModelDialog.showFor(true, true)
        onChatModelRequested: sessionModelDialog.showFor(true)
        onExportRequested: sideChatId => exportDialog.showFor(backend.activeId, backend.activeProject.sessionId, sideChatId)
        onRenameRequested: (id, title, suggestion) => nameDialog.begin(backend.activeId, backend.activeProject.sessionId,
                                                                        id, title, suggestion)
        currentView: window.sideIndex
        onViewSelected: index => window.selectSide(index)
        onViewDismissed: index => window.dismissSide(index)
        onCloseRequested: window.sideOpen = false
        onNewViewRequested: origin => window.popupAt(viewMenu, origin)
        onEditMemoryRequested: (objectId, id, text) => {
            window.memoryObject = objectId
            window.memoryRecordId = id
            memoryText.text = text
            memoryDialog.open()
        }
        onAddMemoryRequested: objectId => {
            window.memoryObject = objectId
            window.memoryRecordId = ""
            memoryText.text = ""
            memoryDialog.open()
        }
        onTransferRequested: (objectId, importing) => {
            memoryFileDialog.projectId = backend.activeId
            memoryFileDialog.objectId = objectId
            memoryFileDialog.importing = importing
            memoryFileDialog.open()
        }
    }

    readonly property var backend: controller
    component WorkspaceMenuItem: ThemedMenuItem {
        objectName: "projectAction-" + glyph
    }
    component ViewMenuItem: WorkspaceMenuItem {
        objectName: "sideView-" + glyph
    }
    component PromptMenuItem: WorkspaceMenuItem {
        glyph: "quote"
        text: qsTr("Edit system prompt…")
    }
    ThemedMenu {
        id: sessionMenu
        objectName: "sessionContextMenu"
        property string projectId
        property string sessionId
        property string sessionTitle
        property bool busy
        property bool pinned
        WorkspaceMenuItem {
            objectName: "pinSession"
            glyph: "pin"
            text: sessionMenu.pinned ? qsTr("Unpin conversation") : qsTr("Pin conversation")
            onTriggered: backend.setSessionPinned(sessionMenu.projectId, sessionMenu.sessionId, !sessionMenu.pinned)
        }
        WorkspaceMenuItem {
            objectName: "renameSession"
            glyph: "edit"
            text: qsTr("Rename conversation") + "…"
            onTriggered: nameDialog.begin(sessionMenu.projectId, sessionMenu.sessionId, "", sessionMenu.sessionTitle)
        }
        PromptMenuItem {
            objectName: "editSessionPrompt"
            onTriggered: settingsDialog.openPrompt(sessionMenu.projectId, sessionMenu.sessionId)
        }
        WorkspaceMenuItem {
            objectName: "exportSession"
            glyph: "file_produce"
            text: qsTr("Export conversation…")
            onTriggered: exportDialog.showFor(sessionMenu.projectId, sessionMenu.sessionId, "")
        }
        WorkspaceMenuItem {
            visible: sessionMenu.busy
            enabled: false
            glyph: "stop"
            text: qsTr("Stop the analysis first")
        }
        WorkspaceMenuItem {
            glyph: "archive"
            text: qsTr("Archive conversation")
            enabled: !sessionMenu.busy
            onTriggered: {
                if (backend.archiveSession(sessionMenu.projectId, sessionMenu.sessionId)) {
                    window.noticeText = qsTr("Archived. Restore it in Workspace settings → Archived conversations.")
                    noticeTimer.restart()
                }
            }
        }
        WorkspaceMenuItem {
            glyph: "trash"
            ink: Theme.error
            highlightedInk: Theme.highContrast ? Theme.menuSelectionText : ink
            text: qsTr("Delete conversation…")
            enabled: !sessionMenu.busy
            onTriggered: window.confirmDeleteSession(sessionMenu.projectId, sessionMenu.sessionId, sessionMenu.sessionTitle)
        }
    }
    ThemedMenu {
        id: contextMenu
        objectName: "projectContextMenu"
        property string projectId
        WorkspaceMenuItem { glyph: "float"; text: qsTr("Open in the NeverD workbench"); visible: window.menuObject.length > 0; onTriggered: backend.openInGui(window.menuObject) }
        WorkspaceMenuItem {
            glyph: "open"
            text: qsTr("Relocate file…")
            visible: window.menuObject.length > 0
            enabled: !backend.busy && !backend.reviewBusy
            onTriggered: {
                relocateFileDialog.projectId = backend.activeId
                relocateFileDialog.objectId = window.menuObject
                relocateFileDialog.open()
            }
        }
        WorkspaceMenuItem {
            glyph: "code"
            text: qsTr("ARM/Thumb function modes…")
            visible: !!window.menuObject && backend.selectedObject.id === window.menuObject
                     && !!backend.selectedObject.canSetFunctionModes
            enabled: visible && !backend.reviewBusy
            onTriggered: functionModesDialog.show(backend.activeId, window.menuObject)
        }
        WorkspaceMenuItem { glyph: "sync"; text: qsTr("Show analysis progress in the sidebar"); visible: window.menuObject.length > 0; onTriggered: window.openSide("progress", window.menuObject) }
        WorkspaceMenuItem { glyph: "bookmark"; text: qsTr("View object memory"); visible: window.menuObject.length > 0; onTriggered: window.openSide("memory", window.menuObject) }
        WorkspaceMenuItem {
            glyph: "folder"
            text: qsTr("Show project files in the sidebar")
            visible: !window.menuObject
            onTriggered: if (backend.selectProject(contextMenu.projectId)) window.syncConversation("files")
        }
        WorkspaceMenuItem {
            glyph: "comment"
            text: qsTr("Open side chat")
            onTriggered: if (backend.selectProject(contextMenu.projectId)) window.syncConversation("chat")
        }
        PromptMenuItem {
            objectName: "editProjectPrompt"
            visible: !window.menuObject
            onTriggered: settingsDialog.openPrompt(contextMenu.projectId)
        }
        WorkspaceMenuItem {
            glyph: "file_load"
            text: qsTr("Add analysis object…")
            visible: !window.menuObject
            onTriggered: if (backend.selectProject(contextMenu.projectId)) objectFileDialog.open()
        }
        ThemedSeparator { visible: !window.menuObject }
        WorkspaceMenuItem {
            glyph: "list_remove"
            text: qsTr("Remove project…")
            visible: !window.menuObject
            onTriggered: {
                const target = backend.projects.find(project => project.id === contextMenu.projectId)
                if (target) window.confirmRemove(target.name, target.directory, true)
            }
        }
    }
    ThemedMenu {
        id: unavailableMenu
        WorkspaceMenuItem {
            // Reopens the project rather than refreshing the current view.
            glyph: "refresh"
            text: qsTr("Try opening again")
            onTriggered: backend.openProject(window.removeDirectory)
        }
        ThemedSeparator {}
        WorkspaceMenuItem { glyph: "list_remove"; text: qsTr("Remove project…"); onTriggered: removeDialog.open() }
    }
    ThemedMenu {
        id: viewMenu
        ViewMenuItem {
            objectName: "openProjectFilesView"
            glyph: "folder"
            text: qsTr("Project files")
            onTriggered: window.openSide("files", "")
        }
        ViewMenuItem {
            glyph: "comment"
            text: qsTr("Side chat")
            onTriggered: window.openSide("chat", "")
        }
        ViewMenuItem {
            glyph: "sync"
            text: qsTr("Analysis progress")
            onTriggered: window.openSide("progress", backend.selectedObjectId)
        }
        ViewMenuItem {
            glyph: "outline"
            text: qsTr("Research log")
            onTriggered: window.openSide("research", "")
        }
        ViewMenuItem {
            glyph: "link"
            text: qsTr("Function evidence")
            onTriggered: window.openSide("evidence", backend.selectedObjectId)
        }
        ViewMenuItem {
            glyph: "review"
            text: qsTr("Change review")
            onTriggered: window.openSide("review", "")
        }
        ViewMenuItem {
            glyph: "bookmark"
            text: qsTr("Object memory")
            onTriggered: window.openSide("memory", backend.selectedObjectId)
        }
    }

    PathDialog {
        fileMode: PathDialog.Folder
        id: openProjectDialog
        title: qsTr("Select an existing project folder")
        onAccepted: backend.openProject(selectedFolder.toString())
    }
    PathDialog {
        fileMode: PathDialog.Folder
        id: createFolderDialog
        objectName: "createFolderDialog"
        title: qsTr("Select the project's working directory")
        initialPath: projectFolder.text
        onAccepted: projectFolder.text = backend.pathFromUrl(selectedFolder.toString())
    }
    PathDialog {
        id: objectFileDialog
        initialPath: backend.activeProject.directory || ""
        objectName: "objectFileDialog"
        title: qsTr("Add analysis object")
        fileMode: PathDialog.OpenFiles
        onAccepted: window.addAnalysisObjects(selectedFiles)
    }
    PathDialog {
        id: relocateFileDialog
        initialPath: backend.activeProject.directory || ""
        property string projectId
        property string objectId
        title: qsTr("Select the analysis object's file · SHA-256 will be verified")
        fileMode: PathDialog.OpenFile
        onAccepted: backend.relocateObject(projectId, objectId, selectedFile.toString())
    }
    PathDialog {
        id: guiFileDialog
        objectName: "workbenchFileDialog"
        fileMode: Qt.platform.os === "osx" ? PathDialog.OpenApplication : PathDialog.OpenFile
        title: qsTr("Select the NeverD workbench executable")
        onAccepted: settingsDialog.setWorkbenchPath(backend.pathFromUrl(selectedFile.toString()))
    }
    PathDialog {
        id: exportDialog
        initialPath: backend.activeProject.directory || ""
        objectName: "exportSessionDialog"
        property string projectId
        property string sessionId
        property string sideChatId
        function showFor(project, session, side) {
            projectId = project
            sessionId = session
            sideChatId = side
            open()
        }
        title: qsTr("Export conversation…")
        fileMode: PathDialog.SaveFile
        nameFilters: [qsTr("Markdown files (*.md *.markdown)")]
        defaultSuffix: "md"
        onAccepted: backend.exportSession(projectId, sessionId, sideChatId, selectedFile)
    }
    PathDialog {
        id: memoryFileDialog
        initialPath: backend.activeProject.directory || ""
        property bool importing: true
        property string projectId
        property string objectId
        title: importing ? qsTr("Import object memory") : qsTr("Export object memory")
        fileMode: importing ? PathDialog.OpenFile : PathDialog.SaveFile
        nameFilters: [qsTr("Object memory (*.ndmemory.json)"), qsTr("JSON files (*.json)")]
        defaultSuffix: "ndmemory.json"
        onAccepted: backend.transferMemory(projectId, objectId, selectedFile.toString(), importing)
    }

    component Sheet: SheetDialog {
        id: sheet
        required property string glyph
        property color ink: Theme.activityInk
        parent: Overlay.overlay
        width: Math.min(560, window.width - 48)
        modal: true
        padding: Theme.dialogPadding
        topPadding: Theme.spaceMedium
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        header: SheetHeading {
            glyph: sheet.glyph
            ink: sheet.ink
            text: sheet.title
            bottomPadding: 0
        }
    }
    Sheet {
        id: removeDialog
        objectName: "removeProjectDialog"
        glyph: removeRecords.checked ? "trash" : "list_remove"
        ink: Theme.workspaceInk(glyph)
        title: qsTr("Remove %1?").arg(window.removeName)
        // Deleting is chosen anew each time, never left on from the last.
        onAboutToShow: removeRecords.checked = false
        onOpened: removeButton.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 12
            // Keep the location readable without floating a tooltip over
            // the deletion choice. Only very long paths need to scroll.
            ScrollPane {
                objectName: "removeLocation"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 3 * Math.ceil(Theme.baseMetrics.height))
                contentWidth: availableWidth
                contentHeight: removePath.implicitHeight
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                bar.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                onVisibleChanged: if (visible) scrollToStart()
                Label {
                    id: removePath
                    width: parent.width
                    text: window.removeDirectory
                    textFormat: Text.PlainText
                    color: Theme.secondary
                    // Preserve path order while aligning with the prose.
                    horizontalAlignment: Text.AlignLeft
                    wrapMode: Text.Wrap
                }
            }
            // Keep the project name and location together. Reserve the taller
            // translation so the check box stays under the pointer on toggle.
            StackLayout {
                Layout.fillWidth: true
                currentIndex: removeRecords.checked ? 1 : 0
                Label {
                    textFormat: Text.PlainText
                    text: qsTr("This only takes the project off the list. Nothing on disk is deleted: its folder, conversation and memory stay where they are, and Open project brings it back.")
                    color: Theme.text
                    wrapMode: Text.Wrap
                }
                Label {
                    textFormat: Text.PlainText
                    text: qsTr("The project leaves the list, and its conversation, memory and evidence are deleted with the .nd-harness folder. This cannot be undone. Other files in the folder are kept.")
                    color: Theme.text
                    wrapMode: Text.Wrap
                }
            }
            CheckField {
                id: removeRecords
                objectName: "removeProjectRecords"
                visible: window.removeHasRecords
                text: qsTr("Also delete the Harness's records of this project (the .nd-harness folder)")
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.topMargin: Theme.spaceSmall
                spacing: Theme.spaceSmall
                Item { Layout.fillWidth: true }
                ActionButton {
                    objectName: "cancelRemoveProject"
                    compactFace: true
                    text: qsTr("Cancel")
                    onClicked: removeDialog.close()
                }
                ActionButton {
                    compactFace: true
                    id: removeButton
                    // The label changes, but Cancel must not move.
                    readonly property string removeOnly: qsTr("Remove project")
                    readonly property string alsoDelete: qsTr("Remove and delete")
                    text: removeRecords.checked ? alsoDelete : removeOnly
                    FontMetrics { id: buttonMetrics; font: removeButton.font }
                    Layout.minimumWidth: removeRecords.visible
                        ? Math.ceil(Math.max(buttonMetrics.advanceWidth(removeOnly), buttonMetrics.advanceWidth(alsoDelete)))
                          + leftPadding + rightPadding : implicitWidth
                    primary: true
                    onClicked: {
                        // A refusal says why in its own sheet.
                        const records = removeRecords.visible && removeRecords.checked
                        removeDialog.close()
                        backend.removeProject(window.removeDirectory, records)
                    }
                }
            }
        }
    }
    // How NeverD reads the functions of a 32-bit ARM object whose image
    // does not say whether they are ARM or Thumb code. The sheet stays open
    // after saving: it then shows what the functions begin with.
    Sheet {
        id: functionModesDialog
        glyph: "code"
        height: Math.min(implicitHeight, parent.height - 48)
        horizontalPadding: 0
        property string projectId
        property string objectId
        title: qsTr("ARM/Thumb function modes")
        function show(project, object) {
            projectId = project
            objectId = object
            modesEditor.text = ""
            backend.readFunctionModes(project, object)
            open()
        }
        contentItem: FunctionModesEditor {
            id: modesEditor
            modes: backend.functionModes
            current: modes.projectId === functionModesDialog.projectId && modes.objectId === functionModesDialog.objectId
            onSaveRequested: text => backend.applyFunctionModes(functionModesDialog.projectId, functionModesDialog.objectId, text)
            onCloseRequested: functionModesDialog.close()
        }
    }
    Sheet {
        id: createDialog
        objectName: "newProjectDialog"
        // Browse is the folder action; the title is the form's first label.
        glyph: ""
        title: qsTr("New project")
        width: Math.min(Math.max(560, Theme.baseMetrics.height * 25), window.width - 48)
        focus: true
        onOpened: projectName.forceActiveFocus(Qt.ShortcutFocusReason)
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            FormLabel { id: newNameLabel; text: qsTr("Project name") }
            Field {
                id: projectName
                objectName: "newProjectName"
                placeholderText: qsTr("e.g. Windows API research")
                Accessible.name: newNameLabel.text
                Layout.fillWidth: true
                onAccepted: projectFolder.forceActiveFocus(Qt.TabFocusReason)
            }
            FormLabel {
                id: newFolderLabel
                text: qsTr("Project folder")
                Layout.topMargin: Theme.spaceSmall
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Field {
                    id: projectFolder
                    objectName: "newProjectFolder"
                    placeholderText: qsTr("Holds notes, reports and project memory")
                    Accessible.name: newFolderLabel.text
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    onAccepted: {
                        const target = createButton.enabled ? createButton : browseProject
                        target.forceActiveFocus(Qt.TabFocusReason)
                    }
                }
                ActionButton {
                    id: browseProject
                    objectName: "browseNewProject"
                    glyph: "open"
                    hint: qsTr("Browse…")
                    text: createDialog.availableWidth >= Theme.baseMetrics.height * 20 ? hint : ""
                    Layout.maximumWidth: createDialog.availableWidth * 0.38
                    onClicked: createFolderDialog.open()
                }
            }
            Label {
                textFormat: Text.PlainText
                text: qsTr("A .nd-harness folder is created in this directory to hold this project's own context. Analysis objects can be in other directories.")
                color: Theme.secondary
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.topMargin: Theme.spaceSmall
                spacing: Theme.spaceSmall
                Item { Layout.fillWidth: true }
                ActionButton { compactFace: true; text: qsTr("Cancel"); onClicked: createDialog.close() }
                ActionButton {
                    id: createButton
                    objectName: "confirmNewProject"
                    Layout.maximumWidth: createDialog.availableWidth * 0.6
                    compactFace: true
                    text: qsTr("Create project")
                    primary: true
                    enabled: projectName.text.trim().length > 0 && projectFolder.text.trim().length > 0
                    onClicked: {
                        if (backend.createProject(projectName.text, projectFolder.text)) {
                            createDialog.close()
                            projectName.clear()
                            projectFolder.clear()
                        }
                    }
                }
            }
        }
    }
    Sheet {
        id: updateSheet
        objectName: "updateSheet"
        readonly property bool hasCommand: window.updates.installCommand.length > 0
        readonly property bool done: !window.updates.busy && (!window.updates.updateAvailable || hasCommand)
        glyph: window.updates.failed ? "folder_alert" : done ? "check" : "sync"
        ink: window.updates.failed ? Theme.error : done ? Theme.resultInk : Theme.activityInk
        title: qsTr("Software Update")
        onOpened: updateLater.forceActiveFocus()
        onClosed: copiedCommand.stop()
        Timer { id: copiedCommand; interval: 1500 }
        contentItem: ColumnLayout {
            spacing: Theme.spaceMedium
            ColumnLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceTiny
                Label {
                    Layout.fillWidth: true
                    visible: window.updates.updateAvailable
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: Theme.emphasis
                    font.pointSize: Theme.basePointSize
                    font.weight: Font.DemiBold
                    text: qsTr("Available: %1").arg(window.updates.availableReleaseId)
                }
                Label {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: window.updates.updateAvailable ? Theme.secondary : Theme.text
                    font.pointSize: window.updates.updateAvailable ? Theme.smallPointSize : Theme.basePointSize
                    text: qsTr("Current version: %1").arg(window.updates.currentReleaseId)
                }
            }
            // The installer status already contains the command. Present it
            // once and let a long path scroll independently of the actions.
            ScrollPane {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 6 * Math.ceil(Theme.baseMetrics.height))
                contentWidth: availableWidth
                contentHeight: updateStatus.implicitHeight
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                bar.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                onVisibleChanged: if (visible) scrollToStart()
                Label {
                    id: updateStatus
                    objectName: "updateStatus"
                    width: parent.width
                    text: window.updates.status
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: window.updates.failed ? Theme.error : Theme.text
                    font.pointSize: Theme.basePointSize
                }
            }
            GridLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceSmall
                columns: width >= updateSkip.implicitWidth + updateActions.implicitWidth + columnSpacing ? 2 : 1
                columnSpacing: Theme.spaceSmall
                rowSpacing: Theme.spaceSmall
                ActionButton {
                    id: updateSkip
                    objectName: "updateSkip"
                    Layout.alignment: Qt.AlignLeft
                    visible: window.updates.updateAvailable
                    enabled: !window.updates.busy
                    text: qsTr("Skip this version")
                    quiet: true
                    onClicked: {
                        window.updates.skipAvailable()
                        updateSheet.close()
                    }
                }
                RowLayout {
                    id: updateActions
                    Layout.fillWidth: true
                    spacing: Theme.spaceSmall
                    Item { Layout.fillWidth: true }
                    ActionButton {
                        id: updateLater
                        objectName: "updateLater"
                        text: window.updates.updateAvailable && !updateSheet.done
                              ? qsTr("Later") : qsTr("Close")
                        quiet: updatePrimary.visible
                        onClicked: updateSheet.close()
                    }
                    ActionButton {
                        id: updatePrimary
                        objectName: "updatePrimary"
                        visible: window.updates.updateAvailable || updateSheet.hasCommand || window.updates.failed
                        enabled: !window.updates.busy
                        primary: true
                        // Reserve both labels so copying never moves a
                        // neighboring action under the pointer.
                        readonly property string copyLabel: qsTr("Copy Install Command")
                        readonly property string copiedLabel: qsTranslate("ChatTranscript", "Copied")
                        FontMetrics { id: actionMetrics; font: updatePrimary.font }
                        Layout.preferredWidth: updateSheet.hasCommand
                            ? Math.max(implicitWidth, Math.ceil(Math.max(actionMetrics.advanceWidth(copyLabel),
                                       actionMetrics.advanceWidth(copiedLabel))) + leftPadding + rightPadding)
                            : implicitWidth
                        text: updateSheet.hasCommand ? (copiedCommand.running ? copiedLabel : copyLabel)
                            : window.updates.failed ? qsTranslate("TurnUsageLabel", "Retry") : qsTr("Download")
                        onClicked: {
                            if (updateSheet.hasCommand) {
                                window.updates.copyInstallCommand()
                                copiedCommand.restart()
                            } else if (window.updates.updateAvailable) {
                                window.updates.downloadAndApply()
                            } else {
                                window.updates.check(true)
                            }
                        }
                    }
                }
            }
        }
    }
    WorkspaceSettings {
        id: settingsDialog
        parent: Overlay.overlay
        width: shell.width
        height: shell.height
        appWindow: window
        frame: windowFrame
        backend: controller
        onChooseWorkbench: guiFileDialog.open()
        onOpenModel: window.showModelSettings()
        onOpenToolCenter: window.showToolCenter()
        onCheckUpdates: {
            window.updates.check(true)
            updateSheet.open()
        }
        onExportRequested: (projectId, sessionId) => exportDialog.showFor(projectId, sessionId, "")
        onDeleteRequested: (projectId, sessionId, title) => window.confirmDeleteSession(projectId, sessionId, title)
    }
    Sheet {
        id: deleteSessionDialog
        glyph: "trash"
        ink: Theme.workspaceInk(glyph)
        property string projectId
        property string sessionId
        property string sessionTitle
        title: qsTr("Delete “%1”?").arg(sessionTitle)
        onOpened: keepSession.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: Theme.spaceMedium
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                color: Theme.secondary
                wrapMode: Text.Wrap
                text: qsTr("This permanently deletes the conversation and its side chats, including drafts, context, plans and goals. Project files, analysis objects, memory, evidence and run logs are kept.")
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Item { Layout.fillWidth: true }
                ActionButton { id: keepSession; compactFace: true; text: qsTr("Cancel"); onClicked: deleteSessionDialog.close() }
                ActionButton {
                    compactFace: true
                    text: qsTr("Delete conversation")
                    onClicked: {
                        deleteSessionDialog.close()
                        backend.deleteSession(deleteSessionDialog.projectId, deleteSessionDialog.sessionId)
                    }
                }
            }
        }
    }
    ToolCenter { id: toolCenter; backend: controller; parent: Overlay.overlay }
    ModelSettings { id: modelSettingsDialog; backend: controller; parent: Overlay.overlay }
    CoordinationDialog {
        id: coordinationDialog
        backend: window.backend
        onCollaborationRequested: collaborationDialog.showForChat()
        parent: Overlay.overlay
    }
    CollaborationDialog {
        id: collaborationDialog
        backend: window.backend
        parent: Overlay.overlay
    }
    SessionModelDialog {
        id: sessionModelDialog
        backend: controller
        parent: Overlay.overlay
        onGlobalRequested: window.showModelSettings()
    }
    GoalEditor { id: goalEditor; objectName: "goalEditor"; backend: controller; parent: Overlay.overlay }
    Sheet {
        id: memoryDialog
        onOpened: memoryText.forceActiveFocus()
        glyph: window.memoryRecordId ? "edit" : "plus"
        ink: Theme.workspaceInk(glyph)
        title: window.memoryRecordId ? qsTr("Edit and confirm memory") : window.memoryObject ? qsTr("Add object memory") : qsTr("Add project memory")
        contentItem: ColumnLayout {
            spacing: 12
            Label { textFormat: Text.PlainText; text: qsTr("Record a confirmed fact and its evidence source."); color: Theme.secondary; wrapMode: Text.Wrap; Layout.fillWidth: true }
            ScrollPane {
                Layout.fillWidth: true
                Layout.preferredHeight: 220
                NoteField {
                    id: memoryText
                    objectName: "memoryEditor"
                    Accessible.name: memoryDialog.title
                    saveAction: memorySave
                    placeholderText: qsTr("e.g. key functions, call relationships, addresses and how they were verified…")
                }
            }
            RowLayout {
                Item { Layout.fillWidth: true }
                ActionButton { compactFace: true; text: qsTr("Cancel"); onClicked: memoryDialog.close() }
                ActionButton {
                    id: memorySave
                    objectName: "memorySave"
                    compactFace: true
                    text: qsTr("Save memory")
                    hint: text + " · " + memoryText.saveHint
                    primary: true
                    enabled: !memoryText.inputMethodComposing && memoryText.text.trim().length > 0
                    onClicked: {
                        const ok = window.memoryRecordId ? backend.editMemory(window.memoryObject, window.memoryRecordId, memoryText.text) : backend.addMemory(window.memoryObject, memoryText.text)
                        if (ok) memoryDialog.close()
                    }
                }
            }
        }
    }
    Sheet {
        id: failureDialog
        glyph: "folder_alert"
        ink: Theme.error
        title: qsTr("Operation not completed")
        closePolicy: startupError ? Popup.NoAutoClose : Popup.CloseOnEscape
        contentItem: ColumnLayout {
            spacing: 16
            Label { id: failureText; textFormat: Text.PlainText; color: Theme.text; wrapMode: Text.Wrap; Layout.fillWidth: true }
            ActionButton {
                compactFace: true
                text: startupError ? qsTr("Quit") : qsTr("OK")
                primary: true
                Layout.alignment: Qt.AlignRight
                onClicked: startupError ? Qt.quit() : failureDialog.close()
            }
        }
    }
    ContextPicker {
        id: contextPicker
        previewLabel: window.previewLabel
        backend: window.backend
        onAddObjectRequested: objectFileDialog.open()
    }
    Connections {
        target: backend
        function onPreviewChanged() {
            if (backend.previewTitle && details.floating && details.activeView.kind === "files")
                window.sideOpen = false
        }
        function onEvidenceOpened(id, title) { window.showEvidence(id, title) }
        function onSideChatOpened() { window.openSide("chat", "") }
        function onNotice(message) { window.noticeText = message; noticeTimer.restart() }
        function onOperationError(message) { failureText.text = message; failureDialog.open() }
        function onWorkspaceChanged() { window.syncConversation() }
    }
}
