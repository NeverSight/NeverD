pragma ComponentBehavior: Bound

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
    border.color: Theme.highContrast ? Theme.borderStrong : Theme.pickerEdge
    radius: Theme.radius
    required property var backend
    property var views: []
    property var transcript: null
    readonly property alias passage: passageView
    property int currentView: 0
    readonly property var activeView: views[currentView] || {kind: "files", objectId: ""}
    required property string fileSearchHint
    readonly property bool browsingFiles: activeView.kind === "files"
    readonly property string directory: backend.activeProject.directory || ""
    signal searchFilesRequested()
    signal editorRequested(bool git, int reason)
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
    signal chatModelRequested()
    signal viewSelected(int index)
    signal viewDismissed(int index)
    function tabLabel(view, index) {
        switch (view.kind) {
        case "review": return qsTr("Changes")
        case "research": return qsTr("Research")
        case "chat": return qsTr("Chat")
        case "passage": return qsTranslate("ChatTranscript", "Follow-ups")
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
        case "passage": return qsTranslate("ChatTranscript", "Follow-ups")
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
                id: detailValue
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                textFormat: Text.PlainText
                text: detail.value
                color: Theme.secondary
                font.family: detail.fingerprint ? "JetBrains Mono NL" : Theme.baseFont.family
                font.pointSize: Theme.smallPointSize
                elide: Text.ElideMiddle
                HoverHandler { id: valueHover }
                ThemedToolTip { visible: valueHover.hovered && detailValue.truncated; text: detail.value }
            }
        }
        ActionButton {
            objectName: detail.fingerprint ? "copyProgressDigest" : "copyProgressPath"
            glyph: copied.running ? "check" : "copy"
            glyphColor: copied.running ? Theme.resultInk : commandInk
            hint: copied.running ? qsTranslate("ChatTranscript", "Copied")
                                 : qsTranslate("ChatTranscript", "Copy") + " · " + detail.caption
            MarkdownDocument { id: clipboard }
            Timer { id: copied; interval: 1500 }
            onClicked: { clipboard.copyText(detail.value); copied.restart() }
        }
    }

    component FileTool: ActionButton {
        visible: panel.browsingFiles
        groupedTool: true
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
            spacing: 0
            Label {
                id: projectName
                Layout.leftMargin: Theme.spaceSmall
                textFormat: Text.PlainText
                text: panel.backend.activeProject.name || qsTr("Open a project first")
                horizontalAlignment: Text.AlignLeft
                color: panel.browsingFiles ? Theme.text : Theme.secondary
                Layout.rightMargin: panel.browsingFiles ? Theme.spaceTiny : 0
                font.weight: panel.browsingFiles ? Font.Medium : Font.Normal
                font.pointSize: Theme.smallPointSize
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                elide: Text.ElideMiddle
                HoverHandler { id: projectHover }
                ThemedToolTip { visible: projectHover.hovered && projectName.truncated; text: projectName.text }
            }
            FileTool {
                objectName: "openCodeEditor"
                glyph: "edit"
                hint: qsTranslate("EditorWorkspace", "Code editor")
                enabled: !!panel.directory
                onClicked: panel.editorRequested(false, focusReason)
            }
            FileTool {
                objectName: "openSourceControl"
                glyph: "git"
                hint: qsTranslate("EditorWorkspace", "Source control") + " · " + panel.backend.shortcutText("Ctrl+Shift+G")
                enabled: !!panel.directory
                onClicked: panel.editorRequested(true, focusReason)
            }
            FileTool {
                objectName: "searchProjectFiles"
                glyph: "search"
                hint: panel.fileSearchHint
                onClicked: panel.searchFilesRequested()
            }
            FileTool {
                objectName: "refreshProjectFiles"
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
                onClicked: panel.addObjectRequested()
            }
            Item { Layout.fillHeight: true }
        }
        EvidenceView {
            id: inspector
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
            ProjectTree {
                id: projectTree
                objectName: "projectFileTree"
                backend: panel.backend
                currentPath: panel.backend.previewPath
                onFileRequested: path => panel.backend.previewFile(path)
            }
            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
            RowLayout {
                Layout.fillWidth: true
                spacing: 0
                Label {
                    id: directoryLabel
                    Layout.rightMargin: Theme.spaceTiny
                    text: panel.directory
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignLeft
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                    elide: Text.ElideMiddle
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    HoverHandler { id: pathHover }
                    ThemedToolTip { visible: pathHover.hovered && directoryLabel.truncated; text: directoryLabel.text }
                }
                ActionButton {
                    objectName: "copyProjectDirectory"
                    groupedTool: true
                    glyph: pathCopied.running ? "check" : "copy"
                    glyphColor: pathCopied.running ? Theme.resultInk : commandInk
                    hint: pathCopied.running ? qsTranslate("ChatTranscript", "Copied")
                                             : qsTranslate("ChatTranscript", "Copy") + " · " + panel.directory
                    enabled: !!panel.directory
                    MarkdownDocument { id: pathClipboard }
                    onClicked: { pathClipboard.copyText(panel.directory); pathCopied.restart() }
                    Timer { id: pathCopied; interval: 1500 }
                }
                ActionButton {
                    objectName: "openProjectDirectory"
                    groupedTool: true
                    glyph: "open"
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
                    Rectangle { implicitHeight: 1; color: Theme.sectionLine; Layout.fillWidth: true }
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
                ActionButton {
                    text: qsTr("Add…")
                    glyph: "plus"
                    onClicked: panel.addMemoryRequested(panel.backend.selectedObjectId)
                }
                ActionButton { text: qsTr("Import…"); glyph: "file_load"; onClicked: panel.transferRequested(panel.backend.selectedObjectId, true) }
                ActionButton { text: qsTr("Export…"); glyph: "file_produce"; onClicked: panel.transferRequested(panel.backend.selectedObjectId, false) }
                ActionButton { glyph: "refresh"; hint: qsTr("Refresh memory"); onClicked: panel.backend.refreshMemory() }
            }
        }
        PassageThread {
            id: passageView
            objectName: "passageThread"
            visible: panel.activeView.kind === "passage"
            Layout.fillWidth: true; Layout.fillHeight: true
            backend: panel.backend
            transcript: panel.transcript
            onDismissed: panel.viewDismissed(panel.currentView)
            onSourceLocated: if (panel.floating) panel.closeRequested()
        }
        SideChatView {
            shortcutGuide: panel.shortcutGuide
            id: sideConversation
            visible: panel.activeView.kind === "chat"
            Layout.fillWidth: true; Layout.fillHeight: true
            backend: panel.backend
            onContextRequested: panel.contextRequested()
            onEffortRequested: panel.effortRequested()
            onChatModelRequested: panel.chatModelRequested()
            onExportRequested: sideChatId => panel.exportRequested(sideChatId)
            onRenameRequested: (id, title, suggestion) => panel.renameRequested(id, title, suggestion)
        }
    }
    function focusChat() { sideConversation.focusComposer() }
    readonly property bool canLeaveChat: (!sideConversation.visible || sideConversation.canLeave)
                                         && (!passageView.visible || !passageView.composing)
    function findInFocusedView() {
        for (let item = Window.activeFocusItem; item; item = item.parent) {
            if (item === inspector && inspector.visible && inspector.scriptMode) {
                inspector.findInDocument()
                return true
            }
            if (item === sideConversation && sideConversation.visible) {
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
        inspector.activateTab(activeView.kind === "evidence" ? activeView : null)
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
