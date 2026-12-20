import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Surface {
    id: panel
    // A card beside the conversation, in its ground; over a narrow window it
    // floats and takes a floating surface's outline.
    property bool floating: false
    color: Theme.navigationSurface
    border.width: floating || Theme.highContrast ? 1 : 0
    border.color: Theme.borderStrong
    radius: Theme.radius
    required property var backend
    property var views: []
    property int currentView: 0
    readonly property var activeView: views[currentView] || {kind: "files", objectId: ""}
    required property string fileSearchHint
    readonly property bool browsingFiles: activeView.kind === "files"
    readonly property string directory: backend.activeProject.directory || ""
    signal searchFilesRequested()
    signal closeRequested()
    signal newViewRequested(var origin)
    signal addObjectRequested()
    signal addMemoryRequested(string objectId)
    signal editMemoryRequested(string objectId, string id, string text)
    signal transferRequested(string objectId, bool importing)
    signal exportRequested(string sideChatId)
    signal renameRequested(string sideChatId, string title, string suggestion)
    signal contextRequested()
    property ShortcutGuide shortcutGuide
    signal effortRequested()
    signal viewSelected(int index)
    signal viewDismissed(int index)
    function tabLabel(view, index) {
        switch (view.kind) {
        case "review": return qsTr("Changes")
        case "research": return qsTr("Research")
        case "chat": return qsTr("Chat")
        case "files": return qsTr("Files")
        case "progress": return qsTr("Progress")
        case "evidence": {
            const evidence = views.filter(v => v.kind === "evidence")
            const number = evidence.findIndex(v => v.key === view.key) + 1
            return qsTr("Evidence") + (evidence.length > 1 ? " " + number : "")
        }
        default: return qsTr("Memory")
        }
    }
    function viewTitle(view) {
        switch (view.kind) {
        case "review": return qsTr("Change review")
        case "research": return qsTr("Research log")
        case "evidence": return view.title || qsTr("Function evidence")
        case "chat": return qsTr("Side chat")
        case "files": return qsTr("Project files")
        case "progress": return view.objectName ? qsTr("%1 · Progress").arg(view.objectName) : qsTr("Progress")
        default: return view.objectName ? qsTr("%1 · Memory").arg(view.objectName) : qsTr("Memory")
        }
    }

    // Keep a path or fingerprint to a single visual line. Copy the value,
    // not the elided label, and clear success feedback on object switches.
    component FileDetail: RowLayout {
        id: detail
        required property string caption
        required property string value
        property bool fingerprint: false
        visible: !!value
        Layout.fillWidth: true
        spacing: Theme.spaceSmall
        onValueChanged: copied.stop()
        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: Theme.spaceTiny
            Label {
                textFormat: Text.PlainText
                text: detail.caption
                color: Theme.quiet
                font.pointSize: Theme.smallPointSize
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                textFormat: Text.PlainText
                text: detail.value
                color: Theme.secondary
                font.family: detail.fingerprint ? "JetBrains Mono NL" : Theme.baseFont.family
                font.pointSize: Theme.smallPointSize
                elide: Text.ElideMiddle
                HoverHandler { id: valueHover }
                ThemedToolTip { visible: valueHover.hovered && parent.truncated; text: detail.value }
            }
        }
        ActionButton {
            objectName: detail.fingerprint ? "copyProgressDigest" : "copyProgressPath"
            glyph: copied.running ? "check" : "copy"
            glyphColor: copied.running ? Theme.resultInk : Theme.secondary
            hint: copied.running ? qsTranslate("ChatTranscript", "Copied")
                                 : qsTranslate("ChatTranscript", "Copy") + " · " + detail.caption
            MarkdownDocument { id: clipboard }
            Timer { id: copied; interval: 1500 }
            onClicked: { clipboard.copyText(detail.value); copied.restart() }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spaceMedium - Theme.spaceTiny
        spacing: Theme.spaceMedium - Theme.spaceTiny
        SidebarTabs {
            Layout.fillWidth: true
            views: panel.views
            currentView: panel.currentView
            labelFor: panel.tabLabel
            titleFor: panel.viewTitle
            addHint: qsTr("Open sidebar view")
            hideHint: qsTr("Hide sidebar")
            onNewViewRequested: origin => panel.newViewRequested(origin)
            onCloseRequested: panel.closeRequested()
            onSelected: index => panel.viewSelected(index)
            onDismissed: index => panel.viewDismissed(index)
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            Icon { name: "folder"; color: Theme.draftInk }
            Label {
                textFormat: Text.PlainText
                text: panel.backend.activeProject.name || qsTr("Open a project first")
                horizontalAlignment: Text.AlignLeft
                color: panel.browsingFiles ? Theme.text : Theme.secondary
                font.weight: panel.browsingFiles ? Font.Medium : Font.Normal
                font.pointSize: Theme.smallPointSize
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideMiddle
                HoverHandler { id: projectHover }
                ThemedToolTip { visible: projectHover.hovered && parent.truncated; text: parent.text }
            }
            ActionButton {
                visible: panel.browsingFiles
                objectName: "searchProjectFiles"
                glyph: "search"
                hint: panel.fileSearchHint
                onClicked: panel.searchFilesRequested()
            }
            ActionButton {
                visible: panel.browsingFiles
                glyph: "refresh"
                hint: qsTr("Refresh files")
                onClicked: panel.backend.refreshFiles()
            }
        }
        ColumnLayout {
            id: needsObject
            visible: objectPicker.count === 0 && (panel.activeView.kind === "progress"
                     || (panel.activeView.kind === "evidence" && !panel.backend.evidence.id
                         && !panel.backend.evidence.issue && !panel.backend.evidenceBusy))
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Theme.spaceSmall
            Item { Layout.fillHeight: true }
            Label {
                textFormat: Text.PlainText
                text: qsTr("Add an analysis object to the project first.")
                color: Theme.secondary
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
            }
            ActionButton {
                Layout.alignment: Qt.AlignHCenter
                Layout.maximumWidth: panel.width - 2 * Theme.spaceMedium
                text: qsTranslate("Main", "Add analysis object…")
                glyph: "file_load"
                glyphColor: Theme.activityInk
                onClicked: panel.addObjectRequested()
            }
            Item { Layout.fillHeight: true }
        }
        EvidenceView {
            visible: panel.activeView.kind === "evidence" && !needsObject.visible
            Layout.fillWidth: true; Layout.fillHeight: true
            backend: panel.backend
        }
        ReviewView { visible: panel.activeView.kind === "review"; Layout.fillWidth: true; Layout.fillHeight: true; backend: panel.backend }
        ResearchView { visible: panel.activeView.kind === "research"; Layout.fillWidth: true; Layout.fillHeight: true; backend: panel.backend }
        ColumnLayout {
            visible: panel.browsingFiles
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Theme.spaceSmall
            // Classify listed names only. Opening a preview is the first
            // time the text itself is used to determine a language.
            MarkdownDocument { id: fileTools }
            ScrollList {
                id: fileList
                objectName: "projectFileTree"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: panel.backend.files
                // A quick-open result may be outside the instantiated rows.
                // Follow a new preview once, not folder refreshes or scrolling.
                readonly property string previewed: visible ? panel.backend.previewPath : ""
                onPreviewedChanged: if (previewed) Qt.callLater(revealPreview)
                function revealPreview() {
                    if (!previewed) return
                    const index = model.findIndex(file => file.path === previewed)
                    if (index < 0) return
                    stopWheel()
                    positionViewAtIndex(index, ListView.Contain)
                }
                delegate: ActionButton {
                    required property var modelData
                    x: mirrored ? fileList.bar.width : 0
                    width: fileList.width - fileList.bar.width
                    id: fileRow
                    implicitHeight: Theme.navigationHeight
                    readonly property int indent: Theme.spaceSmall + modelData.depth * 14
                    readonly property string kind: modelData.directory ? "" : fileTools.fileLanguage(modelData.name, "")
                    text: modelData.name
                    checked: !modelData.directory && panel.backend.previewPath === modelData.path
                    glyph: modelData.directory ? (modelData.expanded ? "open" : "folder")
                         : kind === "markdown" ? "outline"
                         : kind === "plain" || kind === "generic" ? "file" : "code"
                    elideMode: Text.ElideMiddle
                    glyphColor: modelData.directory ? Theme.draftInk : kind === "markdown" ? Theme.resultInk
                              : glyph === "code" ? Theme.activityInk : Theme.secondary
                    clipGlyph: Theme.clipsGlyph(fileRow, fileList)
                    hint: modelData.path
                    leftPadding: mirrored ? Theme.spaceSmall : indent + 20
                    rightPadding: mirrored ? indent + 20 : Theme.spaceSmall
                    Icon {
                        visible: fileRow.modelData.directory
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: fileRow.indent
                        name: fileRow.modelData.expanded ? "chevron_down" : "chevron_right"
                        color: Theme.quiet
                    }
                    onClicked: modelData.directory ? panel.backend.toggleDirectory(modelData.path) : panel.backend.previewFile(modelData.path)
                }
                PaneHint {
                    visible: fileList.count === 0
                    anchors.centerIn: parent
                    width: parent.width
                    glyph: "folder"
                    text: qsTr("The project folder has no files yet.\nNotes, scripts and reports appear here.")
                }
            }
            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.softLine }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceTiny
                Label {
                    text: panel.directory
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignLeft
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                    elide: Text.ElideMiddle
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    HoverHandler { id: pathHover }
                    ThemedToolTip { visible: pathHover.hovered && parent.truncated; text: parent.text }
                }
                ActionButton {
                    objectName: "copyProjectDirectory"
                    glyph: pathCopied.running ? "check" : "copy"
                    glyphColor: pathCopied.running ? Theme.resultInk : Theme.secondary
                    hint: pathCopied.running ? qsTranslate("ChatTranscript", "Copied")
                                             : qsTranslate("ChatTranscript", "Copy") + " · " + panel.directory
                    enabled: !!panel.directory
                    onClicked: { fileTools.copyText(panel.directory); pathCopied.restart() }
                    Timer { id: pathCopied; interval: 1500 }
                }
                ActionButton {
                    glyph: "open"
                    glyphColor: Theme.draftInk
                    hint: qsTr("Open folder")
                    enabled: !!panel.directory
                    onClicked: panel.backend.showProjectFolder()
                }
            }
        }
        ColumnLayout {
            visible: (panel.activeView.kind === "progress" && !needsObject.visible) || panel.activeView.kind === "memory"
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12
            ChoiceField {
                id: objectPicker
                visible: count > 0
                Layout.fillWidth: true
                textRole: "name"
                valueRole: "id"
                model: panel.backend.activeProject.objects || []
                palette.text: Theme.text
                palette.buttonText: Theme.text
                palette.button: Theme.raised
                palette.base: Theme.raised
                onActivated: panel.backend.selectObject(currentValue)
                Accessible.name: qsTr("Analysis objects in the current project")
            }
            ScrollPane {
                id: progressPane
                visible: panel.activeView.kind === "progress" && objectPicker.count > 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                readonly property var tasks: visible ? panel.backend.progress.filter(task =>
                    !task.objectId || task.objectId === panel.backend.selectedObjectId) : []
                readonly property bool working: tasks.some(task => task.state === "running")
                ColumnLayout {
                    width: progressPane.availableWidth
                    spacing: Theme.spaceMedium
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.spaceSmall
                        Icon { name: "clock"; color: progressPane.working ? Theme.activityInk : Theme.quiet }
                        Label {
                            textFormat: Text.PlainText
                            text: progressPane.working ? qsTr("Analyzing") : qsTr("Analysis progress")
                            color: Theme.text
                            font.weight: Font.Medium
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                        }
                        HoverHandler { id: progressHover }
                        ThemedToolTip {
                            visible: progressHover.hovered
                            text: qsTr("Analysis tasks, tool calls and subtask states for the current project appear here.")
                        }
                    }
                    Label {
                        visible: !progressPane.tasks.length
                        Layout.fillWidth: true
                        Layout.topMargin: -Theme.spaceSmall
                        textFormat: Text.PlainText
                        text: qsTr("No tasks yet")
                        color: Theme.quiet
                        font.pointSize: Theme.smallPointSize
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        model: progressPane.tasks
                        delegate: RowLayout {
                            id: taskRow
                            required property var modelData
                            readonly property string phase: modelData.state
                            Layout.fillWidth: true
                            spacing: Theme.spaceSmall
                            ColumnLayout {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                spacing: Theme.spaceTiny
                                Label {
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: ({queued: qsTr("Queued"), running: qsTr("Running"), succeeded: qsTr("Done"),
                                            failed: qsTr("Failed"), cancelled: qsTr("Stopped"),
                                            interrupted: qsTranslate("GoalStrip", "Last run interrupted")})[taskRow.phase] || qsTr("Preparing")
                                    color: taskRow.phase === "running" ? Theme.activityInk
                                         : taskRow.phase === "succeeded" ? Theme.resultInk
                                         : taskRow.phase === "failed" ? Theme.error
                                         : taskRow.phase === "interrupted" ? Theme.attention : Theme.quiet
                                    font.pointSize: Theme.smallPointSize
                                    wrapMode: Text.Wrap
                                }
                                Label {
                                    textFormat: Text.PlainText
                                    text: taskRow.modelData.label
                                    color: Theme.text
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                                Label {
                                    visible: !!text
                                    textFormat: Text.PlainText
                                    text: taskRow.modelData.activity || ""
                                    color: Theme.secondary
                                    font.pointSize: Theme.smallPointSize
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }
                            }
                            ContextMeter { usage: taskRow.modelData.context || ({}) }
                        }
                    }
                    Rectangle { implicitHeight: 1; color: Theme.softLine; Layout.fillWidth: true }
                    FileDetail {
                        caption: qsTr("Original file")
                        value: panel.backend.selectedObject.path || ""
                    }
                    FileDetail {
                        caption: "SHA-256"
                        value: panel.backend.selectedObject.sha256 || ""
                        fingerprint: true
                    }
                    ActionButton {
                        Layout.maximumWidth: progressPane.availableWidth
                        text: qsTr("Open in the NeverD workbench")
                        glyph: "float"
                        glyphColor: Theme.activityInk
                        onClicked: panel.backend.openInGui(panel.backend.selectedObjectId)
                    }
                }
            }
            MemoryView {
                visible: panel.activeView.kind === "memory"
                Layout.fillWidth: true
                Layout.fillHeight: true
                backend: panel.backend
                onAddRequested: objectId => panel.addMemoryRequested(objectId)
                onEditRequested: (objectId, id, text) => panel.editMemoryRequested(objectId, id, text)
            }
            Flow {
                visible: panel.activeView.kind === "memory" && objectPicker.count > 0
                Layout.fillWidth: true
                spacing: 4
                ActionButton { text: qsTr("Add…"); glyph: "comment"; onClicked: panel.addMemoryRequested(panel.backend.selectedObjectId) }
                ActionButton { text: qsTr("Import…"); glyph: "file_load"; onClicked: panel.transferRequested(panel.backend.selectedObjectId, true) }
                ActionButton { text: qsTr("Export…"); glyph: "file_produce"; onClicked: panel.transferRequested(panel.backend.selectedObjectId, false) }
                ActionButton { glyph: "refresh"; hint: qsTr("Refresh memory"); onClicked: panel.backend.refreshMemory() }
            }
        }
        SideChatView {
            shortcutGuide: panel.shortcutGuide
            id: sideConversation
            visible: panel.activeView.kind === "chat"
            Layout.fillWidth: true; Layout.fillHeight: true
            backend: panel.backend
            onContextRequested: panel.contextRequested()
            onEffortRequested: panel.effortRequested()
            onExportRequested: sideChatId => panel.exportRequested(sideChatId)
            onRenameRequested: (id, title, suggestion) => panel.renameRequested(id, title, suggestion)
        }
    }
    function focusChat() { sideConversation.focusComposer() }
    readonly property bool canLeaveChat: !sideConversation.visible || sideConversation.canLeave
    function findInFocusedChat() {
        if (!sideConversation.visible) return false
        for (let item = Window.activeFocusItem; item; item = item.parent) {
            if (item === sideConversation) {
                sideConversation.findInChat()
                return true
            }
        }
        return false
    }
    function syncObject() {
        objectPicker.currentIndex = objectPicker.indexOfValue(panel.backend.selectedObjectId)
    }
    onDirectoryChanged: pathCopied.stop()
    onActiveViewChanged: {
        if (activeView.objectId)
            backend.selectObject(activeView.objectId)
        else if ((activeView.kind === "progress" || activeView.kind === "memory") && !backend.selectedObjectId && objectPicker.count > 0)
            backend.selectObject(objectPicker.valueAt(0))
        Qt.callLater(syncObject)
    }
    Connections {
        target: panel.backend
        function onObjectChanged() { panel.syncObject() }
        function onWorkspaceChanged() { Qt.callLater(panel.syncObject) }
    }
}
