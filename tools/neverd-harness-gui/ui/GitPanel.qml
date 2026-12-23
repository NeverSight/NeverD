pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// No process runs as a side effect of reading a project. Opt in each time
// this editor workspace opens, before asking Git for even the first status.
ColumnLayout {
    id: panel
    required property string root
    required property var objects
    required property var dirtyPaths
    required property bool viewingDiff
    property string activeFile
    readonly property alias git: repo
    readonly property bool canBrowse: hasTree && !!repo.head && !repo.busy
    // Index the existing trusted status snapshot once. Expanding folders
    // and scrolling through visible names must not start more Git processes.
    readonly property var treeStatus: {
        if (!hasTree) return null
        const prefix = root.endsWith("/") ? root : root + "/"
        const rows = new Map()
        for (const entry of repo.staged)
            if (entry.available) rows.set(prefix + entry.path, { path: entry.path, staged: true, canOpen: entry.canOpen })
        for (const entry of repo.changes) {
            if (!entry.available) continue
            const key = prefix + entry.path
            rows.set(key, { path: entry.path, staged: rows.has(key), status: entry.status, canOpen: entry.canOpen })
        }
        return rows
    }
    readonly property bool confirming: setup.confirming || review.visible || historyDialog.visible || remoteDialog.visible
    readonly property bool hasTree: trusted && !!repo.branch
    property bool trusted: false
    property string notice: ""
    property bool filtering: false
    readonly property string pattern: filtering ? query.text.trim().toLowerCase() : ""
    function matching(part) {
        return pattern ? part.filter(item => item.path.toLowerCase().includes(pattern)) : part
    }
    readonly property var diffFiles: {
        if (!viewingDiff || !hasTree) return []
        // A pinned file comparison has no sibling patches. A later visit
        // to the log may have selected an entirely different commit.
        if (repo.diffCommit) {
            if (repo.diffBase || repo.selectedCommit !== repo.diffCommit) return []
            return repo.commitFiles.filter(item => item.available)
        }
        return matching(repo.diffStaged ? repo.staged : repo.changes).filter(item => item.available)
    }
    signal returnFocus()
    function focusEntry() {
        if (setup.visible) setup.focusEntry()
        else if (filtering) query.forceActiveFocus(Qt.ShortcutFocusReason)
        else if (hasTree) filterButton.forceActiveFocus(Qt.ShortcutFocusReason)
        else refreshButton.forceActiveFocus(Qt.ShortcutFocusReason)
    }
    function showFilter() {
        filtering = true
        query.forceActiveFocus(Qt.ShortcutFocusReason)
        query.selectAll()
    }
    function closeFilter() {
        filtering = false
        query.clear()
        filterButton.forceActiveFocus(Qt.ShortcutFocusReason)
        returnFocus()
    }
    onFilteringChanged: if (!filtering) query.target = null
    onVisibleChanged: if (!visible && filtering) {
        filtering = false
        query.clear()
    }
    component FileStatus: Label {
        required property var entry
        text: entry.status || ""
        textFormat: Text.PlainText
        color: !entry.available ? Theme.quiet : text === "D" ? Theme.error
             : text === "M" ? Theme.attention : Theme.resultInk
        font.family: "JetBrains Mono NL"
        font.pointSize: Theme.smallPointSize
    }
    signal editFile(string path)
    signal showDiff(string path, string text)
    signal changed()
    spacing: Theme.spaceSmall

    function history(path = "", resume = false) {
        if (canBrowse) historyDialog.begin(path || activeFile, !!path, resume)
    }
    function refresh() {
        if (trusted && !repo.busy) repo.refresh()
    }
    function compare(row) {
        if (!repo.busy && row.available) repo.showDiff(row.path, row.staged)
    }
    function stage(row) {
        if (!repo.busy && row.available && (row.staged || !dirtyPaths.includes(row.path)))
            repo.stage(row.path, !row.staged)
    }
    ProjectGit {
        id: repo
        objects: panel.objects
        onDiffReady: panel.showDiff(diffPath, displayPatch() || qsTr("No text changes."))
        onBusyChanged: if (busy) panel.notice = ""
        onCommitted: {
            message.clear()
            details.text = ""
            panel.notice = qsTr("Committed locally.")
        }
        onPushed: panel.notice = qsTr("Pushed to remote.")
        onStatusChanged: {
            if (!branch) panel.filtering = false
            panel.changed()
            // Do not take focus back if the user returned to the editor
            // during the initial status check.
            if (panel.activeFocus) Qt.callLater(() => {
                if (panel.activeFocus) panel.focusEntry()
            })
        }
    }
    GitHistoryDialog { id: historyDialog; repo: panel.git }
    GitRemoteDialog { id: remoteDialog; repo: panel.git }
    // Never shrink the branch to an invisible label just to fit four
    // actions. Give the commands a second row when the rail is narrow.
    GridLayout {
        Layout.fillWidth: true
        columns: panel.width >= gitActions.implicitWidth + Theme.baseMetrics.height * 5 ? 2 : 1
        columnSpacing: Theme.spaceTiny
        rowSpacing: 0
        RowLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.minimumHeight: Theme.rowHeight
            spacing: Theme.spaceTiny
            // During setup the path below already identifies the folder.
            // Align its title with the path instead of repeating Files.
            Layout.leftMargin: panel.hasTree ? 0 : Theme.spaceSmall
            Icon {
                visible: panel.hasTree
                name: "git"
                color: Theme.resultInk
            }
            Label {
                id: branchName
                objectName: "gitBranchName"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                horizontalAlignment: Text.AlignLeft
                text: repo.busy ? qsTranslate("PathDialog", "Loading…")
                                : repo.branch || panel.root.split("/").pop() || panel.root
                textFormat: Text.PlainText
                font.weight: Font.Medium
                elide: Text.ElideMiddle
                color: Theme.text
                HoverHandler { id: branchHover }
                ThemedToolTip { visible: branchHover.hovered && branchName.truncated; text: branchName.text }
            }
        }
        RowLayout {
            id: gitActions
            spacing: 0
            ActionButton {
                groupedTool: true
                objectName: "gitHistory"
                visible: panel.hasTree
                glyph: "clock"
                hint: qsTranslate("GitHistoryDialog", "Commit history")
                enabled: panel.canBrowse
                onClicked: panel.history()
            }
            ActionButton {
                groupedTool: true
                objectName: "gitRemote"
                visible: panel.hasTree
                glyph: "repo_push"
                glyphColor: Theme.chrome("IconFile")
                hint: qsTr("Fetch or push…")
                enabled: !repo.busy
                onClicked: remoteDialog.begin()
            }
            ActionButton {
                groupedTool: true
                id: filterButton
                visible: panel.hasTree
                objectName: "gitFilterButton"
                glyph: "filter"
                hint: qsTr("Filter by path")
                checked: panel.filtering
                onClicked: panel.filtering ? panel.closeFilter() : panel.showFilter()
            }
            ActionButton {
                groupedTool: true
                id: refreshButton
                objectName: "refreshGit"
                visible: panel.trusted
                glyph: "refresh"
                hint: qsTranslate("PathDialog", "Refresh")
                enabled: !repo.busy
                onClicked: panel.refresh()
            }
        }
    }
    GitSetup {
        id: setup
        visible: !panel.trusted || repo.canInitialize
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumWidth: 0
        Layout.minimumHeight: 0
        root: repo.directory || panel.root
        git: panel.git
        trusted: panel.trusted
        onTrustRequested: {
            panel.forceActiveFocus()
            panel.trusted = true
            repo.trust(panel.root)
        }
    }
    RowLayout {
        visible: panel.hasTree && !!repo.upstream
        Layout.fillWidth: true
        spacing: Theme.spaceSmall
        Label {
            text: repo.upstream
            objectName: "gitUpstream"
            textFormat: Text.PlainText
            font.pointSize: Theme.smallPointSize
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            elide: Text.ElideMiddle
            color: Theme.secondary
            HoverHandler { id: upstreamHover }
            ThemedToolTip { visible: upstreamHover.hovered && parent.truncated; text: parent.text }
        }
        Label {
            textFormat: Text.PlainText
            text: "↑ " + repo.ahead + "   ↓ " + repo.behind
            Accessible.name: qsTr("%1 ahead, %2 behind").arg(repo.ahead).arg(repo.behind)
            color: repo.behind ? Theme.attention : Theme.secondary
            font.pointSize: Theme.smallPointSize
            HoverHandler { id: countsHover }
            ThemedToolTip { visible: countsHover.hovered; text: parent.Accessible.name }
        }
    }
    Field {
        id: message
        objectName: "commitMessage"
        visible: panel.hasTree
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        enabled: !repo.busy
        placeholderText: qsTr("Commit message")
        Accessible.name: placeholderText
        onTextEdited: panel.notice = ""
        onAccepted: if (reviewCommit.enabled) review.open()
    }
    ActionButton {
        id: reviewCommit
        objectName: "reviewCommit"
        visible: message.visible
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        text: qsTr("Review staged (%1)").arg(repo.staged.length)
        compactFace: true
        // The rail opens a review. Reserve the primary face for the
        // actual commit in that sheet, not for opening it.
        enabled: !repo.busy && repo.canCommit
        onClicked: review.open()
    }
    Label {
        visible: panel.trusted && !setup.visible && !!text && !repo.busy
        objectName: "gitStatusNote"
        Layout.fillWidth: true
        font.pointSize: Theme.smallPointSize
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        maximumLineCount: 4
        elide: Text.ElideRight
        text: repo.problem || (repo.staged.length && !repo.canCommit ? qsTr("Protected files are staged. Review them outside Harness.")
              : panel.dirtyPaths.length ? qsTr("Git shows saved files only.")
              : panel.hasTree && !repo.head && !repo.staged.length && repo.changes.length
                ? qsTr("Use + to stage files for your first commit.")
              : panel.notice)
        color: repo.problem ? Theme.error : text === panel.notice ? Theme.resultInk : Theme.secondary
        HoverHandler { id: statusHover }
        ThemedToolTip { visible: statusHover.hovered && parent.truncated; text: parent.text }
    }
    QueryField {
        id: query
        objectName: "gitFilter"
        visible: panel.hasTree && panel.filtering
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        placeholderText: qsTr("Filter by path")
        // The filter owns focus. Keep the proposed path AND side through
        // a refresh, never silently target its neighbour if it disappears.
        readonly property var rows: panel.filtering ? changes.model.filter(row => row.available) : []
        property var target: null
        property int position: -1
        readonly property var choice: rows[position]
        Accessible.description: choice ? (choice.staged ? qsTr("Staged") : qsTr("Changes")) + " · " + choice.path : ""
        onRowsChanged: {
            if (target && target.pattern !== panel.pattern) target = null
            position = target ? rows.findIndex(row => row.path === target.path && row.staged === target.staged)
                              : rows.length ? 0 : -1
        }
        onAccepted: if (choice) panel.compare(choice)
        Keys.onPressed: event => {
            if (inputMethodComposing) return
            const modifiers = event.modifiers & ~Qt.KeypadModifier
            if (modifiers === Qt.ShiftModifier && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                event.accepted = true
                if (!repo.busy && choice?.canOpen) panel.editFile(choice.path)
            } else if (!modifiers) {
                const next = changes.nextIndex(event.key, position, rows.length)
                if (next === undefined) return
                event.accepted = true
                if (next < 0) return
                position = next
                target = {path: choice.path, staged: choice.staged, pattern: panel.pattern}
            }
        }
    }
    Item { visible: !panel.hasTree && !setup.visible; Layout.fillHeight: true }
    PickerList {
        id: changes
        // Stack the parent below the name before both turn into ellipses.
        readonly property bool stacked: width - bar.width < 2 * Theme.navigationHeight + 12 * Theme.baseMetrics.height
        rowHeight: Theme.navigationHeight + (stacked ? Math.ceil(Theme.baseMetrics.height) : 0)
        // A new diff can move the selection even when Git status is
        // unchanged. Reveal that row once; let the wheel browse freely.
        readonly property int selectedIndex: query.activeFocus ? (query.choice?.index ?? -1)
            : panel.viewingDiff && !repo.diffCommit
                ? model.findIndex(row => row.path === repo.diffPath && row.staged === repo.diffStaged) : -1
        function reveal() {
            if (!visible || selectedIndex < 0) return
            stopWheel()
            // In the two-line layout, distant rows only have estimated
            // heights. Materialize the destination before fitting its edges.
            if (stacked && !itemAtIndex(selectedIndex))
                positionViewAtIndex(selectedIndex, ListView.Center)
            positionViewAtIndex(selectedIndex, ListView.Contain)
            if (selectedIndex > 0 && model[selectedIndex - 1].header && height >= rowHeight + Theme.navigationHeight)
                positionViewAtIndex(selectedIndex - 1, ListView.Contain)
        }
        onSelectedIndexChanged: Qt.callLater(reveal)
        onVisibleChanged: if (visible) Qt.callLater(reveal)
        onModelChanged: if (visible) Qt.callLater(reveal)
        // The filter takes a row on the next layout pass, sometimes
        // after the first key has already moved to the bottom.
        onHeightChanged: if (visible) Qt.callLater(reveal)
        onRowHeightChanged: if (visible) Qt.callLater(reveal)
        objectName: "gitEntries"
        property bool hideStaged: false
        property bool hideWorking: false
        visible: panel.hasTree
        Layout.fillWidth: true
        Layout.fillHeight: true
        enabled: !repo.busy
        model: {
            if (!panel.trusted) return []
            const result = []
            for (const stage of [true, false]) {
                const part = stage ? repo.staged : repo.changes
                // Filter the list only. Commit review always receives the complete index.
                const files = panel.matching(part)
                if (!files.length) continue
                const collapsed = !panel.pattern && (stage ? hideStaged : hideWorking)
                const total = panel.pattern ? files.length + " / " + part.length : part.length
                const count = appearance.rightToLeft ? "\u2066" + total + "\u2069" : total
                result.push({header: (stage ? qsTr("Staged") : qsTr("Changes")) + "  ·  " + count,
                             staged: stage, collapsed})
                if (collapsed) continue
                for (const item of files) result.push({index: result.length, staged: stage, path: item.path, status: item.status,
                                                       available: item.available, canOpen: item.canOpen})
            }
            return result
        }
        delegate: Item {
            id: row
            required property var modelData
            width: changes.width - changes.bar.width
            transform: changes.rowInset
            height: stacked ? changes.rowHeight : Theme.navigationHeight
            readonly property bool header: !!modelData.header
            readonly property bool stacked: !header && changes.stacked && modelData.path.includes("/")
            readonly property bool active: changes.selectedIndex === modelData.index
            ActionButton {
                objectName: row.modelData.staged ? "foldStaged" : "foldChanges"
                visible: row.header && !panel.pattern
                anchors.fill: parent
                glyph: row.modelData.collapsed ? "chevron_right" : "chevron_down"
                glyphColor: Theme.quiet
                clipGlyph: Theme.clipsGlyph(this, changes)
                font.pointSize: Theme.smallPointSize
                font.weight: Font.Medium
                text: row.modelData.header || ""
                onClicked: {
                    if (row.modelData.staged) changes.hideStaged = !changes.hideStaged
                    else changes.hideWorking = !changes.hideWorking
                }
            }
            Label {
                visible: row.header && !!panel.pattern
                textFormat: Text.PlainText
                anchors.fill: parent
                leftPadding: Theme.spaceSmall
                rightPadding: Theme.spaceSmall
                verticalAlignment: Text.AlignVCenter
                text: row.modelData.header || ""
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
                elide: Text.ElideRight
            }
            Rectangle {
                anchors.fill: parent
                visible: !row.header
                color: row.active ? Theme.rowSelected : hover.hovered ? Theme.hover : "transparent"
                border.width: Theme.highContrast && row.active ? 1 : 0
                border.color: Theme.toolHoverBorder
                radius: Theme.controlRadius
                HoverHandler { id: hover }
                RowLayout {
                    anchors.fill: parent
                    spacing: row.stacked ? 0 : Theme.spaceTiny
                    readonly property int actionWidth: Math.min(Theme.navigationHeight, Theme.iconSize + 2 * Theme.spaceSmall)
                    GitPathButton {
                        id: compare
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.minimumWidth: 0
                        objectName: (row.modelData.staged ? "stagedDiff:" : "workingDiff:") + text
                        entry: row.modelData
                        stacked: row.stacked
                        selected: row.active
                        Accessible.selected: selected
                        Accessible.description: row.modelData.staged ? qsTr("Staged") : qsTr("Changes")
                        clipGlyph: Theme.clipsGlyph(compare, changes)
                        onClicked: panel.compare(row.modelData)
                    }
                    FileStatus { entry: row.modelData }
                    Item {
                        // Reserve the edit column on deletions; status letters stay aligned.
                        Layout.preferredWidth: parent.actionWidth
                        Layout.fillHeight: true
                        ActionButton {
                            anchors.fill: parent
                            visible: !!row.modelData.canOpen
                            objectName: (row.modelData.staged ? "editStaged:" : "editWorking:") + (row.modelData.path || "")
                            glyph: "edit"
                            clipGlyph: Theme.clipsGlyph(this, changes)
                            hint: qsTranslate("EditorWorkspace", "Edit file") + " · " + (row.modelData.path || "")
                            onClicked: panel.editFile(row.modelData.path)
                        }
                    }
                    ActionButton {
                        objectName: (row.modelData.staged ? "unstage:" : "stage:") + (row.modelData.path || "")
                        Layout.fillHeight: true
                        Layout.preferredWidth: parent.actionWidth
                        enabled: !!row.modelData.available && (row.modelData.staged || !panel.dirtyPaths.includes(row.modelData.path))
                        glyph: row.modelData.staged ? "remove" : "plus"
                        clipGlyph: Theme.clipsGlyph(this, changes)
                        hint: row.modelData.staged ? qsTr("Unstage file") : qsTr("Stage file")
                        onClicked: panel.stage(row.modelData)
                    }
                }
            }
        }
        PaneHint {
            anchors.centerIn: parent
            width: parent.width
            readonly property bool clean: !repo.staged.length && !repo.changes.length
            objectName: clean ? "gitClean" : "gitNoMatches"
            visible: !repo.busy && !repo.problem && changes.count === 0
            glyph: clean ? "check" : "search"
            text: clean ? qsTr("Working tree clean") : qsTranslate("WorkspaceSettings", "No matches")
        }
    }

    SheetDialog {
        id: review
        objectName: "commitReview"
        parent: Overlay.overlay
        margins: 24
        implicitWidth: Math.max(540, Math.ceil(Theme.baseMetrics.height * 26))
        width: Math.min(implicitWidth, parent.width - 2 * margins)
        height: Math.min(implicitHeight, parent.height - 2 * margins)
        onOpened: {
            stagedFiles.currentIndex = 0
            stagedFiles.positionViewAtBeginning()
            if (message.text.trim()) details.forceActiveFocus(Qt.ShortcutFocusReason)
            else subject.forceActiveFocus(Qt.ShortcutFocusReason)
        }
        modal: true
        focus: true
        padding: Theme.dialogPadding
        topPadding: Theme.spaceSmall
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        header: SheetHeading {
            glyph: "commit"
            text: qsTr("Commit to %1").arg(repo.branch)
        }
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            Field {
                id: subject
                objectName: "commitSubject"
                Layout.fillWidth: true
                text: message.text
                placeholderText: message.placeholderText
                Accessible.name: placeholderText
                onTextEdited: message.text = text
                onAccepted: details.forceActiveFocus(Qt.TabFocusReason)
            }
            // Keep this optional draft while inspecting a file or after
            // a failed commit. Only a successful local commit clears it.
            ScrollPane {
                Layout.fillWidth: true
                Layout.minimumHeight: Theme.controlHeight
                Layout.preferredHeight: Math.ceil(Theme.baseMetrics.height * 3) + 20
                background: InputSurface {
                    focused: details.activeFocus
                    hovered: details.hovered
                }
                TextArea {
                    id: details
                    objectName: "commitBody"
                    placeholderText: qsTr("Description (optional)")
                    Accessible.name: placeholderText
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.Wrap
                    color: activeFocus ? Theme.emphasis : Theme.text
                    placeholderTextColor: Theme.quiet
                    selectionColor: Theme.selection
                    selectedTextColor: Theme.selectionText
                    selectByMouse: true
                    activeFocusOnTab: true
                    Keys.onTabPressed: event => {
                        if (inputMethodComposing) event.accepted = false
                        else stagedFiles.forceActiveFocus(Qt.TabFocusReason)
                    }
                    padding: 10
                    background: null
                    ContextMenu.menu: EditMenu { editor: details }
                }
            }
            Label {
                Layout.topMargin: Theme.spaceSmall
                text: qsTr("Staged") + "  ·  " + repo.staged.length
                textFormat: Text.PlainText
                color: Theme.text
                font.weight: Font.Medium
                font.pointSize: Theme.smallPointSize
            }
            PickerList {
                id: stagedFiles
                objectName: "reviewStagedFiles"
                rowHeight: Theme.navigationHeight
                activeFocusOnTab: count > 0
                Keys.onReturnPressed: if (currentItem) currentItem.open()
                Keys.onEnterPressed: if (currentItem) currentItem.open()
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: rowHeight
                Layout.preferredHeight: Math.min(review.parent.height * 0.32, count * rowHeight)
                model: repo.staged
                delegate: RowLayout {
                    id: file
                    required property var modelData
                    width: stagedFiles.width - stagedFiles.bar.width
                    transform: stagedFiles.rowInset
                    height: stagedFiles.rowHeight
                    spacing: Theme.spaceSmall
                    function open() { if (patch.enabled) patch.click() }
                    GitPathButton {
                        id: patch
                        focusPolicy: Qt.ClickFocus
                        checked: stagedFiles.activeFocus && file.ListView.isCurrentItem
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.fillHeight: true
                        objectName: "reviewStaged:" + file.modelData.path
                        clipGlyph: Theme.clipsGlyph(this, stagedFiles)
                        entry: file.modelData
                        onClicked: {
                            review.close()
                            repo.showDiff(file.modelData.path, true)
                        }
                    }
                    FileStatus { entry: file.modelData }
                }
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTr("Only staged changes will be committed. Nothing will be pushed.")
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Item { Layout.fillWidth: true }
                ActionButton {
                    text: qsTranslate("PathDialog", "Cancel"); compactFace: true
                    onClicked: review.close()
                }
                ActionButton {
                    objectName: "commitStaged"
                    text: qsTr("Commit staged")
                    primary: true; compactFace: true
                    enabled: reviewCommit.enabled && !!message.text.trim()
                    onClicked: {
                        review.close()
                        repo.commit(message.text + (details.text.trim() ? "\n\n" + details.text : ""))
                    }
                }
            }
        }
    }
}
