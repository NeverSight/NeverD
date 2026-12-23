import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// The side list: the application's name on the strip that moves the window,
// the two ways to begin, the projects with their objects and conversations, and the
// settings at its foot.
Surface {
    id: sidebar
    color: Theme.navigationSurface
    radius: Theme.workspaceRadius
    required property var backend
    property bool windowActive: true
    signal createRequested()
    signal openRequested()
    signal settingsRequested()
    property string shortcutHint
    signal shortcutsRequested()
    property string approvalHint
    property bool canBrowseApprovals: true
    signal approvalsRequested()
    signal addObjectRequested()
    signal menuRequested(string projectId, string objectId, var origin)
    signal sessionMenuRequested(string projectId, string sessionId, string title, bool busy, bool pinned, var origin)
    signal unavailableMenuRequested(string name, string directory, bool records, var origin)

    // The workspace model is replaced when a title, run or object changes.
    // Keep disclosure state outside its delegates, keyed by project.
    property var folded: []
    function sessionTitle(session, count) {
        return session.title || (qsTr("New conversation") + (count > 1 ? " " + session.number : ""))
    }
    readonly property var pending: new Set(backend.analysisObjectApprovals.map(
        request => request.projectId + "/" + request.sessionId))
    // Snapshot only the visible session metadata, in sidebar order. A
    // title or progress notification must not move a row under Enter.
    function conversationChoices() {
        const choices = []
        for (const project of backend.projects) {
            const sessions = project.sessions
            const byTitle = new Map()
            for (const session of sessions) {
                const title = sessionTitle(session, sessions.length)
                const entry = {projectId: project.id, sessionId: session.id, project: project.name,
                               title: title, lastMessageAt: session.lastMessageAt, number: session.number,
                               hasDraft: project.id === backend.activeId && session.id === backend.activeProject.sessionId
                                   ? !!backend.draft || !!backend.draftContext?.length || backend.stashedCursor >= 0
                                   : !!session.hasDraft,
                               pinned: session.pinned, status: pending.has(project.id + "/" + session.id)
                                   ? "waiting" : session.running ? "running" : ""}
                // Only qualify collisions. Never bake a display number into
                // the stored title, query or session identity.
                const first = byTitle.get(title)
                if (first) {
                    first.qualifier = "  ·  #" + first.number
                    entry.qualifier = "  ·  #" + entry.number
                } else byTitle.set(title, entry)
                choices.push(entry)
            }
        }
        return choices
    }

    function setExpanded(key, expanded) {
        if (expanded) folded = folded.filter(item => item !== key)
        else if (!folded.includes(key)) folded = folded.concat([key])
    }

    component GroupHeader: RowLayout {
        id: group
        required property string groupKey
        required property string label
        required property int count
        required property bool expanded
        required property color addInk
        required property string addHint
        required property string addName
        signal toggled()
        signal addRequested()
        Layout.fillWidth: true
        // Let the full label reach the add button. Counts are announced,
        // not painted, so changes never move or shorten the heading.
        Layout.leftMargin: 24
        Layout.rightMargin: 3
        spacing: Theme.spaceTiny
        ActionButton {
            objectName: group.groupKey
            implicitHeight: Theme.navigationHeight
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            glyph: group.expanded ? "chevron_down" : "chevron_right"
            clipGlyph: Theme.clipsGlyph(this, tree.contentItem)
            text: group.label
            Accessible.name: group.label + " (" + group.count + ")"
            font.pointSize: Theme.smallPointSize
            font.weight: Font.Medium
            leftPadding: 8
            rightPadding: 2
            onClicked: group.toggled()
            Keys.onLeftPressed: if (group.expanded) group.toggled()
            Keys.onRightPressed: if (!group.expanded) group.toggled()
        }
        ActionButton {
            objectName: group.addName
            clipGlyph: Theme.clipsGlyph(this, tree.contentItem)
            glyphColor: group.addInk
            glyph: "plus"
            hint: group.addHint
            implicitWidth: 28
            implicitHeight: 28
            leftPadding: 5
            rightPadding: 5
            onClicked: group.addRequested()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.topBarHeight
            WindowDrag { anchors.fill: parent }
            // Align the name with the actions below. The only icon on
            // this strip is the projects toggle, even when space is tight.
            Label {
                id: brandLabel
                objectName: "projectBrand"
                anchors.fill: parent
                anchors.leftMargin: Theme.captionButtonSize + Theme.spaceTiny
                anchors.rightMargin: Theme.spaceSmall
                elide: Text.ElideRight
                textFormat: Text.PlainText
                horizontalAlignment: Text.AlignLeft
                verticalAlignment: Text.AlignVCenter
                TextMetrics { id: brand; text: "NeverD Harness"; font: brandLabel.font }
                text: brand.advanceWidth <= width ? brand.text : "Harness"
                color: sidebar.windowActive ? Theme.text : Theme.secondary
                font.pointSize: Theme.basePointSize
                font.weight: Font.Medium
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceSmall
            Layout.topMargin: Theme.spaceTiny
            spacing: 1
            ActionButton {
                implicitHeight: Theme.navigationHeight
                objectName: "sidebarNewProject"
                glyph: "folder_new"
                glyphColor: Theme.folderInk
                text: qsTr("New project")
                Layout.fillWidth: true
                onClicked: sidebar.createRequested()
            }
            ActionButton {
                implicitHeight: Theme.navigationHeight
                objectName: "sidebarOpenProject"
                glyph: "open"
                glyphColor: Theme.folderInk
                text: qsTr("Open project…")
                Layout.fillWidth: true
                onClicked: sidebar.openRequested()
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spaceMedium
            Layout.rightMargin: Theme.spaceSmall
            Layout.topMargin: Theme.spaceSmall
            Layout.preferredHeight: Theme.navigationHeight
            spacing: Theme.spaceTiny
            Label {
                textFormat: Text.PlainText
                text: qsTr("Projects")
                color: Theme.quiet
                font.weight: Font.Medium
                font.pointSize: Theme.smallPointSize
                Layout.fillWidth: true
                elide: Text.ElideRight
            }
            ActionButton {
                objectName: "pendingConversations"
                visible: sidebar.pending.size > 0
                enabled: sidebar.canBrowseApprovals
                implicitHeight: Theme.navigationHeight
                font.pointSize: Theme.smallPointSize
                glyph: "clock"
                glyphColor: Theme.attention
                text: String(sidebar.pending.size)
                hint: qsTranslate("ConversationPicker", "Needs approval") + " · " + text + " · " + sidebar.approvalHint
                onClicked: sidebar.approvalsRequested()
            }
        }
        ScrollPane {
            id: tree
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceSmall
            clip: true
            contentWidth: availableWidth
            ColumnLayout {
                width: parent.width
                spacing: Theme.spaceSmall
                Repeater {
                    model: sidebar.backend.projects
                    delegate: ColumnLayout {
                        id: projectNode
                        required property var modelData
                        readonly property string projectId: modelData.id
                        readonly property bool expanded: !sidebar.folded.includes("project:" + projectId)
                        readonly property bool open: sidebar.backend.activeId === projectId
                        readonly property var sessions: modelData.sessions || []
                        readonly property bool waiting: sidebar.backend.analysisObjectApprovals.some(
                            request => request.projectId === projectNode.modelData.id)
                        Layout.fillWidth: true
                        spacing: 1
                        SidebarRow {
                            objectName: "project:" + projectNode.projectId
                            viewport: tree.contentItem
                            Layout.fillWidth: true
                            text: projectNode.modelData.name
                            glyph: projectNode.expanded ? "open" : "folder"
                            glyphColor: projectNode.open ? Theme.folderInk : Theme.folderRowInk
                            hint: projectNode.modelData.name + "\n" + projectNode.modelData.directory
                                  + (projectNode.waiting ? "\n" + qsTr("Approval request pending") : "")
                            foldable: true
                            expanded: projectNode.expanded
                            foldHint: projectNode.expanded ? qsTr("Collapse project") : qsTr("Expand project")
                            menuHint: qsTr("Project menu")
                            marked: projectNode.waiting
                            selected: projectNode.open && !projectNode.expanded
                            weight: Font.Medium
                            onClicked: sidebar.backend.selectProject(projectNode.modelData.id)
                            onFoldRequested: sidebar.setExpanded("project:" + projectNode.projectId, !projectNode.expanded)
                            onMenuRequested: origin => sidebar.menuRequested(projectNode.modelData.id, "", origin)
                        }
                        GroupHeader {
                            id: objectsHeader
                            visible: projectNode.expanded
                            groupKey: "objects:" + projectNode.projectId
                            label: qsTr("Analysis objects")
                            count: projectNode.modelData.objects.length
                            expanded: !sidebar.folded.includes(groupKey)
                            addInk: Theme.chrome("IconFile")
                            addName: "addObject:" + projectNode.projectId
                            addHint: qsTr("Add analysis object…")
                            onToggled: sidebar.setExpanded(groupKey, !expanded)
                            onAddRequested: {
                                sidebar.setExpanded(groupKey, true)
                                if (sidebar.backend.selectProject(projectNode.projectId))
                                    sidebar.addObjectRequested()
                            }
                        }
                        Repeater {
                            model: projectNode.expanded && objectsHeader.expanded ? projectNode.modelData.objects : []
                            delegate: SidebarRow {
                                required property var modelData
                                Layout.fillWidth: true
                                objectName: "object:" + modelData.id
                                viewport: tree.contentItem
                                indent: 28
                                glyph: Theme.fileGlyph(modelData.name)
                                glyphColor: Theme.fileInk(glyph)
                                text: modelData.name
                                elideMode: Text.ElideMiddle
                                hint: modelData.path
                                menuHint: qsTr("Analysis object menu")
                                selected: sidebar.backend.activeId === projectNode.modelData.id
                                          && sidebar.backend.selectedObjectId === modelData.id
                                onClicked: {
                                    if (sidebar.backend.selectProject(projectNode.modelData.id))
                                        sidebar.backend.selectObject(modelData.id)
                                }
                                onMenuRequested: origin => sidebar.menuRequested(projectNode.modelData.id, modelData.id, origin)
                            }
                        }
                        Label {
                            textFormat: Text.PlainText
                            visible: projectNode.expanded && objectsHeader.expanded && !objectsHeader.count
                            text: qsTr("No analysis objects yet")
                            color: Theme.quiet
                            font.pointSize: Theme.smallPointSize
                            Layout.fillWidth: true
                            Layout.leftMargin: 56
                            Layout.topMargin: 4
                            Layout.bottomMargin: 6
                            elide: Text.ElideRight
                        }
                        GroupHeader {
                            id: sessionsHeader
                            visible: projectNode.expanded
                            groupKey: "sessions:" + projectNode.projectId
                            label: qsTr("Conversations")
                            count: projectNode.sessions.length
                            expanded: !sidebar.folded.includes(groupKey)
                            addInk: Theme.activityInk
                            addName: "newSession:" + projectNode.projectId
                            addHint: qsTr("New conversation")
                            onToggled: sidebar.setExpanded(groupKey, !expanded)
                            onAddRequested: {
                                sidebar.setExpanded(groupKey, true)
                                sidebar.backend.createSession(projectNode.projectId)
                            }
                        }
                        Repeater {
                            model: projectNode.expanded && sessionsHeader.expanded ? projectNode.sessions : []
                            delegate: SidebarRow {
                                required property var modelData
                                readonly property bool awaitingApproval: sidebar.pending.has(projectNode.projectId + "/" + modelData.id)
                                objectName: "session:" + modelData.id
                                Layout.fillWidth: true
                                viewport: tree.contentItem
                                indent: 28
                                readonly property bool unsent: !selected && !!modelData.hasDraft
                                glyph: modelData.pinned ? "pin" : unsent ? "edit" : "comment"
                                glyphColor: unsent && !modelData.pinned ? Theme.draftInk
                                          : Theme.chatRowInk
                                text: sidebar.sessionTitle(modelData, sessionsHeader.count)
                                selected: projectNode.open && sidebar.backend.activeProject.sessionId === modelData.id
                                marked: awaitingApproval
                                running: !!modelData.running
                                menuHint: qsTr("Conversation menu")
                                onMenuRequested: origin => sidebar.sessionMenuRequested(
                                    projectNode.projectId, modelData.id, text, running || marked, modelData.pinned, origin)
                                hint: text + (modelData.pinned ? "\n" + qsTranslate("ConversationPicker", "Pinned") : "")
                                           + (unsent ? "\n" + qsTranslate("ConversationPicker", "Draft") : "")
                                           + (awaitingApproval ? "\n" + qsTr("Approval request pending")
                                             : modelData.running ? "\n" + qsTr("Analyzing…") : "")
                                onClicked: sidebar.backend.selectSession(projectNode.projectId, modelData.id)
                            }
                        }
                    }
                }
                // A listed folder that did not open keeps its place, quieter:
                // a click tries it again, and its menu takes it off the list.
                Repeater {
                    model: sidebar.backend.unavailableProjects
                    delegate: SidebarRow {
                        required property var modelData
                        Layout.fillWidth: true
                        text: modelData.name
                        viewport: tree.contentItem
                        glyph: "folder_alert"
                        glyphColor: Theme.error
                        dimmed: true
                        hint: modelData.directory + "\n" + modelData.issue
                        menuHint: qsTr("Project menu")
                        onClicked: sidebar.backend.openProject(modelData.directory)
                        onMenuRequested: origin => sidebar.unavailableMenuRequested(modelData.name, modelData.directory, modelData.records, origin)
                    }
                }
                Label {
                    textFormat: Text.PlainText
                    visible: sidebar.backend.projects.length === 0 && sidebar.backend.unavailableProjects.length === 0
                    text: qsTr("Create a project for one line of research, then add the files to analyze together.")
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                    Layout.leftMargin: Theme.spaceSmall
                    Layout.rightMargin: Theme.spaceSmall
                }
            }
        }
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            Layout.leftMargin: Theme.spaceMedium
            Layout.rightMargin: Theme.spaceMedium
            color: Theme.softLine
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.spaceSmall
            spacing: Theme.spaceTiny
            ActionButton {
                text: qsTr("Workspace settings…")
                glyph: "settings"
                glyphColor: Theme.chrome("IconSettings")
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                implicitHeight: Theme.navigationHeight
                onClicked: sidebar.settingsRequested()
            }
            ActionButton {
                objectName: "showShortcuts"
                glyph: "keyboard"
                hint: qsTranslate("ShortcutGuide", "Keyboard shortcuts") + " · " + sidebar.shortcutHint
                implicitHeight: Theme.navigationHeight
                onClicked: sidebar.shortcutsRequested()
            }
        }
    }
}
