pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A branch opens a commit, then a file. The current path goes straight
// to a read-only patch, optionally from a second, pinned revision.
SheetDialog {
    id: sheet
    required property ProjectGit repo
    property string activePath
    property bool fileOnly: false
    property string applied: ""
    readonly property bool filtering: !!applied || !!query.text
    readonly property bool pending: query.text !== applied
    readonly property bool choosing: field.popup.visible || query.inputMethodComposing
    readonly property string scope: fileOnly ? activePath : ""
    readonly property bool inScope: repo.historyPath === scope
    readonly property string baseId: inScope ? repo.comparisonBase : ""
    // A single hit may have a partner on another page or under a different query.
    readonly property bool canCompare: fileOnly && inScope && (!!baseId || repo.historyPage > 0
        || repo.moreHistory || repo.history.length > (applied ? 0 : 1))
    readonly property bool stacked: !fileOnly && availableWidth < Theme.baseMetrics.height * 32
    // The sheet is brighter than the chat. Keep the cursor stronger than
    // a hovered neighbour on the surface these rows actually sit on.
    readonly property color selectedPaper: Theme.selectionOn(Theme.background)
    property bool keyboardHints: false
    MarkdownDocument { id: clipboard }
    objectName: "gitHistoryDialog"
    parent: Overlay.overlay
    focus: true
    modal: true
    closePolicy: filtering || choosing ? Popup.NoAutoClose : Popup.CloseOnEscape
    implicitWidth: fileOnly ? 664 : 840
    width: Math.min(implicitWidth, parent.width - 48)
    // Size once from the unfiltered first page. A single match (or none)
    // must not move the search box underneath the pointer.
    property int pageRows: 7
    implicitHeight: {
        const line = Math.ceil(Theme.baseMetrics.height)
        const search = bar.implicitHeight + Theme.spaceSmall
        if (fileOnly && pageRows < 2)
            return search + 2 * Theme.dialogPadding + 5 * Theme.rowHeight + 3 * line
        // Reserve complete subject/author pairs in both lists. File history
        // also has a fixed command row below the last revision.
        const rows = Math.max(3, pageRows)
        const pitch = 2 * (line + Theme.spaceTiny + Theme.spaceSmall)
        const controls = (fileOnly ? 2 : 1) * (Theme.rowHeight + Theme.spaceSmall)
        const column = header.implicitHeight + topPadding + bottomPadding + controls + rows * pitch
        if (fileOnly) return search + column
        const fullPage = stacked || pageRows > 6
        return search + Math.max(column, fullPage ? 552 : 394, 2 * Theme.dialogPadding + 6 * (Theme.rowHeight + line))
    }
    height: Math.min(implicitHeight, parent.height - 48)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetBar {
        glyph: "clock"
        text: sheet.fileOnly ? qsTr("File history") : qsTr("Commit history")
        closeName: "closeGitHistory"
        onDismissed: sheet.close()
    }

    function begin(path, scoped, resume) {
        // Going back from a file comparison must preserve its page,
        // viewport and pinned base. A fresh visit starts independently.
        if (resume && fileOnly && path === scope && repo.historyPath === scope
            && repo.history.some(commit => commit.id === repo.diffCommit)) {
            open()
            log.forceActiveFocus(Qt.ShortcutFocusReason)
            return
        }
        applied = ""
        query.clear()
        field.currentIndex = 0
        pageRows = 7
        activePath = path
        fileOnly = scoped
        repo.pinRevision("")
        open()
        load(0)
    }
    function load(page) {
        log.forceActiveFocus(Qt.ShortcutFocusReason)
        repo.logPage(page, scope, applied, field.currentIndex === 1)
    }
    function submit() {
        if (repo.busy || query.inputMethodComposing) return
        applied = query.text
        load(0)
    }
    Shortcut {
        enabled: sheet.opened && !sheet.choosing && !sheet.repo.busy
        sequence: "Ctrl+F"
        onActivated: {
            query.forceActiveFocus(Qt.ShortcutFocusReason)
            query.selectAll()
        }
    }
    Shortcut {
        enabled: sheet.opened && !sheet.choosing && sheet.filtering && !sheet.repo.busy
        sequence: "Escape"
        onActivated: {
            query.clear()
            if (sheet.applied) sheet.submit()
            else log.forceActiveFocus(Qt.ShortcutFocusReason)
        }
    }
    function pin(id) {
        repo.pinRevision(id === baseId ? "" : id)
        log.forceActiveFocus(Qt.ShortcutFocusReason)
    }
    Connections {
        target: sheet.repo
        enabled: sheet.visible
        function onDiffReady() {
            if (sheet.repo.diffCommit) sheet.close()
        }
        function onHistoryChanged() {
            if (sheet.inScope && !sheet.repo.historyPage && !sheet.applied && !sheet.repo.problem)
                sheet.pageRows = Math.min(7, sheet.repo.history.length)
        }
        function onStatusChanged() { copied.stop() }
    }
    component Caption: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: Text.PlainText
        // English filenames and subjects must stay beside the leading icon
        // even when the surrounding sheet is mirrored.
        horizontalAlignment: Text.AlignLeft
        elide: Text.ElideMiddle
        color: Theme.secondary
        font.pointSize: Theme.smallPointSize
    }
    component RowHint: ThemedToolTip {
        required property ScrollList list
        required property bool clipped
        required property bool current
        // One disclosure at a time. Never cover the target or follow a
        // cached delegate once it has scrolled out of the viewport.
        readonly property real rowTop: parent.y - list.contentY
        y: rowTop + parent.height + height + Theme.spaceTiny <= list.height || rowTop < height + Theme.spaceTiny
           ? parent.height + Theme.spaceTiny : -height - Theme.spaceTiny
        visible: clipped && !sheet.repo.busy && !list.scrolling && !parent.down
                 && (sheet.keyboardHints ? current : parent.hovered)
                 && rowTop + parent.height > 0 && rowTop < list.height
    }
    Timer { id: copied; interval: 1500; property string commitId }
    function copyId(id) {
        clipboard.copyText(id)
        copied.commitId = id
        copied.restart()
    }
    component CopyHash: ActionButton {
        required property string hash
        readonly property bool done: copied.running && copied.commitId === hash
        glyph: done ? "check" : "copy"
        glyphColor: done ? Theme.resultInk : Theme.secondary
        hint: done ? qsTranslate("ChatTranscript", "Copied") : qsTr("Copy commit ID")
        enabled: !!hash && !sheet.repo.busy
        onClicked: sheet.copyId(hash)
    }
    contentItem: ColumnLayout {
        spacing: Theme.spaceSmall
        // The query and its scope form one control. Git runs on submission,
        // not on each keystroke. Clearing restores the complete timeline.
        InputSurface {
            id: bar
            Layout.fillWidth: true
            implicitHeight: Theme.controlHeight
            focused: query.activeFocus
            hovered: query.hovered
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.spaceTiny
                anchors.rightMargin: Theme.spaceTiny
                spacing: Theme.spaceTiny
                enabled: !sheet.repo.busy
                QueryField {
                    id: query
                    objectName: "gitHistoryQuery"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    inset: Theme.spaceSmall
                    background: null
                    placeholderText: field.currentIndex === 1 ? qsTr("Search authors") : qsTr("Search commit messages")
                    onAccepted: sheet.submit()
                    onResetClicked: if (sheet.applied) sheet.submit()
                    Keys.onDownPressed: event => {
                        if (inputMethodComposing) event.accepted = false
                        else if (sheet.pending) sheet.submit()
                        else log.forceActiveFocus(Qt.TabFocusReason)
                    }
                }
                ActionButton {
                    objectName: "gitHistorySubmit"
                    glyph: "enter"
                    visible: sheet.pending && !query.inputMethodComposing
                    hint: query.placeholderText
                    onClicked: sheet.submit()
                }
                Rectangle {
                    implicitWidth: 1
                    implicitHeight: Theme.iconSize
                    color: Theme.highContrast ? Theme.border : Theme.inputLine
                }
                ChoiceField {
                    id: field
                    objectName: "gitHistoryField"
                    quiet: true
                    model: [qsTr("Message"), qsTr("Author")]
                    Accessible.name: qsTr("Search by")
                    font.pointSize: Theme.smallPointSize
                    Layout.preferredWidth: Math.min(fittingWidth, bar.width / 3)
                    popup.width: Math.max(width + Theme.iconSize, fittingWidth + Theme.spaceLarge)
                    popup.x: mirrored ? 0 : width - popup.width
                    onActivated: {
                        if (query.length || sheet.applied) sheet.submit()
                        else query.forceActiveFocus(Qt.ShortcutFocusReason)
                    }
                }
            }
        }
        GridLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            HoverHandler {
                onPointChanged: sheet.keyboardHints = false
            }
            columns: sheet.stacked ? 1 : 3
            columnSpacing: Theme.spaceMedium
            rowSpacing: Theme.spaceSmall
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 5
                Layout.preferredHeight: 1
                spacing: Theme.spaceTiny
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.rowHeight
                    spacing: Theme.spaceSmall
                    Icon {
                        name: sheet.fileOnly ? Theme.fileGlyph(sheet.activePath) : "git"
                        color: sheet.fileOnly ? Theme.fileInk(name) : Theme.resultInk
                    }
                    Caption {
                        id: scopeName
                        text: sheet.fileOnly ? sheet.activePath : sheet.repo.branch
                        color: Theme.text
                        font.pointSize: Theme.basePointSize
                        font.weight: Font.Medium
                        HoverHandler { id: pathHover }
                        ThemedToolTip { visible: pathHover.hovered && scopeName.truncated; text: scopeName.text }
                    }
                    ActionButton {
                        objectName: "gitHistoryScope"
                        visible: !!sheet.activePath
                        enabled: !sheet.repo.busy
                        glyph: sheet.fileOnly ? "git" : sheet.activePath ? Theme.fileGlyph(sheet.activePath) : "file"
                        glyphColor: sheet.fileOnly ? Theme.resultInk : Theme.fileInk(glyph)
                        hint: text + " · " + (sheet.fileOnly ? sheet.repo.branch : sheet.activePath)
                        text: sheet.fileOnly ? qsTr("Commit history") : qsTr("File history")
                        Layout.maximumWidth: parent.width * 0.44
                        font.pointSize: Theme.smallPointSize
                        onClicked: {
                            sheet.pageRows = 7
                            sheet.fileOnly = !sheet.fileOnly
                            sheet.submit()
                        }
                    }
                    RowLayout {
                        visible: sheet.inScope && (sheet.repo.historyPage > 0 || sheet.repo.moreHistory)
                        enabled: !sheet.pending
                        spacing: Theme.spaceTiny
                        ActionButton {
                            objectName: "gitNewer"
                            hint: qsTr("Newer commits")
                            glyph: "back"
                            enabled: !sheet.repo.busy && sheet.repo.historyPage > 0
                            onClicked: sheet.load(sheet.repo.historyPage - 1)
                        }
                        Label {
                            textFormat: Text.PlainText
                            text: sheet.repo.historyPage + 1
                            color: Theme.secondary
                            font.pointSize: Theme.smallPointSize
                        }
                        ActionButton {
                            objectName: "gitOlder"
                            hint: qsTr("Older commits")
                            glyph: "forward"
                            enabled: !sheet.repo.busy && sheet.repo.moreHistory
                            onClicked: sheet.load(sheet.repo.historyPage + 1)
                        }
                    }
                }
                ScrollList {
                    id: log
                    objectName: "gitCommits"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    // Arrows move the cursor; only activation reads a commit.
                    // Keep the cursor in view even when keys repeat at large type.
                    activeFocusOnTab: true
                    highlightMoveDuration: 0
                    onCurrentIndexChanged: stopWheel()
                    spacing: Theme.spaceTiny
                    model: sheet.inScope ? sheet.repo.history : []
                    onModelChanged: {
                        currentIndex = count ? 0 : -1
                        positionViewAtBeginning()
                    }
                    Keys.onPressed: sheet.keyboardHints = true
                    Keys.onReturnPressed: if (currentItem) currentItem.click()
                    Keys.onEnterPressed: if (currentItem) currentItem.click()
                    PaneHint {
                        visible: !sheet.repo.busy && !sheet.repo.problem && !log.count
                        anchors.centerIn: parent
                        width: parent.width
                        glyph: sheet.applied ? "search" : "clock"
                        text: sheet.applied ? qsTr("No matching commits.") : qsTr("No commits for this path.")
                    }
                    delegate: ItemDelegate {
                        id: revision
                        required property var modelData
                        required property int index
                        readonly property bool pinned: sheet.baseId === modelData.id
                        readonly property bool chosen: sheet.fileOnly ? pinned : sheet.repo.selectedCommit === modelData.id
                        readonly property color detailInk: highlighted && Theme.highContrast ? Theme.rowSelectedText : Theme.secondary
                        // Inspected commits and file revisions already have a
                        // copy button. Only a cursor elsewhere needs a receipt.
                        readonly property bool copiedId: !sheet.fileOnly && !chosen && copied.running && copied.commitId === modelData.id
                        readonly property bool current: log.activeFocus && ListView.isCurrentItem
                        // Arrows browse without changing the file pane. The
                        // cursor gets the row fill; the inspected ID stays
                        // marked until Enter or a click selects another one.
                        highlighted: current || (!sheet.fileOnly && chosen && !log.activeFocus)
                        readonly property string stamp: Qt.formatDateTime(new Date(Number(modelData.time) * 1000), "yyyy-MM-dd hh:mm")
                        objectName: "gitCommit:" + modelData.id
                        width: log.width - log.bar.width
                        transform: log.rowInset
                        height: implicitContentHeight + 2 * Theme.spaceSmall
                        focusPolicy: Qt.NoFocus
                        padding: Theme.spaceSmall
                        Accessible.name: modelData.subject + " · " + modelData.author + " · " + stamp
                        Accessible.selected: chosen
                        // ItemDelegate would turn Space into a click before
                        // ListView sees it. Pin at the focused row instead.
                        Keys.onPressed: event => {
                            if (sheet.fileOnly && event.key === Qt.Key_Space && event.modifiers === Qt.NoModifier) {
                                event.accepted = true
                                if (!event.isAutoRepeat && sheet.canCompare) sheet.pin(modelData.id)
                            } else if (event.matches(StandardKey.Copy)) {
                                event.accepted = true
                                if (!event.isAutoRepeat && !sheet.repo.busy) sheet.copyId(modelData.id)
                            }
                        }
                        hoverEnabled: true
                        onClicked: {
                            log.forceActiveFocus(Qt.MouseFocusReason)
                            log.currentIndex = index
                            if (!sheet.repo.busy && !chosen) sheet.repo.inspectCommit(modelData.id)
                        }
                        background: Rectangle {
                            radius: Theme.toolRadius
                            color: revision.highlighted ? sheet.selectedPaper
                                 : revision.hovered ? Theme.hover : "transparent"
                            border.width: Theme.highContrast && (revision.highlighted || revision.hovered) ? 1 : 0
                            border.color: revision.highlighted ? Theme.focusBorder : Theme.toolHoverBorder
                        }
                        contentItem: RowLayout {
                            spacing: Theme.spaceSmall
                            Icon {
                                objectName: "gitRevisionMark"
                                name: revision.pinned ? "diff" : "commit"
                                color: revision.pinned && !Theme.highContrast ? Theme.activityInk : revision.detailInk
                                layer.enabled: Theme.clipsGlyph(revision, log) && GraphicsInfo.api === GraphicsInfo.Software
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: Theme.spaceTiny
                                Caption {
                                    id: subject
                                    text: revision.modelData.subject || revision.modelData.id
                                    elide: Text.ElideRight
                                    color: revision.highlighted ? Theme.pickerTitle : Theme.text
                                    font.pointSize: Theme.basePointSize
                                    font.weight: revision.highlighted ? Font.Medium : Font.Normal
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Theme.spaceSmall
                                    Caption {
                                        id: author
                                        text: revision.modelData.author
                                        color: revision.detailInk
                                        elide: Text.ElideRight
                                    }
                                    Caption {
                                        id: date
                                        Layout.fillWidth: false
                                        text: revision.stamp
                                        color: revision.detailInk
                                    }
                                }
                            }
                            Icon {
                                // Reserve the slot so key repeat never re-elides a subject.
                                visible: !sheet.fileOnly
                                opacity: revision.chosen || revision.current || revision.copiedId ? 1 : 0
                                name: revision.chosen ? "check" : revision.copiedId ? "copy" : "enter"
                                color: (revision.chosen || revision.copiedId) && !Theme.highContrast
                                     ? Theme.resultInk : revision.detailInk
                                layer.enabled: Theme.clipsGlyph(revision, log) && GraphicsInfo.api === GraphicsInfo.Software
                            }
                            RowLayout {
                                visible: sheet.fileOnly
                                spacing: 0
                                CopyHash {
                                    objectName: "gitCopy:" + hash
                                    hash: revision.modelData.id
                                    glyphColor: done && !Theme.highContrast ? Theme.resultInk : revision.detailInk
                                    text: log.width >= Theme.baseMetrics.height * 23 ? hash.slice(0, 8) : ""
                                    font.family: "JetBrains Mono NL"
                                    font.pointSize: Theme.smallPointSize
                                    clipGlyph: Theme.clipsGlyph(revision, log)
                                    focusPolicy: Qt.NoFocus
                                }
                                ActionButton {
                                    visible: sheet.canCompare
                                    groupedTool: true
                                    glyphColor: revision.pinned && !Theme.highContrast ? Theme.activityInk : revision.detailInk
                                    objectName: "gitPin:" + revision.modelData.id
                                    checked: revision.pinned
                                    glyph: "pin"
                                    focusPolicy: Qt.NoFocus
                                    enabled: !sheet.repo.busy
                                    hint: checked ? qsTr("Clear comparison base") : qsTr("Set as comparison base")
                                    clipGlyph: Theme.clipsGlyph(revision, log)
                                    onClicked: {
                                        log.currentIndex = revision.index
                                        sheet.pin(revision.modelData.id)
                                    }
                                }
                            }
                        }
                        RowHint {
                            list: log
                            clipped: subject.truncated || author.truncated || date.truncated
                            current: revision.current
                            text: revision.Accessible.name
                        }
                    }
                }
            }
            Rectangle {
                visible: !sheet.fileOnly
                Layout.fillWidth: sheet.stacked
                Layout.fillHeight: !sheet.stacked
                implicitWidth: 1
                implicitHeight: 1
                color: Theme.sectionLine
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: !sheet.fileOnly
                Layout.preferredWidth: 4
                Layout.preferredHeight: 1
                spacing: Theme.spaceTiny
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spaceTiny
                    Caption {
                        text: qsTr("Changed files")
                        font.weight: Font.Medium
                        font.pointSize: Theme.basePointSize
                        color: Theme.text
                    }
                    Label {
                        textFormat: Text.PlainText
                        text: sheet.repo.selectedCommit.slice(0, 8)
                        font.family: "JetBrains Mono NL"
                        font.pointSize: Theme.smallPointSize
                        color: Theme.secondary
                    }
                    CopyHash {
                        objectName: "gitCopyCommit"
                        hash: sheet.repo.selectedCommit
                    }
                }
                PickerList {
                    id: files
                    objectName: "gitCommitFiles"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    activeFocusOnTab: count > 0
                    rowHeight: Theme.navigationHeight
                    model: sheet.inScope ? sheet.repo.commitFiles : []
                    onCurrentIndexChanged: stopWheel()
                    onActiveFocusChanged: if (activeFocus) sheet.keyboardHints = true
                    Keys.onPressed: sheet.keyboardHints = true
                    Keys.onReturnPressed: if (currentItem?.enabled) currentItem.click()
                    Keys.onEnterPressed: if (currentItem?.enabled) currentItem.click()
                    delegate: GitPathButton {
                        id: file
                        required property var modelData
                        objectName: "gitHistoryFile:" + modelData.path
                        width: files.width - files.bar.width
                        transform: files.rowInset
                        height: Math.max(files.rowHeight, implicitContentHeight + topPadding + bottomPadding)
                        entry: modelData
                        stacked: !fitsInline
                        clipGlyph: Theme.clipsGlyph(this, files)
                        focusPolicy: Qt.ClickFocus
                        enabled: modelData.available && !sheet.repo.busy
                        hoverEnabled: enabled
                        checked: files.activeFocus && ListView.isCurrentItem
                        Accessible.selected: checked
                        Accessible.name: actionHint
                        hint: pathClipped ? "" : actionHint
                        onClicked: sheet.repo.showCommitFile(modelData.path)
                        // Include the status in the same hit area as the name.
                        readonly property real trailing: status.implicitWidth + 2 * Theme.spaceSmall
                        leftPadding: mirrored ? trailing : Theme.spaceSmall
                        rightPadding: mirrored ? Theme.spaceSmall : trailing
                        Label {
                            id: status
                            anchors.right: parent.right
                            anchors.rightMargin: Theme.spaceSmall
                            anchors.verticalCenter: parent.verticalCenter
                            text: file.modelData.status
                            textFormat: Text.PlainText
                            color: !file.modelData.available ? Theme.quiet
                                 : file.checked && Theme.highContrast ? Theme.rowSelectedText
                                 : text === "D" ? Theme.error : text === "M" ? Theme.attention : Theme.resultInk
                            font.family: "JetBrains Mono NL"
                            font.pointSize: Theme.smallPointSize
                        }
                        background: Rectangle {
                            radius: Theme.toolRadius
                            color: file.checked ? sheet.selectedPaper : file.hovered ? Theme.hover : "transparent"
                            border.width: Theme.highContrast && (file.checked || file.hovered) ? 1 : 0
                            border.color: file.checked ? Theme.focusBorder : Theme.toolHoverBorder
                        }
                        RowHint {
                            objectName: "filePathHint"
                            list: files
                            clipped: file.pathClipped
                            current: file.checked
                            text: file.text
                            pathLeaf: file.text.slice(file.split + 1)
                        }
                    }
                    PaneHint {
                        visible: !sheet.repo.busy && !sheet.repo.problem && !files.count && !!sheet.repo.selectedCommit
                        anchors.centerIn: parent
                        width: parent.width
                        glyph: "commit"
                        text: qsTranslate("GitPanel", "No text changes.")
                    }
                }
            }
        }
        RowLayout {
            visible: sheet.canCompare || sheet.repo.busy || !!sheet.repo.problem
            Layout.minimumHeight: Theme.rowHeight
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            Icon {
                visible: !sheet.repo.busy && !sheet.repo.problem
                name: sheet.baseId ? "diff" : "keyboard"
                color: sheet.baseId ? Theme.activityInk : Theme.secondary
            }
            Caption {
                text: sheet.repo.busy ? qsTranslate("PathDialog", "Loading…") : sheet.repo.problem
                    || (sheet.baseId ? qsTr("Compare from %1 · Select another revision").arg(sheet.baseId.slice(0, 8))
                                     : qsTr("Space: set comparison base · Enter: view diff"))
                color: sheet.repo.problem && !sheet.repo.busy ? Theme.error : Theme.secondary
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }
            ActionButton {
                visible: !sheet.repo.busy && !!sheet.repo.problem
                objectName: "retryGitHistory"
                hint: qsTranslate("PathDialog", "Refresh")
                glyph: "refresh"
                onClicked: sheet.load(0)
            }
            ActionButton {
                visible: !!sheet.baseId
                enabled: !sheet.repo.busy
                objectName: "gitUnpin"
                hint: qsTr("Clear comparison base")
                glyph: "close_small"
                onClicked: sheet.pin("")
            }
        }
    }
}
