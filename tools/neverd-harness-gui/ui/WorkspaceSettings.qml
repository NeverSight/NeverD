import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Settings replace the workspace while it stays alive behind the page.
// Conversation actions take effect immediately. Preferences are staged until Save.
Popup {
    id: settings
    required property var backend
    required property var appWindow
    required property var frame
    signal chooseWorkbench()
    signal openModel()
    signal openToolCenter()
    signal checkUpdates()
    signal exportRequested(string projectId, string sessionId)
    signal deleteRequested(string projectId, string sessionId, string title)

    anchors.centerIn: parent
    modal: true
    focus: true
    padding: 0
    closePolicy: Popup.CloseOnEscape
    background: Rectangle { color: Theme.content }
    Overlay.modal: Item {}

    property int page: 0
    property string pendingAccess: ""
    property string saveError: ""
    property string originalAppearance: ""
    property var initialPrompt: null
    // Capture the settings target, not a binding to a later active project.
    property var approvalProject: null
    readonly property var approvalModes: ["inherit", "ask", "allow", "deny"]
    readonly property bool projectApprovalEdited: !!approvalProject &&
        approvalModes[projectApprovalMode.currentIndex] !== approvalProject.mode
    readonly property string selectedChannel: updateChannel.currentIndex === 1 ? "nightly" : "stable"
    readonly property bool channelEdited: selectedChannel !== appWindow.updates.channel
    readonly property string followUp: followUpChoice.currentIndex === 1 ? "steer" : "queue"
    readonly property bool edited: visible && (guiField.text !== backend.guiPath
        || followUp !== appearance.preferences.followUp
        || (pendingAccess && pendingAccess !== backend.toolAccess)
        || sharingCheck.checked !== backend.sharing
        || channelEdited || autoCheckUpdates.checked !== appWindow.updates.autoCheck
        || promptDraft.edited
        || useMemoryCheck.checked !== backend.useMemory
        || generateMemoryCheck.checked !== backend.generateMemory
        || (objectApprovalMode.currentIndex === 1) !== backend.autoAddAnalysisObjects
        || projectApprovalEdited
        || JSON.stringify(appearancePage.values()) !== originalAppearance)
    readonly property string query: search.text.trim().toLowerCase()
    readonly property bool narrow: width < 960
    // Keep the footer on the form's edges as the scroll view settles.
    readonly property int formInset: Math.max(narrow ? 24 : 48, Math.round((content.availableWidth - 720) / 2))
    readonly property var names: [qsTr("General"), qsTr("Appearance"), qsTr("System prompt"),
                                  qsTr("Memory"), qsTr("Archived conversations")]
    readonly property var descriptions: [
        qsTr("Manage the model, permissions and local paths."),
        qsTr("Choose a language, theme and font sizes."),
        promptDraft.description,
        qsTr("Choose what Harness remembers and shares across projects."),
        qsTr("Export, restore or permanently delete a conversation.")
    ]
    readonly property var archives: {
        const result = []
        for (const project of backend.projects) {
            for (const item of project.archived || []) {
                result.push({projectId: project.id, project: project.name, directory: project.directory,
                             id: item.id, title: item.title || qsTranslate("ProjectSidebar", "New conversation")})
            }
        }
        return result
    }
    function matches(index, keywords) {
        return !query || (names[index] + " " + descriptions[index] + " " + keywords).toLowerCase().includes(query)
    }
    function setWorkbenchPath(path) { guiField.text = path }
    function openPrompt(projectId, sessionId) {
        if (visible) return
        const target = {projectId: projectId}
        // The original conversation's ID is empty, not absent.
        if (sessionId !== undefined) target.sessionId = sessionId
        const snapshot = backend.promptSettingsFor(target)
        if (!snapshot?.projectId) return
        initialPrompt = {scope: sessionId === undefined ? 1 : 2, snapshot: snapshot}
        open()
    }
    onAboutToShow: {
        pendingAccess = ""
        search.clear()
        archiveFilter.clear()
        page = 0
        saveError = ""
        appearancePage.load()
        followUpChoice.currentIndex = appearance.preferences.followUp === "steer" ? 1 : 0
        originalAppearance = JSON.stringify(appearancePage.values())
        promptDraft.load(initialPrompt?.snapshot)
        if (initialPrompt) {
            page = promptTab.number
            promptDraft.choose(initialPrompt.scope)
            initialPrompt = null
        }
        autoCheckUpdates.checked = appWindow.updates.autoCheck
        updateChannel.currentIndex = appWindow.updates.channel === "nightly" ? 1 : 0
        sharingCheck.checked = backend.sharing
        useMemoryCheck.checked = backend.useMemory
        generateMemoryCheck.checked = backend.generateMemory
        objectApprovalMode.currentIndex = backend.autoAddAnalysisObjects ? 1 : 0
        const project = backend.activeProject
        approvalProject = project?.id && approvalModes.includes(project.objectApprovalMode)
                ? {id: project.id, name: project.name, directory: project.directory, mode: project.objectApprovalMode}
                : null
        projectApprovalMode.currentIndex = approvalProject ? approvalModes.indexOf(approvalProject.mode) : 0
        guiField.text = backend.guiPath
        content.scrollToStart()
    }
    onOpened: if (page === promptTab.number) promptDraft.focusEditor()
    onPageChanged: content.scrollToStart()
    Shortcut {
        sequence: "Ctrl+F"
        enabled: settings.visible && !promptDraft.picking && !settings.appWindow.activeFocusItem?.inputMethodComposing
        onActivated: {
            search.forceActiveFocus(Qt.ShortcutFocusReason)
            search.selectAll()
        }
    }
    function save() {
        if (promptDraft.invalidScope >= 0 || promptDraft.invalidTarget) {
            search.clear()
            page = promptTab.number
            promptDraft.validate()
            return
        }
        if (pendingAccess && pendingAccess !== backend.toolAccess && !backend.updateToolAccess(pendingAccess))
            return
        const autoAdd = objectApprovalMode.currentIndex === 1
        if (projectApprovalEdited) {
            if (!backend.updateProjectWorkspaceSettings(sharingCheck.checked, backend.lightTheme,
                    guiField.text, autoAdd, approvalProject.id, approvalModes[projectApprovalMode.currentIndex]))
                return
        } else if ((sharingCheck.checked !== backend.sharing || guiField.text !== backend.guiPath ||
                    autoAdd !== backend.autoAddAnalysisObjects) &&
                   !backend.updateWorkspaceSettings(sharingCheck.checked, backend.lightTheme, guiField.text, autoAdd)) {
            return
        }
        if ((useMemoryCheck.checked !== backend.useMemory || generateMemoryCheck.checked !== backend.generateMemory) &&
            !backend.updateMemorySettings(useMemoryCheck.checked, generateMemoryCheck.checked))
            return
        if (!promptDraft.save()) return
        saveError = appearance.save(Object.assign(appearancePage.values(), {followUp: settings.followUp}))
        if (saveError) return
        if (autoCheckUpdates.checked !== appWindow.updates.autoCheck)
            appWindow.updates.autoCheck = autoCheckUpdates.checked
        if (channelEdited)
            appWindow.updates.setChannel(selectedChannel)
        close()
    }

    // These lists have a fixed order. Replacing a translated ComboBox
    // model resets it to row zero, which can silently change a permission.
    component SettingsChoice: ChoiceField {
        required property var labels
        onLabelsChanged: {
            const index = currentIndex
            model = labels
            if (index >= 0) currentIndex = index
        }
    }
    component Caption: Label {
        textFormat: Text.PlainText
        color: Theme.secondary
        font.pointSize: Theme.smallPointSize
        wrapMode: Text.Wrap
        Layout.fillWidth: true
    }
    component Heading: Caption {
        color: Theme.emphasis
        font.pointSize: Theme.titlePointSize
        font.weight: Font.DemiBold
    }
    component Rule: Rectangle {
        implicitHeight: 1
        Layout.fillWidth: true
        color: Theme.sectionLine
    }
    component SearchBox: QueryField {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        implicitHeight: Theme.navigationHeight + 2
        font.pointSize: Theme.smallPointSize
        background: InputSurface {
            radius: height / 2
            paper: "transparent"
            focused: parent.activeFocus
            hovered: parent.hovered
        }
    }
    component SectionButton: ActionButton {
        required property int number
        property string keywords: ""
        Layout.fillWidth: true
        text: settings.names[number]
        implicitHeight: Theme.navigationHeight + Theme.spaceTiny
        leftPadding: 10
        rightPadding: 10
        font.weight: checked ? Font.DemiBold : Font.Normal
        checked: settings.page === number
        visible: settings.matches(number, keywords)
        onClicked: settings.page = number
        Layout.minimumWidth: 0
    }
    component Preference: RowLayout {
        id: option
        required property string title
        property string description: ""
        property alias checked: toggle.checked
        Layout.fillWidth: true
        spacing: Theme.spaceLarge
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 6
            Caption { text: option.title; color: Theme.text; font.pointSize: Theme.basePointSize }
            Caption { visible: !!text; text: option.description }
        }
        SettingsSwitch {
            id: toggle
            Layout.alignment: Qt.AlignTop
            Accessible.name: option.title
        }
    }

    contentItem: RowLayout {
        spacing: 0
        Rectangle {
            color: Theme.navigationSurface
            Layout.fillHeight: true
            // Shrink gradually rather than dropping a full label's worth of
            // space at the compact breakpoint. Leave most of the width to the form.
            Layout.preferredWidth: Math.max(214, Math.min(Theme.sidebarWidth, Math.round(settings.width * 0.30)))
            Layout.minimumWidth: Layout.preferredWidth
            Layout.maximumWidth: Layout.preferredWidth
            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.spaceSmall
                anchors.rightMargin: Theme.spaceSmall
                spacing: 6
                Item {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.topBarHeight
                    WindowDrag { anchors.fill: parent }
                    ActionButton {
                        glyph: "back"
                        text: qsTr("Workspace settings")
                        font.weight: Font.Medium
                        x: mirrored ? parent.width - width : 0
                        width: Math.min(implicitWidth, parent.width)
                        anchors.verticalCenter: parent.verticalCenter
                        onClicked: settings.close()
                    }
                }
                SearchBox {
                    id: search
                    objectName: "settingsSearch"
                    placeholderText: qsTr("Search settings")
                    readonly property var sections: [generalTab, appearanceTab, promptTab, memoryTab, archiveTab]
                        .filter(tab => tab.visible)
                    Keys.onPressed: event => {
                        if (inputMethodComposing || event.modifiers !== Qt.NoModifier
                                || (event.key !== Qt.Key_Up && event.key !== Qt.Key_Down)) return
                        event.accepted = true
                        const n = sections.length
                        if (!n) return
                        const down = event.key === Qt.Key_Down
                        const current = sections.findIndex(tab => tab.number === settings.page)
                        const i = current < 0 ? (down ? 0 : n - 1) : (current + (down ? 1 : -1) + n) % n
                        settings.page = sections[i].number
                    }
                    onAccepted: {
                        const chosen = sections.find(tab => tab.number === settings.page) ?? sections[0]
                        if (chosen) chosen.click()
                    }
                }
                ScrollPane {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: availableWidth
                    // Fixed-height tabs elide instead of wrapping. Match the
                    // search field until the list actually needs a scrollbar.
                    readonly property bool overflowing: contentHeight > availableHeight
                    leftPadding: mirrored && overflowing ? bar.width : 0
                    rightPadding: !mirrored && overflowing ? bar.width : 0
                    ColumnLayout {
                        width: parent.width
                        spacing: 2
                        Caption {
                            visible: generalTab.visible || appearanceTab.visible || promptTab.visible
                            text: qsTr("Application")
                            font.weight: Font.Medium
                            Layout.topMargin: 16
                            Layout.leftMargin: 8
                            Layout.bottomMargin: 4
                        }
                        SectionButton {
                            id: generalTab
                            objectName: "settingsGeneral"
                            number: 0
                            glyph: "options"
                            glyphColor: Theme.chrome("RowIconNavigation")
                            keywords: [modelLink.hint, toolLink.text, toolsLabel.text, accessLabel.text, accessChoice.choices.map(c => c.label).join(' '), permissionLabel.text, guiLabel.text, dataLabel.text,
                                       projectPermissionLabel.text, projectApprovalMode.labels.join(" "),
                                       followUpLabel.text, followUpChoice.labels.join(" "), "Enter",
                                       updatesLabel.text, autoCheckUpdates.title, channelLabel.text, updateChannel.labels.join(" "), updateCheck.text, "API"].join(" ")
                        }
                        SectionButton {
                            id: appearanceTab
                            objectName: "settingsAppearance"
                            number: 1
                            glyph: "sun"
                            glyphColor: Theme.chrome("RowIconSearch")
                            keywords: [qsTranslate("AppearanceSettings", "Language"), qsTranslate("AppearanceSettings", "Theme"),
                                       qsTranslate("AppearanceSettings", "Interface font size"),
                                       qsTranslate("AppearanceSettings", "Conversation font size"),
                                       qsTranslate("AppearanceSettings", "Code font size")].join(" ")
                        }
                        SectionButton {
                            id: promptTab
                            objectName: "settingsPrompt"
                            number: 2
                            glyph: "quote"
                            glyphColor: Theme.chrome("RowIconList")
                            keywords: promptDraft.keywords
                            onClicked: promptDraft.focusEditor()
                        }
                        Caption {
                            visible: memoryTab.visible || archiveTab.visible
                            text: qsTr("Data")
                            font.weight: Font.Medium
                            Layout.topMargin: 18
                            Layout.leftMargin: 8
                            Layout.bottomMargin: 4
                        }
                        SectionButton {
                            id: memoryTab
                            objectName: "settingsMemory"
                            number: 3
                            glyph: "bookmark"
                            glyphColor: Theme.chrome("RowIconTransform")
                            keywords: [sharingCheck.title, useMemoryCheck.title, generateMemoryCheck.title].join(" ")
                        }
                        SectionButton {
                            id: archiveTab
                            objectName: "settingsArchive"
                            number: 4
                            glyph: "archive"
                            glyphColor: Theme.chrome("RowIconLibrary")
                        }
                        Caption {
                            Layout.topMargin: 16
                            Layout.leftMargin: 8
                            visible: search.sections.length === 0
                            text: qsTr("No matches")
                        }
                    }
                }
            }
        }
        Rectangle { Layout.fillHeight: true; Layout.preferredWidth: 1; color: Theme.navigationLine }
        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.fillHeight: true
            spacing: 0
            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: Theme.topBarHeight
                WindowDrag { anchors.fill: parent }
                RowLayout {
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    spacing: 0
                    WindowControl { kind: "minimize"; frame: settings.frame; appWindow: settings.appWindow; Layout.fillHeight: true }
                    WindowControl { kind: "maximize"; frame: settings.frame; appWindow: settings.appWindow; Layout.fillHeight: true }
                    WindowControl { kind: "close"; frame: settings.frame; appWindow: settings.appWindow; Layout.fillHeight: true }
                }
            }
            FormScrollView {
                id: content
                horizontalInset: 0
                onContentHeightChanged: if (promptDraft.focused) Qt.callLater(promptDraft.reveal)
                onAvailableHeightChanged: if (promptDraft.focused) Qt.callLater(promptDraft.reveal)
                // The form already leaves a margin for the thumb. Keep its
                // fields aligned with the fixed footer in both directions.
                leftPadding: 0
                rightPadding: 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: 0
                contentWidth: availableWidth
                // Scroll a focused draft by whole sections at large text sizes.
                // Keep the introduction when it fits, then the scope, then the editor.
                contentHeight: {
                    const natural = form.implicitHeight
                    if (!promptDraft.visible) return natural
                    if (natural <= availableHeight) return availableHeight
                    const withScope = availableHeight + scope.y
                    if (natural <= withScope) return withScope
                    return Math.max(natural, availableHeight + intro.implicitHeight
                                    + form.spacing + intro.Layout.bottomMargin + promptDraft.focusOffset)
                }
                clip: true
                ColumnLayout {
                    id: form
                    width: content.availableWidth - 2 * settings.formInset
                    height: content.contentHeight
                    x: settings.formInset
                    spacing: Theme.spaceMedium
                    ColumnLayout {
                        id: intro
                        Layout.fillWidth: true
                        Layout.topMargin: Theme.spaceSmall
                        Layout.bottomMargin: settings.page === promptTab.number ? Theme.spaceSmall : Theme.spaceLarge
                        spacing: Theme.spaceSmall
                        Heading {
                            text: settings.names[settings.page]
                            font.pointSize: Theme.basePointSize * 1.55
                        }
                        Caption {
                            id: scope
                            text: settings.descriptions[settings.page]
                            font.pointSize: Theme.basePointSize
                        }
                    }
                    ColumnLayout {
                        visible: settings.page === 0
                        Layout.fillWidth: true
                        spacing: Theme.spaceMedium
                        Heading { text: qsTranslate("ModelSettings", "Model and analysis settings") }
                        Rule {}
                        RowLayout {
                            Layout.fillWidth: true
                            Caption {
                                color: Theme.text
                                font.pointSize: Theme.basePointSize
                                text: settings.backend.modelSettings.model || qsTranslate("Conversation", "Not configured")
                            }
                            ActionButton {
                                id: modelLink
                                glyph: "options"
                                glyphColor: Theme.activityInk
                                text: qsTranslate("Conversation", "Configure model…")
                                hint: qsTr("Model and analysis settings…")
                                Layout.maximumWidth: content.availableWidth * 0.58
                                onClicked: settings.openModel()
                            }
                        }
                        Rule {}
                        RowLayout {
                            Layout.fillWidth: true
                            Caption {
                                id: followUpLabel
                                text: qsTr("Enter while a task is running")
                                color: Theme.text
                                font.pointSize: Theme.basePointSize
                            }
                            SettingsChoice {
                                id: followUpChoice
                                objectName: "settingsFollowUp"
                                Accessible.name: followUpLabel.text
                                labels: [qsTranslate("Conversation", "Queue for the next round"),
                                         qsTranslate("Conversation", "Add to the current task")]
                                Layout.preferredWidth: objectApprovalMode.menuWidth
                                popup.x: mirrored ? 0 : width - popup.width
                            }
                        }
                        Rule {}
                        RowLayout {
                            Layout.fillWidth: true
                            Caption {
                                id: toolsLabel
                                color: Theme.text
                                font.pointSize: Theme.basePointSize
                                text: qsTranslate("ToolCenter", "MCP server") + " · " + qsTranslate("ToolCenter", "Process plugin")
                            }
                            ActionButton {
                                id: toolLink
                                glyphColor: Theme.activityInk
                                objectName: "settingsToolCenter"
                                glyph: "link"
                                text: qsTr("Tool Center…")
                                Layout.maximumWidth: content.availableWidth * 0.58
                                onClicked: settings.openToolCenter()
                            }
                        }
                        Rule {}
                        RowLayout {
                            visible: accessChoice.selected >= 0
                            Layout.fillWidth: true
                            spacing: Theme.spaceMedium
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: Theme.spaceTiny
                                Caption {
                                    id: accessLabel
                                    text: qsTranslate("ToolAccessButton", "Tool access · All chats")
                                    color: Theme.text
                                    font.pointSize: Theme.basePointSize
                                }
                                Caption {
                                    text: accessChoice.choices[accessChoice.selected]?.detail || ""
                                }
                            }
                            ToolAccessButton {
                                id: accessChoice
                                mode: settings.pendingAccess || settings.backend.toolAccess || ""
                                Layout.preferredWidth: objectApprovalMode.menuWidth
                                onChosen: value => settings.pendingAccess = value
                            }
                        }
                        Rule { visible: accessChoice.selected >= 0 }
                        RowLayout {
                            Layout.fillWidth: true
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: Theme.spaceTiny
                                Caption {
                                    id: permissionLabel
                                    text: qsTr("Analysis objects added by AI")
                                    color: Theme.text
                                    font.pointSize: Theme.basePointSize
                                }
                                Caption { visible: !!settings.approvalProject; text: qsTr("Workspace default") }
                            }
                            SettingsChoice {
                                id: objectApprovalMode
                                objectName: "settingsObjectApproval"
                                labels: [qsTr("Require approval each time"), qsTr("Allow automatically")]
                                readonly property real menuWidth: Math.min(Math.max(fittingWidth, accessChoice.implicitWidth,
                                                                           followUpChoice.fittingWidth, projectApprovalMode.fittingWidth),
                                                                           content.availableWidth * 0.48)
                                Layout.preferredWidth: menuWidth
                                popup.x: mirrored ? 0 : width - popup.width
                                Accessible.name: permissionLabel.text
                            }
                        }
                        RowLayout {
                            visible: !!settings.approvalProject
                            Layout.fillWidth: true
                            Caption {
                                id: projectPermissionLabel
                                text: settings.approvalProject ? qsTr("This project: %1").arg(settings.approvalProject.name) : ""
                                color: Theme.text
                                font.pointSize: Theme.basePointSize
                                Layout.minimumWidth: 0
                                maximumLineCount: 2
                                elide: Text.ElideMiddle
                                HoverHandler { id: approvalProjectHover }
                                ThemedToolTip {
                                    visible: approvalProjectHover.hovered
                                    text: settings.approvalProject?.directory || ""
                                }
                            }
                            SettingsChoice {
                                id: projectApprovalMode
                                objectName: "settingsProjectObjectApproval"
                                labels: [qsTr("Use workspace default"), qsTr("Require approval each time"),
                                         qsTr("Allow automatically"), qsTr("Decline automatically")]
                                Layout.preferredWidth: objectApprovalMode.menuWidth
                                popup.x: mirrored ? 0 : width - popup.width
                                Accessible.name: permissionLabel.text + " · " + projectPermissionLabel.text
                            }
                        }
                        Heading { text: qsTr("Local paths"); Layout.topMargin: Theme.spaceLarge }
                        Rule {}
                        ColumnLayout {
                            spacing: 8
                            Layout.fillWidth: true
                            Caption { id: guiLabel; text: qsTr("NeverD workbench executable"); color: Theme.text; font.pointSize: Theme.basePointSize }
                            RowLayout {
                                Layout.fillWidth: true
                                Field { id: guiField; placeholderText: qsTr("Leave empty to search the adjacent directory and PATH"); Layout.fillWidth: true; Layout.minimumWidth: 0 }
                                ActionButton { glyph: "open"; glyphColor: Theme.folderInk; hint: qsTr("Choose executable…"); onClicked: settings.chooseWorkbench() }
                            }
                        }
                        Rule {}
                        ColumnLayout {
                            spacing: 6
                            Layout.fillWidth: true
                            Caption { id: dataLabel; text: qsTr("Global data directory"); color: Theme.text; font.pointSize: Theme.basePointSize }
                            Caption { text: settings.backend.dataDirectory; wrapMode: Text.Wrap }
                        }
                        Heading { id: updatesLabel; text: qsTr("Updates"); Layout.topMargin: Theme.spaceLarge }
                        Rule {}
                        Preference {
                            id: autoCheckUpdates
                            objectName: "settingsAutoCheckUpdates"
                            title: qsTr("Check for updates on startup")
                            description: qsTr("Check only; NeverD never downloads an update in the background.")
                        }
                        Rule {}
                        RowLayout {
                            Layout.fillWidth: true
                            Caption {
                                id: channelLabel
                                text: qsTr("Update channel")
                                color: Theme.text
                                font.pointSize: Theme.basePointSize
                            }
                            SettingsChoice {
                                id: updateChannel
                                objectName: "settingsUpdateChannel"
                                labels: [qsTr("Stable"), qsTr("Nightly")]
                                enabled: !settings.appWindow.updates.busy
                            }
                        }
                        Rule {}
                        RowLayout {
                            Layout.fillWidth: true
                            Caption {
                                text: qsTr("Current version: %1").arg(settings.appWindow.updates.currentReleaseId)
                                color: Theme.text
                                font.pointSize: Theme.basePointSize
                            }
                            ActionButton {
                                id: updateCheck
                                objectName: "settingsCheckUpdates"
                                glyph: "sync"
                                glyphColor: Theme.workspaceInk(glyph)
                                text: qsTr("Check for Updates…")
                                enabled: !settings.appWindow.updates.busy && !settings.channelEdited
                                hint: settings.channelEdited ? qsTr("Save settings") : text
                                onClicked: settings.checkUpdates()
                            }
                        }
                    }
                    AppearanceSettings {
                        id: appearancePage
                        visible: settings.page === 1
                        Layout.fillWidth: true
                    }
                    PromptSettings {
                        id: promptDraft
                        visible: settings.page === promptTab.number
                        backend: settings.backend
                        outer: content
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                    }
                    ColumnLayout {
                        visible: settings.page === memoryTab.number
                        Layout.fillWidth: true
                        spacing: Theme.spaceLarge
                        Preference {
                            id: useMemoryCheck
                            title: qsTr("Recall saved memory during analysis")
                        }
                        Rule {}
                        Preference {
                            id: generateMemoryCheck
                            title: qsTr("Organize long-term memory automatically when idle")
                            description: qsTr("Organizing uses the current model and incurs additional API usage. It processes only completed exchanges and their evidence references, and pauses when a new analysis starts. Turning off recall does not delete saved memory.")
                        }
                        Rule {}
                        Preference {
                            id: sharingCheck
                            title: qsTr("Share analysis object memory across projects")
                            description: qsTr("Reads object memory from other registered projects by file fingerprint. Project conversations stay separate, and memory from other projects is read-only.")
                        }
                    }
                    ColumnLayout {
                        visible: settings.page === archiveTab.number
                        Layout.fillWidth: true
                        spacing: 14
                        SearchBox {
                            id: archiveFilter
                            objectName: "archiveSearch"
                            visible: settings.archives.length > 0
                            placeholderText: qsTr("Search by conversation or project")
                        }
                        Repeater {
                            id: results
                            model: {
                                const filter = archiveFilter.text.trim().toLowerCase()
                                return settings.archives.filter(item => (item.project + " " + item.title).toLowerCase().includes(filter))
                            }
                            delegate: ColumnLayout {
                                id: entry
                                required property var modelData
                                Layout.fillWidth: true
                                spacing: 12
                                Rule {}
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 5
                                        Heading { text: entry.modelData.title; font.pointSize: Theme.basePointSize }
                                        Caption {
                                            text: entry.modelData.project + "   ·   " + entry.modelData.directory
                                            wrapMode: Text.NoWrap
                                            elide: Text.ElideMiddle
                                            Layout.minimumWidth: 0
                                        }
                                    }
                                    ActionButton {
                                        objectName: "restoreConversation"
                                        glyph: "refresh"
                                        glyphColor: Theme.chrome("RowIconList")
                                        hint: qsTr("Restore conversation")
                                        text: settings.narrow ? "" : hint
                                        onClicked: settings.backend.restoreSession(entry.modelData.projectId, entry.modelData.id)
                                    }
                                    ActionButton {
                                        objectName: "exportConversation"
                                        glyph: "file_produce"
                                        hint: qsTranslate("Main", "Export conversation…")
                                        onClicked: settings.exportRequested(entry.modelData.projectId, entry.modelData.id)
                                    }
                                    ActionButton {
                                        objectName: "deleteConversation"
                                        glyph: "trash"
                                        glyphColor: Theme.workspaceInk(glyph)
                                        hint: qsTranslate("Main", "Delete conversation…")
                                        onClicked: settings.deleteRequested(entry.modelData.projectId, entry.modelData.id, entry.modelData.title)
                                    }
                                }
                            }
                        }
                        PaneHint {
                            Layout.fillWidth: true
                            Layout.topMargin: Theme.spaceLarge
                            visible: results.count === 0
                            glyph: settings.archives.length ? "search" : "archive"
                            ink: settings.archives.length ? Theme.secondary : archiveTab.glyphColor
                            text: settings.archives.length ? qsTr("No matches") : qsTr("No archived conversations")
                        }
                    }
                    Item { Layout.preferredHeight: settings.page === promptTab.number ? Theme.spaceSmall : Theme.spaceLarge }
                }
            }
            ColumnLayout {
                visible: settings.page !== archiveTab.number || settings.edited || settings.saveError.length > 0
                Layout.fillWidth: true
                Layout.leftMargin: settings.formInset
                Layout.rightMargin: settings.formInset
                Layout.bottomMargin: Theme.spaceLarge
                spacing: Theme.spaceMedium
                Rule {}
                Caption {
                    visible: text.length > 0
                    text: settings.saveError
                    color: Theme.error
                }
                GridLayout {
                    id: footer
                    Layout.fillWidth: true
                    columnSpacing: Theme.spaceSmall
                    rowSpacing: Theme.spaceSmall
                    // Give a translated draft count its own row rather than
                    // squeezing it between the two actions at large type.
                    columns: unsaved.visible && width < unsaved.implicitWidth + buttons.implicitWidth + columnSpacing ? 1 : 2
                    ActionButton {
                        id: restoreAppearance
                        objectName: "restoreWorkspaceDefaults"
                        visible: settings.page === appearanceTab.number
                        Layout.maximumWidth: content.availableWidth * 0.35
                        text: qsTr("Restore defaults")
                        quiet: true
                        onClicked: appearancePage.restoreDefaults()
                    }
                    Caption {
                        id: unsaved
                        Layout.minimumWidth: 0
                        visible: settings.page === promptTab.number && promptDraft.editCount > Number(promptDraft.current.edited)
                        text: qsTr("Unsaved prompts: %1").arg(promptDraft.editCount)
                    }
                    Item {
                        visible: !restoreAppearance.visible && !unsaved.visible
                        Layout.fillWidth: true
                    }
                    RowLayout {
                        id: buttons
                        Layout.alignment: Qt.AlignRight
                        spacing: Theme.spaceSmall
                        ActionButton {
                            id: cancelButton
                            objectName: "cancelWorkspaceSettings"
                            compactFace: true
                            text: qsTr("Cancel")
                            onClicked: settings.close()
                        }
                        ActionButton {
                            objectName: "saveWorkspaceSettings"
                            compactFace: true
                            hint: qsTr("Save settings")
                            text: footer.width >= cancelButton.implicitWidth + Theme.baseMetrics.advanceWidth(hint)
                                  + 2 * Theme.compactPushPadding + buttons.spacing + footer.columnSpacing
                                  ? hint : qsTranslate("ModelSettings", "Save")
                            enabled: !promptDraft.composing && (!settings.channelEdited || !settings.appWindow.updates.busy)
                            primary: true
                            onClicked: settings.save()
                        }
                    }
                }
            }
        }
    }
}
