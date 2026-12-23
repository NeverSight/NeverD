pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A temporary desktop workspace. Keep chat and its drafts mounted behind
// it, but never expose buffers, Git or write operations to the chat runtime.
Popup {
    id: workspace
    objectName: "editorWorkspace"
    required property var appWindow
    required property var frame
    required property var backend
    property string root
    property string projectName
    property string projectId
    property var originalObjects: []
    readonly property var objects: projectId === backend.activeId
        ? originalObjects.concat((backend.activeProject.objects || []).map(o => o.path || "")) : originalObjects
    property var tabs: []
    property int visitOrder: 0
    property var closedFiles: []
    property var past: []
    property var future: []
    readonly property string reopenLabel: qsTr("Reopen closed file")
    readonly property string reopenKeys: backend.shortcutText("Ctrl+Shift+T")
    readonly property var pages: patch.diffTitle ? tabs.concat(patch) : tabs
    property var current: null
    property var returnPage: null
    readonly property bool viewingDiff: !!current && current === patch
    readonly property var dirtyPaths: tabs.filter(tab => tab.dirty).map(tab => tab.title)
    property bool showGit: false
    property int followChange: 0
    property bool sidebar: true
    property string savedPreview
    property int savedLine: 1
    property bool quitting: false
    property string problem
    readonly property bool blocked: tabMenu.visible || files.visible || quickOpen.visible || keys.visible
                                    || confirm.visible || gitPanel.confirming || diffFiles.choosing
                                    || tabPicker.visible || changePicker.visible || !!current?.peeking
    readonly property bool ready: opened && !blocked && !appWindow.activeFocusItem?.inputMethodComposing
    readonly property bool pending: gitPanel.trusted && gitPanel.git.busy
    anchors.centerIn: parent
    focus: true
    modal: true
    padding: 0
    closePolicy: Popup.NoAutoClose
    Overlay.modal: Item {}
    background: Rectangle { color: Theme.content }

    function begin(path, location, git, reason) {
        root = backend.activeProject.directory
        projectName = backend.activeProject.name
        projectId = backend.activeId
        originalObjects = (backend.activeProject.objects || []).map(o => o.path || "")
        showGit = git
        backend.refreshFiles()
        open()
        if (path) openFile(path, location)
        // A click selects the Git tab, not the Trust command. Give the
        // shortcut a real focus change even when the tab is already open.
        else if (git && !Theme.keyboardFocus(reason)) gitMode.forceActiveFocus(reason)
        else if (git) gitPanel.focusEntry()
        else openButton.forceActiveFocus()
    }
    function showPage(page) {
        problem = ""
        current = page
        if (page) {
            if (!page.diff) page.lastVisit = ++visitOrder
            page.focusEditor()
            Qt.callLater(workspace.revealCurrent)
        } else openButton.forceActiveFocus()
    }
    // Only explicit jumps and file changes make stops. Typing, scrolling,
    // finding the next match and refreshing the one reusable diff do not.
    function record(page) {
        past = past.concat(page.visit()).slice(-page.document.navigationLimit)
        future = []
    }
    function activate(page) {
        const previous = viewingDiff ? returnPage : current
        if (!page.diff && previous && previous !== page) record(previous)
        showPage(page)
    }
    function pruneVisits(reloaded = null) {
        const prune = trail => {
            const live = trail.filter(point => point.page !== reloaded && tabs.includes(point.page))
            // Closing the front tab may have already returned us to the
            // destination. Do not spend the next Back or Forward on it.
            while (live.length) {
                const last = live[live.length - 1]
                if (last.page !== current || !current.atVisit(last)) break
                live.pop()
            }
            return live
        }
        past = prune(past)
        future = prune(future)
    }
    function travel(back) {
        const trail = back ? past : future
        if (!trail.length || !current || viewingDiff) return
        const target = trail[trail.length - 1]
        const here = current.visit()
        past = back ? past.slice(0, -1) : past.concat(here)
        future = back ? future.concat(here) : future.slice(0, -1)
        showPage(target.page)
        target.page.resumeVisit(target)
    }
    function openFile(path, location = 0, create = false) {
        let page = tabs.find(tab => tab.document.path === path)
        if (!page) {
            page = tabComponent.createObject(editArea)
            if (!page.document.open(root, path, objects, create)) {
                problem = page.document.problem
                page.destroy()
                return
            }
            tabs = tabs.concat(page)
            activate(page)
            page.reset(location || 1)
        } else {
            const same = current === page
            activate(page)
            if (location) page.jump(location, same)
        }
        closedFiles = closedFiles.filter(entry => entry.path !== page.document.path)
        return page
    }
    function reopen() {
        if (!closedFiles.length) return
        const point = closedFiles[closedFiles.length - 1]
        // Drop a missing file, too: the next invocation should still work.
        closedFiles = closedFiles.slice(0, -1)
        const page = openFile(point.path)
        if (page) page.restore(point)
    }
    function browseFiles() {
        // Keep MRU independent of tab order and the Back/Forward cursor.
        // Git is optional: only use the already trusted status snapshot.
        const recent = tabs.slice().sort((a, b) => b.lastVisit - a.lastVisit)
        const paths = recent.map(page => page.document.path)
        gitPanel.treeStatus?.forEach((entry, path) => {
            if (entry.canOpen) paths.push(path)
        })
        quickOpen.browse(paths)
    }
    function choose(create) {
        files.creating = create
        files.open()
    }
    function presentDiff(path, text) {
        if (current && !viewingDiff) returnPage = current
        patch.showDiff(path, text)
        showPage(patch)
        if (followChange) patch.focusChange(gitPanel.git.nextHunk(followChange - 1, false))
        followChange = 0
    }
    function closeDiff() {
        followChange = 0
        if (viewingDiff) showPage(returnPage || tabs[tabs.length - 1] || null)
        returnPage = null
        patch.diffTitle = ""
        patch.input.clear()
    }
    function revealCurrent() {
        const index = tabList.model.indexOf(current)
        if (index < 0) return
        tabWheel.stop()
        tabList.positionViewAtIndex(index, ListView.Contain)
    }
    function selectNext(offset) {
        if (!pages.length) return
        activate(pages[(pages.indexOf(current) + offset + pages.length) % pages.length])
    }
    function rememberPreview(page) {
        if (page.document.path !== backend.previewPath) return
        savedPreview = page.document.path
        savedLine = Math.min(page.line, page.document.lineAt(page.input.length))
    }
    function saveTab(page) {
        if (!page || page.diff || !page.dirty) return true
        if (page.input.inputMethodComposing || pending) return false
        if (!page.document.save(objects)) {
            showPage(page)
            problem = page.document.problem
            return false
        }
        rememberPreview(page)
        problem = ""
        return true
    }
    function save(page) {
        if (!saveTab(page)) return false
        backend.refreshFiles()
        gitPanel.refresh()
        return true
    }
    function saveAll() {
        for (const tab of tabs)
            if (tab.dirty && !saveTab(tab)) return false
        backend.refreshFiles()
        gitPanel.refresh()
        return true
    }
    function removeTab(page) {
        if (page.diff) {
            closeDiff()
            return
        }
        if (!page.document.newFile) closedFiles = closedFiles.concat(page.location())
        const index = tabs.indexOf(page)
        tabs = tabs.filter(tab => tab !== page)
        if (page === returnPage) returnPage = null
        if (page === current) showPage(tabs[Math.min(index, tabs.length - 1)] || (patch.diffTitle ? patch : null))
        pruneVisits()
        page.destroy()
    }
    function closeOthers(keep) {
        const closing = tabs.filter(tab => tab !== keep && !tab.dirty)
        closedFiles = closedFiles.concat(closing.map(tab => tab.location()))
        if (closing.includes(returnPage)) returnPage = null
        tabs = tabs.filter(tab => tab === keep || tab.dirty)
        if (closing.includes(current)) showPage(keep)
        pruneVisits()
        for (const tab of closing) tab.destroy()
    }
    function closeTab(page) {
        if (!page) {
            requestExit(false)
            return
        }
        if (!page.dirty) removeTab(page)
        else confirm.ask("tab", page)
    }
    function reload(page) {
        if (!page || page.diff) return
        if (page.dirty) confirm.ask("reload", page)
        else reloadNow(page)
    }
    function reloadNow(page) {
        const line = page.line
        if (!page.document.reload(objects)) {
            problem = page.document.problem
            return
        }
        rememberPreview(page)
        problem = ""
        pruneVisits(page)
        page.reset(line)
        gitPanel.refresh()
    }
    function finish(quit) {
        quitting = quit
        close()
    }
    function requestExit(quit) {
        if (blocked || pending || appWindow.activeFocusItem?.inputMethodComposing) return
        if (dirtyPaths.length) confirm.ask(quit ? "quit" : "exit", null)
        else finish(quit)
    }
    function toggleGit(value) {
        showGit = value
        sidebar = true
        if (value) gitPanel.refresh()
        else backend.refreshFiles()
    }
    // Reuse the tab and its live selection, including unsaved text. An
    // index row is not a request to load that revision into an editor.
    function editWorkingFile(path, line = 0) {
        openFile(root + (root.endsWith("/") ? "" : "/") + path, line)
    }
    function revealDiffFile() {
        const git = gitPanel.git
        if (!git.diffPath || git.diffCommit) return
        const path = git.diffPath
        // The index may not match either the working tree or a dirty buffer.
        const line = dirtyPaths.includes(path) ? 0 : git.workingLine(patch.line)
        editWorkingFile(path, line)
    }
    Component {
        id: tabComponent
        CodeEditor {
            id: page
            property int lastVisit: 0
            acceptShortcuts: workspace.ready && !gitScope.activeFocus
            anchors.fill: parent
            visible: workspace.current === page
            onLeavingLocation: workspace.record(page)
            onListChanges: changePicker.show()
            // A staged snapshot has no reliable positions in a working
            // buffer. Never project it, or a saved diff over unsaved text.
            reviewed: visible && !dirty && !document.conflict && !workspace.pending && patch.diffTitle === title
                      && gitPanel.git.diffPath === title && !gitPanel.git.diffStaged
                      && !gitPanel.git.diffCommit ? gitPanel.git : null
            onRevealChange: row => {
                workspace.showPage(patch)
                patch.focusChange(row)
            }
        }
    }
    component DiffSide: ActionButton {
        required property bool staged
        readonly property var entry: gitPanel.trusted && workspace.current
            ? (staged ? gitPanel.git.staged : gitPanel.git.changes).find(item => item.path === workspace.current.title)
            : null
        readonly property string label: staged ? qsTranslate("GitPanel", "Staged") : qsTranslate("GitPanel", "Changes")
        objectName: staged ? "gitShowStaged" : "gitShowChanges"
        visible: !!entry?.available && !(workspace.viewingDiff && gitPanel.git.diffCommit)
        enabled: !workspace.pending
        checked: workspace.viewingDiff && gitPanel.git.diffStaged === staged
        quiet: true
        glyph: staged ? "check" : "diff"
        glyphColor: staged ? Theme.resultInk : Theme.activityInk
        hint: label
        text: editArea.showActionText ? label : ""
        font.pointSize: Theme.smallPointSize
        Layout.preferredHeight: Theme.navigationHeight
        Layout.maximumWidth: Math.max(Theme.rowHeight, editArea.width * 0.23)
        onClicked: gitPanel.git.showDiff(entry.path, staged)
    }
    PathDialog {
        id: files
        objectName: "editorFileDialog"
        property bool creating: false
        title: creating ? qsTr("New file") : qsTr("Open file")
        fileMode: creating ? PathDialog.SaveFile : PathDialog.OpenFiles
        initialPath: workspace.root
        allowReplace: false
        onAccepted: {
            // Opening another valid tab must not swallow an earlier error.
            let firstError = ""
            for (const url of selectedFiles) {
                const path = workspace.backend.pathFromUrl(url.toString())
                workspace.openFile(path, 0, creating)
                if (workspace.problem && !firstError)
                    firstError = path + " · " + workspace.problem
            }
            if (firstError) workspace.problem = firstError
        }
    }
    // Use the same reviewed rows in the unified diff, the two-column
    // projection and the clean file. Filtering never moves the selection.
    SearchPicker {
        id: changePicker
        parent: editArea
        filterName: "gitChangeQuery"
        listName: "gitChangeResults"
        width: Math.min(540, Math.max(0, editArea.width - 2 * Theme.spaceMedium))
        x: (editArea.width - width) / 2
        y: Theme.spaceSmall
        maximumRows: Math.max(1, Math.min(8, Math.floor(editArea.height / Theme.rowHeight) - 3))
        placeholder: qsTranslate("CodeEditor", "Search changes in this file")
        emptyMessage: qsTranslate("WorkspaceSettings", "No matches")
        titleRole: "title"
        detailRole: "detail"
        glyphFor: entry => entry.symbol
        inkFor: glyph => glyph === "plus" ? Theme.replySyntax.added
                         : glyph === "remove" ? Theme.replySyntax.removed : Theme.secondary
        readonly property var source: workspace.current?.changeSet
        onSourceChanged: if (visible) close()
        Connections {
            target: gitPanel.git
            function onBusyChanged() { if (changePicker.visible) changePicker.close() }
        }
        matches: {
            if (!visible || !source) return []
            return source.changeOutline(query).map(entry => {
                const line = qsTr("Line %1").arg(entry.line)
                // If searching, describe the matched side. Its line number
                // can belong to the old file even in a mixed change.
                if (query) {
                    const added = source.lineNumbers(entry.row).y !== 0
                    const side = added ? qsTranslate("ReviewView", "After") : qsTranslate("ReviewView", "Before")
                    return {block: entry.block, row: entry.row, title: entry.title,
                            symbol: added ? "plus" : "remove", detail: side + " · " + line}
                }
                const counts = "\u2066+" + entry.added + "  −" + entry.removed + "\u2069"
                return {block: entry.block, row: entry.row, title: entry.title || line,
                        symbol: !entry.removed ? "plus" : !entry.added ? "remove" : "diff",
                        detail: entry.title ? line + "  ·  " + counts : counts}
            })
        }
        checkedIndex: matches.findIndex(entry => entry.block === workspace.current?.markedBlock)
        onChosen: entry => {
            if (!source || source.busy) return
            if (workspace.viewingDiff) patch.focusChange(entry.row)
            else workspace.current.previewChange(entry.row)
        }
    }

    SearchPicker {
        id: tabPicker
        parent: moreTabs
        filterName: "editorTabQuery"
        listName: "editorTabRows"
        width: Math.min(480, Math.max(0, workspace.width - 2 * Theme.spaceLarge))
        x: moreTabs.mirrored ? moreTabs.width - width : 0
        placeholder: qsTranslate("SidebarTabs", "Search open tabs")
        emptyMessage: qsTranslate("WorkspaceSettings", "No matches")
        titleRole: "name"
        detailRole: "detail"
        glyphFor: entry => entry.kind ? "diff" : Theme.fileGlyph(entry.path)
        matches: {
            if (!visible) return []
            const terms = query.split(/\s+/)
            const found = []
            for (const page of workspace.pages) {
                const path = page.title
                const kind = page.diff ? (page.revisionLabel
                    || (gitPanel.git.diffStaged ? stagedSide.label : workingSide.label)) : ""
                const key = (path + " " + kind).toLowerCase()
                if (!terms.every(term => key.includes(term))) continue
                const folder = path.slice(0, path.lastIndexOf("/") + 1)
                const name = kind ? page.filename + " · " + kind : page.filename + (page.dirty ? "  •" : "")
                found.push({page, path, kind, name, detail: folder || "./"})
            }
            return found
        }
        checkedIndex: matches.findIndex(entry => entry.page === workspace.current)
        onChosen: entry => workspace.activate(entry.page)
    }

    ThemedMenu {
        id: tabMenu
        parent: Overlay.overlay
        property var page
        function show(tab, origin) {
            page = tab
            workspace.appWindow.popupAt(tabMenu, origin)
        }
        ThemedMenuItem {
            objectName: "tabCopyPath"
            text: qsTr("Copy relative path")
            glyph: "copy"
            ink: Theme.chrome("IconEdit")
            onTriggered: tabMenu.page.copyPath()
        }
        ThemedMenuItem {
            objectName: "tabCopyLocation"
            visible: !!tabMenu.page && !tabMenu.page.diff
            text: qsTranslate("SourceBar", "Copy file location")
            keyHint: tabMenu.page === workspace.current ? workspace.backend.shortcutText("Ctrl+Shift+C") : ""
            glyph: "go_to"
            ink: Theme.activityInk
            onTriggered: tabMenu.page.copyLocation()
        }
        ThemedMenuItem {
            objectName: "tabFileHistory"
            text: qsTranslate("GitHistoryDialog", "File history")
            glyph: "clock"
            ink: Theme.resultInk
            visible: gitPanel.hasTree
            enabled: gitPanel.canBrowse && !!tabMenu.page && !tabMenu.page.document.newFile
            onTriggered: gitPanel.history(tabMenu.page.title)
        }
        ThemedSeparator {}
        ThemedMenuItem {
            objectName: "tabClose"
            text: qsTranslate("SidebarTabs", "Close tab")
            keyHint: tabMenu.page === workspace.current ? workspace.backend.shortcutText("Ctrl+W") : ""
            glyph: "close_small"
            onTriggered: workspace.closeTab(tabMenu.page)
        }
        ThemedMenuItem {
            objectName: "tabCloseOthers"
            glyph: "clear"
            text: qsTr("Close other saved files")
            enabled: workspace.tabs.some(tab => tab !== tabMenu.page && !tab.dirty)
            onTriggered: workspace.closeOthers(tabMenu.page)
        }
        ThemedMenuItem {
            objectName: "tabReopen"
            glyph: "discard"
            ink: Theme.activityInk
            text: workspace.reopenLabel
            keyHint: workspace.reopenKeys
            enabled: !!workspace.closedFiles.length
            onTriggered: workspace.reopen()
        }
    }
    ShortcutGuide { id: keys; backend: workspace.backend; editorMode: true }
    component TravelButton: ActionButton {
        id: travelButton
        required property bool back
        readonly property string keysText: back ? keys.backKey : keys.forwardKey
        objectName: back ? "editorBack" : "editorForward"
        glyph: back ? "back" : "forward"
        hint: (back ? qsTr("Previous location") : qsTr("Next location"))
            + " · " + workspace.backend.shortcutText(keysText)
        enabled: workspace.ready && !!workspace.current && !workspace.viewingDiff
                 && (back ? workspace.past.length : workspace.future.length) > 0
        onClicked: workspace.travel(back)
        Shortcut {
            enabled: travelButton.enabled && !gitScope.activeFocus
            sequence: travelButton.keysText
            onActivated: workspace.travel(travelButton.back)
        }
    }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+/"; onActivated: keys.open() }
    Shortcut { enabled: workspace.ready && !workspace.pending; sequence: "Ctrl+Shift+S"; onActivated: workspace.saveAll() }
    Shortcut { enabled: workspace.ready && !workspace.pending; sequence: "Ctrl+S"; onActivated: workspace.save(workspace.current) }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+W"; onActivated: workspace.closeTab(workspace.current) }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+Shift+T"; onActivated: workspace.reopen() }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+N"; onActivated: workspace.choose(true) }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+O"; onActivated: workspace.choose(false) }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+P"; autoRepeat: false; onActivated: workspace.browseFiles() }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+B"; onActivated: workspace.sidebar = !workspace.sidebar }
    Shortcut { enabled: workspace.ready; sequence: "Ctrl+Shift+E"; onActivated: workspace.toggleGit(false) }
    Shortcut {
        enabled: workspace.ready
        sequence: "Ctrl+Shift+G"
        autoRepeat: false
        onActivated: {
            workspace.toggleGit(true)
            gitPanel.focusEntry()
        }
    }
    Shortcut { enabled: workspace.ready; sequence: keys.physical + "Tab"; onActivated: workspace.selectNext(1) }
    Shortcut { enabled: workspace.ready; sequence: keys.physical + "Shift+Tab"; onActivated: workspace.selectNext(-1) }
    Shortcut {
        enabled: workspace.ready && gitScope.activeFocus && gitPanel.hasTree
        sequence: "Ctrl+F"
        onActivated: gitPanel.showFilter()
    }
    Shortcut {
        enabled: workspace.ready && gitScope.activeFocus && gitPanel.filtering
        sequence: "Escape"
        onActivated: gitPanel.closeFilter()
    }
    Shortcut {
        enabled: workspace.ready && !workspace.current?.searching && !(gitScope.activeFocus && gitPanel.filtering)
        sequence: "Escape"
        onActivated: {
            if (workspace.viewingDiff) workspace.closeDiff()
            else workspace.requestExit(false)
        }
    }

    contentItem: ColumnLayout {
        spacing: 0
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.topBarHeight
            color: Theme.navigationSurface
            WindowDrag { anchors.fill: parent }
            ProjectFilePicker {
                id: quickOpen
                width: Math.min(600, parent.width - 2 * Theme.spaceLarge)
                x: (parent.width - width) / 2
                backend: workspace.backend
                currentPath: workspace.current?.document.path || ""
                prefix: workspace.root.endsWith("/") ? workspace.root : workspace.root + "/"
                onChosen: file => workspace.openFile(file.path, file.lines || 0)
            }
            RowLayout {
                anchors.fill: parent
                spacing: 0
                ActionButton {
                    objectName: "backToConversation"
                    glyph: "comment"; hint: qsTr("Back to conversation")
                    glyphColor: Theme.chatRowInk
                    enabled: !workspace.pending
                    onClicked: workspace.requestExit(false)
                }
                ActionButton {
                    glyph: "subviews"
                    hint: qsTranslate("ShortcutGuide", "Toggle file tree")
                    checked: workspace.sidebar
                    onClicked: workspace.sidebar = !workspace.sidebar
                }
                Rectangle {
                    Layout.leftMargin: Theme.spaceSmall
                    Layout.rightMargin: Theme.spaceSmall
                    implicitWidth: 1
                    implicitHeight: Theme.iconSize
                    color: Theme.softLine
                }
                TravelButton { back: true }
                TravelButton { back: false }
                Label {
                    Layout.leftMargin: Theme.spaceSmall
                    Layout.rightMargin: Theme.spaceSmall
                    text: workspace.projectName
                    textFormat: Text.PlainText
                    color: Theme.secondary
                    elide: Text.ElideMiddle
                    Layout.maximumWidth: Math.min(workspace.width / 5, implicitWidth)
                }
                Label {
                    visible: !!workspace.current
                    text: "/"
                    textFormat: Text.PlainText
                    color: Theme.quiet
                }
                Label {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.leftMargin: Theme.spaceSmall
                    Layout.rightMargin: Theme.spaceSmall
                    text: workspace.current?.title || qsTr("Code editor")
                    horizontalAlignment: Text.AlignLeft
                    color: Theme.text
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    HoverHandler { id: headingHover }
                    ThemedToolTip { visible: headingHover.hovered && parent.truncated; text: parent.text }
                }
                ActionButton {
                    id: openButton
                    objectName: "editorOpen"
                    glyph: "open"; glyphColor: Theme.folderInk
                    hint: qsTr("Open file") + " · " + workspace.backend.shortcutText("Ctrl+O")
                    onClicked: workspace.choose(false)
                }
                ActionButton {
                    objectName: "editorNew"
                    glyph: "new_file"; hint: qsTr("New file") + " · " + workspace.backend.shortcutText("Ctrl+N")
                    onClicked: workspace.choose(true)
                }
                ActionButton {
                    objectName: "editorSave"
                    glyph: "save"
                    glyphColor: Theme.activityInk
                    hint: qsTranslate("PathDialog", "Save") + " · " + workspace.backend.shortcutText("Ctrl+S")
                    enabled: !!workspace.current?.dirty && !workspace.pending
                    onClicked: workspace.save(workspace.current)
                }
                ActionButton {
                    objectName: "editorSearch"
                    glyph: "search"; hint: qsTranslate("CodeEditor", "Find")
                    enabled: !!workspace.current
                    onClicked: workspace.current.search("find")
                }
                ActionButton {
                    objectName: "editorReload"
                    glyph: "refresh"; hint: qsTr("Reload from disk")
                    enabled: !!workspace.current && !workspace.viewingDiff && !workspace.pending
                    onClicked: workspace.reload(workspace.current)
                }
                Rectangle {
                    Layout.leftMargin: Theme.spaceSmall
                    Layout.rightMargin: Theme.spaceSmall
                    implicitWidth: 1
                    implicitHeight: Theme.iconSize
                    color: Theme.softLine
                }
                WindowControl { kind: "minimize"; frame: workspace.frame; appWindow: workspace.appWindow; Layout.fillHeight: true }
                WindowControl { kind: "maximize"; frame: workspace.frame; appWindow: workspace.appWindow; Layout.fillHeight: true }
                WindowControl { kind: "close"; frame: workspace.frame; appWindow: workspace.appWindow; Layout.fillHeight: true }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0
            Rectangle {
                visible: workspace.sidebar
                Layout.fillHeight: true
                id: rail
                property int filesWidth: 0
                property int gitWidth: 0
                Layout.preferredWidth: editorGrip.panelWidth
                color: Theme.navigationSurface
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: Theme.spaceSmall
                    spacing: Theme.spaceSmall
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spaceTiny
                        ActionButton {
                            objectName: "editorFiles"
                            glyphSize: Theme.iconSize - 2
                            glyph: "folder"
                            glyphColor: Theme.folderInk
                            checked: !workspace.showGit
                            text: qsTranslate("SidePanel", "Files")
                            Layout.maximumWidth: Math.max(Theme.rowHeight, editorGrip.panelWidth - 2 * Theme.spaceSmall
                                - gitMode.implicitWidth - (refreshTree.visible ? refreshTree.implicitWidth : 0) - 3 * Theme.spaceTiny)
                            onClicked: workspace.toggleGit(false)
                        }
                        ActionButton {
                            id: gitMode
                            objectName: "editorGit"
                            glyphSize: Theme.iconSize - 2
                            glyph: "git"
                            glyphColor: Theme.resultInk
                            checked: workspace.showGit
                            text: "Git"
                            hint: qsTr("Source control") + " · " + workspace.backend.shortcutText("Ctrl+Shift+G")
                            onClicked: workspace.toggleGit(true)
                        }
                        Item { Layout.fillWidth: true }
                        ActionButton {
                            id: refreshTree
                            visible: !workspace.showGit
                            glyph: "refresh"
                            hint: qsTranslate("SidePanel", "Refresh files")
                            onClicked: {
                                workspace.backend.refreshFiles()
                                gitPanel.refresh()
                            }
                        }
                    }
                    ProjectTree {
                        objectName: "editorTree"
                        visible: !workspace.showGit
                        backend: workspace.backend
                        currentPath: workspace.current?.document.path || ""
                        status: gitPanel.treeStatus
                        busy: workspace.pending
                        onDiffRequested: (path, staged) => gitPanel.git.showDiff(path, staged)
                        onFileRequested: path => workspace.openFile(path)
                    }
                    FocusScope {
                        id: gitScope
                        visible: workspace.showGit
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        GitPanel {
                            id: gitPanel
                            anchors.fill: parent
                            root: workspace.root
                            activeFile: workspace.current?.title || ""
                            viewingDiff: workspace.viewingDiff
                            objects: workspace.objects
                            dirtyPaths: workspace.dirtyPaths
                            onReturnFocus: if (workspace.current) workspace.current.focusEditor()
                            onEditFile: path => workspace.editWorkingFile(path)
                            onShowDiff: (path, text) => workspace.presentDiff(path, text)
                            onChanged: {
                                if (!git.diffPath && patch.diffTitle) workspace.closeDiff()
                                if (!visible && !confirming && git.problem) workspace.problem = git.problem
                            }
                        }
                    }
                }
            }
            Rectangle {
                visible: workspace.sidebar
                Layout.fillHeight: true
                implicitWidth: 1
                color: Theme.softLine
                z: 1
                PaneGrip {
                    id: editorGrip
                    objectName: "editorSidebarResize"
                    anchors.centerIn: parent
                    height: parent.height
                    panelOnLeft: !rail.LayoutMirroring.enabled
                    preferred: workspace.showGit ? rail.gitWidth : rail.filesWidth
                    automaticWidth: Math.min(workspace.width * 0.38, workspace.showGit ? 326 : Theme.sidebarWidth)
                    // Keep a readable filename between the tree indent and
                    // two change targets even at larger interface sizes.
                    minimum: Math.min(maximum, Math.max(workspace.showGit ? Theme.sidebarNarrowWidth : Theme.sidebarMinimumWidth,
                                                        2 * Theme.navigationHeight + Math.ceil(7 * Theme.baseMetrics.height)))
                    maximum: Math.min(Theme.detailsMaximumWidth, workspace.width - Theme.conversationMinimumWidth)
                    onAdjusted: value => {
                        if (workspace.showGit) rail.gitWidth = value
                        else rail.filesWidth = value
                    }
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Layout.fillHeight: true
                spacing: 0
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.controlHeight + Theme.spaceTiny
                    color: Theme.content
                    visible: workspace.tabs.length || !!patch.diffTitle
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Theme.spaceTiny
                        anchors.rightMargin: Theme.spaceTiny
                        spacing: Theme.spaceSmall
                        RowLayout {
                            id: tabStrip
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumWidth: 0
                            spacing: Theme.spaceTiny
                            // Measure without the overflow button so widening
                            // the window can bring back the full strip.
                            readonly property bool compact: workspace.pages.length > 1
                                && width < Math.max(280, Theme.baseMetrics.height * 16)
                            ActionButton {
                                id: moreTabs
                                objectName: "openEditorTabs"
                                visible: tabPicker.visible || tabStrip.compact
                                    || (workspace.pages.length > 1 && tabList.contentWidth > tabStrip.width)
                                glyph: "outline"
                                hint: tabPicker.placeholder
                                checked: tabPicker.visible
                                onClicked: tabPicker.show()
                            }
                            ListView {
                                id: tabList
                                orientation: ListView.Horizontal
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                clip: true
                                model: tabStrip.compact && workspace.current ? [workspace.current] : workspace.pages
                                Layout.minimumWidth: 0
                                onWidthChanged: if (workspace.current) Qt.callLater(workspace.revealCurrent)
                                spacing: Theme.spaceTiny
                                delegate: Item {
                                    id: tab
                                    required property var modelData
                                    readonly property bool active: modelData === workspace.current
                                    readonly property bool clipped: Theme.clipsGlyph(tab, tabList, true)
                                    width: Math.min(tabList.width, 218, caption.implicitWidth + dismiss.implicitWidth + Theme.spaceSmall)
                                    height: tabList.height
                                    readonly property real viewportX: x - tabList.contentX
                                    HoverHandler { id: hover }
                                    RowLayout {
                                        // Never offer a detached close button or just
                                        // an icon from the next tab at a clipped edge.
                                        visible: tab.active || (tab.viewportX + tab.width >= dismiss.width + Theme.iconSize
                                            && tab.viewportX <= tabList.width - 2 * Theme.iconSize)
                                        anchors.fill: parent
                                        spacing: 0
                                        ActionButton {
                                            id: caption
                                            clipGlyph: tab.clipped
                                            objectName: "editorTab:" + (tab.modelData?.title ?? "")
                                            Layout.fillWidth: true
                                            Layout.minimumWidth: 0
                                            Layout.fillHeight: true
                                            // Like the sidebar tabs, share one inset face with
                                            // the close target. A lone file needs no highlight.
                                            Accessible.selected: tab.active
                                            checked: tab.active && workspace.pages.length > 1
                                            leftInset: checked && mirrored ? -dismiss.width : 0
                                            rightInset: checked && !mirrored ? -dismiss.width : 0
                                            topInset: Math.max(0, (height - Theme.navigationHeight) / 2)
                                            bottomInset: topInset
                                            glyph: tab.modelData?.diff ? "diff" : Theme.fileGlyph(tab.modelData?.title, tab.modelData?.language)
                                            glyphColor: Theme.highContrast ? foreground : Theme.fileInk(glyph)
                                            pathHint: true
                                            text: {
                                                const page = tab.modelData
                                                if (!page) return ""
                                                if (page.revisionLabel)
                                                    return page.filename + " · " + gitPanel.git.diffCommit.slice(0, 8)
                                                if (page.diff || !workspace.tabs.some(t => t !== page && t.filename === page.filename))
                                                    return page.filename
                                                return page.title
                                            }
                                            elideMode: Text.ElideMiddle
                                            hint: (tab.modelData?.title || "")
                                                  + (tab.modelData?.revisionLabel ? " · " + tab.modelData.revisionLabel : "")
                                            onClicked: workspace.activate(tab.modelData)
                                            Keys.onMenuPressed: tabMenu.show(tab.modelData, caption)
                                            TapHandler {
                                                acceptedButtons: Qt.RightButton | Qt.MiddleButton
                                                onTapped: (point, button) => {
                                                    caption.hintAnswered = true
                                                    if (button === Qt.MiddleButton) workspace.closeTab(tab.modelData)
                                                    else tabMenu.show(tab.modelData, caption)
                                                }
                                            }
                                        }
                                        ActionButton {
                                            id: dismiss
                                            clipGlyph: tab.clipped
                                            objectName: "editorClose:" + (tab.modelData?.title ?? "")
                                            hint: qsTranslate("CodeEditor", "Close") + " · " + (tab.modelData?.title ?? "")
                                            glyph: "close_small"
                                            opacity: tab.active || hover.hovered || visualFocus || tab.modelData?.dirty ? 1 : 0.45
                                            glyphColor: dot.visible ? "transparent" : Theme.secondary
                                            onClicked: workspace.closeTab(tab.modelData)
                                            Rectangle {
                                                id: dot
                                                visible: !!tab.modelData?.dirty && !dismiss.hovered && !dismiss.visualFocus
                                                anchors.centerIn: parent
                                                width: Theme.spaceSmall; height: width; radius: width / 2
                                                color: Theme.activityInk
                                            }
                                        }
                                    }
                                }
                                WheelScroll {
                                    id: tabWheel
                                    viewport: tabList
                                    step: Math.min(tabList.width / 2, 180)
                                    orientation: Qt.Horizontal
                                }
                                VerticalWheel {
                                    enabled: tabWheel.enabled
                                    step: tabWheel.step
                                    onScroll: (distance, precise) => tabWheel.advance(distance, precise)
                                }
                            }
                        }
                        DiffSide { id: workingSide; staged: false }
                        DiffSide { id: stagedSide; staged: true }
                        ActionButton {
                            objectName: "gitDiffHistory"
                            visible: workspace.viewingDiff && !!gitPanel.git.diffCommit
                            enabled: gitPanel.canBrowse
                            glyph: "clock"
                            hint: qsTranslate("GitHistoryDialog", "File history")
                            text: editArea.showActionText ? hint : ""
                            font.pointSize: Theme.smallPointSize
                            Layout.maximumWidth: Math.max(Theme.rowHeight, editArea.width * 0.28)
                            onClicked: gitPanel.history(gitPanel.git.diffPath, true)
                        }
                        ActionButton {
                            objectName: "gitEditFile"
                            visible: workspace.viewingDiff && !gitPanel.git.diffCommit
                                     && !!(gitPanel.git.diffStaged ? stagedSide : workingSide).entry?.canOpen
                            glyph: "edit"; hint: qsTr("Edit file")
                            onClicked: workspace.revealDiffFile()
                        }
                        // Keep the file arrows against the trailing edge;
                        // other actions change width from one file to the next.
                        GitDiffNavigator {
                            id: diffFiles
                            repo: gitPanel.git
                            files: gitPanel.diffFiles
                            backend: workspace.backend
                            compact: editArea.width < Math.max(500, Theme.baseMetrics.height * 22)
                            shortcuts: workspace.ready && !gitScope.activeFocus && !patch.searching
                        }
                    }
                }
                RowLayout {
                    visible: !!workspace.problem
                    Layout.fillWidth: true
                    Layout.margins: Theme.spaceSmall
                    Icon { name: "folder_alert"; color: Theme.attention }
                    Label {
                        Layout.fillWidth: true
                        objectName: "editorError"
                        text: workspace.problem
                        textFormat: Text.PlainText
                        color: Theme.attention
                        wrapMode: Text.Wrap
                        maximumLineCount: 4
                        elide: Text.ElideMiddle
                        HoverHandler { id: errorHover }
                        ThemedToolTip { visible: errorHover.hovered && parent.truncated; text: parent.text }
                    }
                    ActionButton {
                        visible: !!workspace.current?.document.conflict
                        text: qsTr("Reload from disk")
                        compactFace: true
                        onClicked: workspace.reload(workspace.current)
                    }
                    ActionButton {
                        glyph: "close_small"; hint: qsTranslate("CodeEditor", "Close")
                        onClicked: workspace.problem = ""
                    }
                }
                Item {
                    id: editArea
                    readonly property bool showActionText: width >= Math.max(590, Theme.baseMetrics.height * 27)
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    CodeEditor {
                        id: patch
                        onListChanges: changePicker.show()
                        acceptShortcuts: workspace.ready && !gitScope.activeFocus
                        anchors.fill: parent
                        visible: workspace.viewingDiff
                        revision: gitPanel.git
                        mayStage: !workspace.pending && !gitPanel.git.diffCommit
                                  && (gitPanel.git.diffStaged || !workspace.dirtyPaths.includes(diffTitle))
                        onApplyChange: row => {
                            workspace.followChange = revision.nextHunk(row + 1, true)
                            if (patch.selecting)
                                revision.stageSelection(patch.selectedLines.x, patch.selectedLines.y, patch.sideBySide)
                            else
                                revision.stageHunk(row)
                        }
                    }
                    ColumnLayout {
                        anchors.centerIn: parent
                        width: Math.min(420, parent.width)
                        visible: !workspace.current
                        spacing: Theme.spaceSmall
                        PaneHint {
                            Layout.fillWidth: true
                            readonly property bool hasChanges: workspace.showGit && gitPanel.hasTree
                                && !!(gitPanel.git.staged.length || gitPanel.git.changes.length)
                            glyph: hasChanges ? "diff" : "code"
                            text: hasChanges ? qsTr("Select a change to view its diff.")
                                                    : qsTr("Open a text file or create one in this project.")
                        }
                        ActionButton {
                            objectName: "editorReopen"
                            visible: !!workspace.closedFiles.length
                            Layout.alignment: Qt.AlignHCenter
                            Layout.maximumWidth: parent.width
                            glyph: "discard"
                            text: workspace.reopenLabel + "  ·  " + workspace.reopenKeys
                            hint: workspace.closedFiles[workspace.closedFiles.length - 1]?.path || ""
                            onClicked: workspace.reopen()
                        }
                    }
                }
            }
        }
    }
    SheetDialog {
        id: confirm
        property var page
        property string action
        readonly property bool reload: action === "reload"
        function ask(kind, target) {
            page = target
            action = kind
            open()
        }
        parent: Overlay.overlay
        implicitWidth: 500
        width: Math.min(implicitWidth, workspace.width - 48)
        height: Math.min(implicitHeight, workspace.height - Theme.spaceLarge)
        modal: true
        focus: true
        padding: Theme.dialogPadding
        topPadding: Theme.spaceSmall
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        header: SheetHeading {
            glyph: confirm.reload ? "refresh" : "save"
            ink: confirm.reload ? Theme.resultInk : Theme.activityInk
            text: confirm.reload ? qsTr("Discard edits and reload?") : qsTr("Save changes before closing?")
        }
        contentItem: ColumnLayout {
            spacing: Theme.spaceMedium
            // A summary capped at six lines could omit files that Save all
            // or Discard would affect. Limit the viewport, not the list.
            ScrollList {
                id: reviewList
                objectName: "pendingFiles"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: 0
                Layout.preferredHeight: Math.min(contentHeight, 6 * Theme.navigationHeight)
                clip: true
                activeFocusOnTab: true
                bar.policy: contentHeight > height ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
                model: !confirm.visible ? [] : confirm.page ? [confirm.page.title] : workspace.dirtyPaths
                Keys.onPressed: event => {
                    if (event.key !== Qt.Key_Home && event.key !== Qt.Key_End) return
                    currentIndex = event.key === Qt.Key_Home ? 0 : count - 1
                    positionViewAtIndex(currentIndex, ListView.Contain)
                    event.accepted = true
                }
                delegate: Rectangle {
                    id: file
                    required property string modelData
                    objectName: "pendingFile:" + modelData
                    readonly property int split: modelData.lastIndexOf("/")
                    readonly property bool focused: reviewList.activeFocus && ListView.isCurrentItem
                    width: reviewList.width - reviewList.bar.width
                    transform: reviewList.rowInset
                    height: Theme.navigationHeight
                    radius: Theme.iconFaceRadius
                    color: focused ? Theme.rowSelected : "transparent"
                    Accessible.role: Accessible.ListItem
                    Accessible.name: modelData
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Theme.spaceTiny
                        anchors.rightMargin: Theme.spaceTiny
                        spacing: Theme.spaceSmall
                        Icon {
                            id: fileGlyph
                            name: Theme.fileGlyph(file.modelData)
                            layer.enabled: Theme.clipsGlyph(fileGlyph, reviewList)
                            color: file.focused && Theme.highContrast ? Theme.rowSelectedText : Theme.fileInk(name)
                        }
                        Label {
                            id: leaf
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: file.modelData.slice(file.split + 1)
                            textFormat: Text.PlainText
                            // Keep Latin names next to the glyph in mirrored layouts.
                            horizontalAlignment: Text.AlignLeft
                            elide: Text.ElideMiddle
                            color: file.focused ? Theme.rowSelectedText : Theme.text
                        }
                        Label {
                            id: folder
                            visible: file.split > 0
                            Layout.minimumWidth: 0
                            Layout.maximumWidth: file.width / 2
                            text: file.split > 0 ? file.modelData.slice(0, file.split) : ""
                            textFormat: Text.PlainText
                            font.pointSize: Theme.smallPointSize
                            elide: Text.ElideMiddle
                            color: file.focused && Theme.highContrast ? Theme.rowSelectedText : Theme.secondary
                        }
                    }
                    HoverHandler { id: pathHover }
                    ThemedToolTip {
                        visible: (pathHover.hovered || file.focused) && (leaf.truncated || folder.truncated)
                        text: file.modelData
                        pathLeaf: leaf.text
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                ActionButton {
                    objectName: "discardEdits"
                    text: confirm.reload ? qsTr("Reload from disk") : qsTr("Discard")
                    compactFace: true
                    Layout.maximumWidth: confirm.availableWidth * 0.37
                    onClicked: {
                        confirm.close()
                        if (confirm.reload) workspace.reloadNow(confirm.page)
                        else if (confirm.page) workspace.removeTab(confirm.page)
                        else workspace.finish(confirm.action === "quit")
                    }
                }
                Item { Layout.fillWidth: true }
                ActionButton {
                    objectName: "cancelEdits"
                    text: qsTranslate("PathDialog", "Cancel")
                    compactFace: true
                    onClicked: confirm.close()
                }
                ActionButton {
                    objectName: "saveEdits"
                    visible: !confirm.reload
                    text: confirm.page ? qsTranslate("PathDialog", "Save") : qsTr("Save all")
                    compactFace: true
                    primary: true
                    onClicked: {
                        confirm.close()
                        if (confirm.page) {
                            if (workspace.save(confirm.page)) workspace.removeTab(confirm.page)
                        } else {
                            for (const tab of workspace.tabs)
                                if (tab.dirty && !workspace.saveTab(tab)) return
                            workspace.finish(confirm.action === "quit")
                        }
                    }
                }
            }
        }
    }
}
