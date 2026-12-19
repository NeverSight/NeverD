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
    signal closeRequested()
    signal newViewRequested(var origin)
    signal addObjectRequested()
    signal addMemoryRequested(string objectId)
    signal editMemoryRequested(string objectId, string id, string text)
    signal transferRequested(string objectId, bool importing)
    signal exportRequested(string sideChatId)
    signal renameRequested(string sideChatId, string title, string suggestion)
    signal contextRequested()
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
        Label {
            textFormat: Text.PlainText
            text: panel.backend.activeProject.name || qsTr("Open a project first")
            color: Theme.secondary
            Layout.fillWidth: true
            elide: Text.ElideRight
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
            visible: panel.activeView.kind === "files"
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 8
            Label {
                text: panel.backend.activeProject.directory || ""
                textFormat: Text.PlainText
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
                elide: Text.ElideMiddle
                Layout.fillWidth: true
                HoverHandler { id: pathHover }
                ThemedToolTip { visible: pathHover.hovered; text: parent.text }
            }
            ScrollList {
                id: fileList
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: panel.backend.files
                delegate: ActionButton {
                    required property var modelData
                    width: fileList.width - fileList.bar.width
                    id: fileRow
                    readonly property int indent: Theme.spaceSmall + modelData.depth * 14
                    text: modelData.name
                    glyph: modelData.directory ? (modelData.expanded ? "open" : "folder") : "file"
                    elideMode: Text.ElideMiddle
                    hint: modelData.path
                    leftPadding: mirrored ? Theme.spaceSmall : indent + 20
                    rightPadding: mirrored ? indent + 20 : Theme.spaceSmall
                    Icon {
                        visible: fileRow.modelData.directory
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: fileRow.indent
                        name: fileRow.modelData.expanded ? "chevron_down" : "chevron_right"
                    }
                    onClicked: modelData.directory ? panel.backend.toggleDirectory(modelData.path) : panel.backend.previewFile(modelData.path)
                }
                Label {
                    textFormat: Text.PlainText
                    visible: fileList.count === 0
                    anchors.centerIn: parent
                    width: parent.width - 2 * Theme.spaceMedium
                    horizontalAlignment: Text.AlignHCenter
                    text: qsTr("The project folder has no files yet.\nNotes, scripts and reports appear here.")
                    color: Theme.secondary
                    wrapMode: Text.Wrap
                }
            }
            RowLayout {
                ActionButton { glyph: "open"; text: qsTr("Open folder"); onClicked: panel.backend.showProjectFolder() }
                Item { Layout.fillWidth: true }
                ActionButton { glyph: "refresh"; hint: qsTr("Refresh files"); onClicked: panel.backend.refreshFiles() }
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
                visible: panel.activeView.kind === "progress" && objectPicker.count > 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                clip: true
                ColumnLayout {
                    width: parent.width
                    spacing: 16
                    Label {
                        textFormat: Text.PlainText
                        text: panel.backend.running ? qsTr("Analyzing") : qsTr("Analysis progress")
                        color: Theme.text
                        font.pointSize: Theme.bodyPointSize
                    }
                    Label {
                        textFormat: Text.PlainText
                        text: qsTr("Analysis tasks, tool calls and subtask states for the current project appear here.")
                        color: Theme.secondary
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    Repeater {
                        model: panel.backend.progress
                        delegate: ColumnLayout {
                            required property var modelData
                            visible: !modelData.objectId || modelData.objectId === panel.backend.selectedObjectId
                            Layout.fillWidth: true
                            Label { textFormat: Text.PlainText; text: modelData.label + " · " + ({queued: qsTr("Queued"), running: qsTr("Running"), succeeded: qsTr("Done"), failed: qsTr("Failed"), cancelled: qsTr("Stopped"), interrupted: qsTranslate("GoalStrip", "Last run interrupted")}[modelData.state] || qsTr("Preparing")); color: Theme.text; wrapMode: Text.Wrap; Layout.fillWidth: true }
                            Label { textFormat: Text.PlainText; text: modelData.activity; color: Theme.secondary; wrapMode: Text.Wrap; Layout.fillWidth: true }
                            ContextMeter { usage: modelData.context || ({}) }
                        }
                    }
                    Rectangle { height: 1; color: Theme.border; Layout.fillWidth: true }
                    Label { textFormat: Text.PlainText; text: qsTr("Original file"); color: Theme.secondary }
                    Label {
                        text: panel.backend.selectedObject.path || ""
                        textFormat: Text.PlainText
                        color: Theme.text
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    Label { textFormat: Text.PlainText; text: "SHA-256"; color: Theme.secondary }
                    Label {
                        textFormat: Text.PlainText
                        text: panel.backend.selectedObject.sha256 || ""
                        color: Theme.secondary
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    ActionButton {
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
                ActionButton { text: qsTr("Add…"); glyph: "comment"; onClicked: panel.addMemoryRequested(panel.backend.selectedObjectId) }
                ActionButton { text: qsTr("Import…"); glyph: "file_load"; onClicked: panel.transferRequested(panel.backend.selectedObjectId, true) }
                ActionButton { text: qsTr("Export…"); glyph: "file_produce"; onClicked: panel.transferRequested(panel.backend.selectedObjectId, false) }
                ActionButton { glyph: "refresh"; hint: qsTr("Refresh memory"); onClicked: panel.backend.refreshMemory() }
            }
        }
        SideChatView {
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
