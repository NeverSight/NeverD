pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness
import "ConversationTitles.js" as Titles

// A separate editor per scope keeps selection, scroll position and undo local.
// Only Save sends a patch. The workspace supplies the initial selection,
// but the editor owns its target and never navigates the main conversation.
ColumnLayout {
    id: page
    required property var backend
    required property ScrollPane outer
    spacing: Theme.spaceSmall

    property var snapshot: ({})
    property var parked: []
    property var lastSession: new Map()
    property int scope: 0
    property bool previewing: false
    readonly property var names: [qsTr("Global"), qsTr("Project"), qsTr("Conversation")]
    readonly property var drafts: [globalDraft, projectDraft, sessionDraft]
    readonly property var current: drafts[scope]
    readonly property bool hasProject: !!snapshot.projectId
    readonly property int editCount: parked.length + Number(globalDraft.edited)
                                     + Number(projectDraft.edited) + Number(sessionDraft.edited)
    readonly property bool edited: editCount > 0
    readonly property bool composing: current.editor.inputMethodComposing
    readonly property bool focused: current.editor.activeFocus
    readonly property bool picking: projectPicker.picking || sessionPicker.picking
    readonly property int invalidScope: globalDraft.invalid ? 0 : projectDraft.invalid ? 1 : sessionDraft.invalid ? 2 : -1
    readonly property var invalidTarget: parked.find(entry => entry.replace && !entry.text.trim())
    readonly property string keywords: names.join(" ") + " " + qsTr("Additional instructions")
                                       + " " + qsTr("Replace built-in prompt") + " " + qsTr("Restore defaults")
    readonly property var projects: visible && hasProject ? backend.projects : []
    readonly property var sessions: projects.find(project => project.id === snapshot.projectId)?.sessions ?? []
    readonly property bool multiple: scope > 0 && hasProject && (projects.length > 1 || (scope === 2 && sessions.length > 1))
    readonly property bool showTargets: !previewing && multiple
    readonly property string target: scope === 0 ? qsTr("All projects")
                                    : scope === 1 ? projectPicker.text
                                    : multiple ? projectPicker.text + " / " + sessionPicker.text : sessionPicker.text
    readonly property string description: {
        if (current.replace)
            return qsTr("Replaces the built-in prompt and any inherited instructions. Tool permissions stay the same.")
        if (scope === 2)
            return qsTr("Added after the project instructions for this conversation only. Side chats use the project settings.")
        if (scope === 1)
            return qsTr("Added after the global instructions for this project, including its side chats.")
        return qsTr("Added to the built-in prompt for all projects, starting with the next request.")
    }
    function load(initial) {
        previewing = false
        scope = 0
        focusOffset = 0
        parked = []
        lastSession = new Map()
        snapshot = initial ?? backend.promptSettings()
        globalDraft.load(snapshot.global)
        projectDraft.load(snapshot.project)
        sessionDraft.load(snapshot.session)
    }
    // Keep only changed off-screen layers, not one live text area or a copy
    // of every prompt in the workspace. Preserve whitespace while editing.
    function edits(includeProject) {
        const result = parked.slice()
        if (includeProject && projectDraft.edited)
            result.push(projectDraft.capture(snapshot.projectId))
        if (sessionDraft.edited)
            result.push(sessionDraft.capture(snapshot.projectId, snapshot.sessionId))
        return result
    }
    function selectTarget(projectId, sessionId) {
        if (composing) return false
        const changingProject = projectId !== snapshot.projectId
        if (!changingProject && (sessionId === undefined || sessionId === snapshot.sessionId)) return true
        const request = {projectId: projectId}
        const wanted = sessionId ?? lastSession.get(projectId)
        if (wanted !== undefined) request.sessionId = wanted
        const next = backend.promptSettingsFor(request)
        if (!next?.projectId) return false

        const pending = edits(changingProject)
        function take(id) {
            const index = pending.findIndex(item => item.projectId === next.projectId && item.sessionId === id)
            return index < 0 ? null : pending.splice(index, 1)[0]
        }
        lastSession.set(snapshot.projectId, snapshot.sessionId)
        snapshot = next
        if (changingProject) projectDraft.load(next.project, take(undefined))
        sessionDraft.load(next.session, take(next.sessionId))
        parked = pending
        return true
    }
    function validate() {
        if (invalidScope < 0 && invalidTarget && !selectTarget(invalidTarget.projectId, invalidTarget.sessionId))
            return false
        if (invalidScope < 0) return true
        choose(invalidScope)
        focusEditor()
        return false
    }
    function save() {
        if (!edited) return true
        const patch = {}
        if (globalDraft.edited) patch.global = globalDraft.value()
        const pending = edits(true)
        if (pending.length) {
            // Qt converts ordinary JS objects to nested QVariantMaps.
            patch.targets = {}
            for (const entry of pending) {
                const group = patch.targets[entry.projectId] || (patch.targets[entry.projectId] = {})
                const value = {text: entry.text.trim(), replace: entry.replace}
                if (entry.sessionId === undefined) group.project = value
                else {
                    if (!group.sessions) group.sessions = {}
                    group.sessions[entry.sessionId] = value
                }
            }
        }
        if (!backend.updatePromptSettings(patch)) return false
        parked = []
        for (const draft of drafts) draft.saved = draft.value()
        return true
    }
    function choose(index) {
        scope = index
        previewing = false
    }
    function focusEditor() {
        previewing = false
        current.editor.forceActiveFocus(Qt.OtherFocusReason)
    }
    // Measure after layout. Reading child geometry directly in the outer
    // height binding would make the form depend on its own layout.
    property real focusOffset: 0
    function reveal() {
        if (!focused) return
        const view = outer.contentItem
        // Keep the scope or at least its override row above the editor
        // whenever the disclosure still fits below it.
        focusOffset = implicitHeight <= view.height ? 0
            : scopeOptions.columns === 1 && implicitHeight - mode.y <= view.height ? mode.y : paper.y
        const end = Math.max(0, view.contentHeight - view.height)
        view.contentY = view.originY + Math.min(y + focusOffset, end)
    }
    function togglePreview() {
        if (previewing) {
            focusEditor()
            return
        }
        // Preview the user's layers, not a fabricated static version of the
        // runtime's changing context, memory and non-editable tool rules.
        let sources = [qsTr("Built-in")]
        let parts = []
        for (let i = 0; i <= scope; ++i) {
            const entry = drafts[i].value()
            if (entry.replace) {
                sources = []
                parts = []
            }
            if (entry.text) {
                sources.push(names[i])
                parts.push(entry.text)
            }
        }
        preview.sources = sources.join("  +  ")
        preview.text = parts.join("\n\n")
        preview.cursorPosition = 0
        previewing = true
        preview.forceActiveFocus(Qt.OtherFocusReason)
    }

    component ScopeTab: ActionButton {
        required property int number
        text: page.names[number]
        enabled: !page.composing && (!number || page.hasProject)
        checked: page.scope === number
        quiet: true
        font.weight: checked ? Font.DemiBold : Font.Normal
        implicitHeight: Theme.navigationHeight
        Accessible.role: Accessible.PageTab
        onClicked: page.choose(number)
    }
    GridLayout {
        id: scopeOptions
        Layout.fillWidth: true
        Layout.bottomMargin: Theme.spaceTiny
        columnSpacing: Theme.spaceMedium
        rowSpacing: Theme.spaceSmall
        columns: width >= scopes.implicitWidth + mode.implicitWidth + columnSpacing ? 2 : 1
        Rectangle {
            id: scopes
            Layout.alignment: Qt.AlignLeft
            implicitWidth: tabs.implicitWidth + 6
            implicitHeight: tabs.implicitHeight + 6
            visible: implicitWidth <= parent.width
            radius: Theme.controlRadius + 2
            color: Theme.navigationSurface
            Row {
                id: tabs
                anchors.centerIn: parent
                spacing: 2
                ScopeTab { objectName: "promptScopeGlobal"; number: 0 }
                ScopeTab { objectName: "promptScopeProject"; number: 1 }
                ScopeTab { objectName: "promptScopeSession"; number: 2 }
            }
        }
        ChoiceField {
            visible: !scopes.visible
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Accessible.name: qsTr("Scope")
            model: page.hasProject ? page.names : [page.names[0]]
            currentIndex: page.scope
            enabled: !page.composing && page.hasProject
            onActivated: index => page.choose(index)
        }
        RowLayout {
            id: mode
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            Label {
                id: modeLabel
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                horizontalAlignment: Text.AlignRight
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: page.current.replace ? Theme.emphasis : Theme.secondary
                text: page.scope ? qsTr("Replace inherited prompt") : qsTr("Replace built-in prompt")
                TapHandler { enabled: replaceSwitch.enabled; onTapped: page.current.replace = !page.current.replace }
            }
            SettingsSwitch {
                id: replaceSwitch
                objectName: "replacePrompt"
                checked: page.current.replace
                enabled: !page.composing && !page.previewing
                Accessible.name: modeLabel.text
                onToggled: page.current.replace = checked
            }
        }
    }

    ComposerSurface {
        id: paper
        objectName: "promptPaper"
        editor: page.previewing ? preview : page.current.editor
        hovered: editor.hovered
        radius: Theme.radius
        Layout.fillWidth: true
        Layout.fillHeight: true
        implicitHeight: draftLayout.implicitHeight
        ColumnLayout {
            id: draftLayout
            anchors.fill: parent
            spacing: Theme.spaceTiny
            RowLayout {
                Layout.fillWidth: true
                Layout.minimumHeight: Theme.rowHeight
                Layout.leftMargin: page.showTargets && projectPicker.selectable ? Theme.spaceSmall : Theme.spaceMedium
                Layout.rightMargin: Theme.spaceSmall
                Layout.topMargin: Theme.spaceSmall
                spacing: Theme.spaceSmall
                Label {
                    id: title
                    visible: !page.showTargets
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: page.previewing ? preview.sources : page.target
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: Theme.emphasis
                    font.weight: Font.DemiBold
                    TapHandler { onTapped: paper.editor.forceActiveFocus(Qt.MouseFocusReason) }
                    HoverHandler { id: titleHover }
                    ThemedToolTip { visible: titleHover.hovered && title.truncated; text: title.text }
                }
                Label {
                    id: previewTarget
                    visible: page.previewing && page.multiple
                    Layout.maximumWidth: parent.width * 0.46
                    Layout.rightMargin: Theme.spaceSmall
                    text: page.target
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    color: Theme.secondary
                    font.pointSize: Theme.smallPointSize
                    HoverHandler { id: previewHover }
                    ThemedToolTip { visible: previewHover.hovered && previewTarget.truncated; text: previewTarget.text }
                }
                RowLayout {
                    id: trail
                    visible: page.showTargets
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: Theme.spaceTiny
                    PromptTarget {
                        id: projectPicker
                        viewport: page.outer
                        objectName: "promptProjectPicker"
                        Layout.fillWidth: true
                        Layout.minimumWidth: Math.min(implicitWidth, trail.width * 0.28)
                        Layout.maximumWidth: implicitWidth
                        contextual: page.scope === 2
                        enabled: !page.composing
                        scopeName: page.names[1]
                        placeholder: qsTr("Search projects")
                        selectedId: page.snapshot.projectId ?? ""
                        fallback: page.snapshot.projectName ?? ""
                        choices: {
                            const seen = new Set()
                            const repeated = new Set()
                            for (const project of page.projects) {
                                if (seen.has(project.name)) repeated.add(project.name)
                                seen.add(project.name)
                            }
                            return page.projects.map((project, index) => ({
                                id: project.id, detail: repeated.has(project.name) ? project.directory : "",
                                title: project.name + (repeated.has(project.name) ? "  ·  #" + (index + 1) : "")
                            }))
                        }
                        onPicked: key => {
                            if (page.selectTarget(key)) page.focusEditor()
                        }
                    }
                    Label {
                        visible: sessionPicker.visible
                        textFormat: Text.PlainText
                        text: "/"
                        color: Theme.quiet
                    }
                    PromptTarget {
                        id: sessionPicker
                        viewport: page.outer
                        objectName: "promptSessionPicker"
                        visible: page.scope === 2
                        Layout.fillWidth: true
                        Layout.minimumWidth: Math.min(implicitWidth, trail.width * 0.38)
                        Layout.maximumWidth: implicitWidth
                        enabled: !page.composing
                        scopeName: page.names[2]
                        placeholder: qsTr("Search conversations")
                        selectedId: page.snapshot.sessionId ?? ""
                        fallback: page.snapshot.sessionTitle || qsTranslate("ProjectSidebar", "New conversation")
                        choices: Titles.choices(page.sessions).map(item => ({
                            id: item.session.id, title: item.title + item.qualifier, detail: ""
                        }))
                        onPicked: key => {
                            if (page.selectTarget(page.snapshot.projectId, key)) page.focusEditor()
                        }
                    }
                    Item { Layout.fillWidth: true; Layout.preferredWidth: 0 }
                }
                ActionButton {
                    objectName: "restorePromptInstructions"
                    visible: !page.previewing
                    enabled: !page.composing && (page.current.replace || page.current.editor.length > 0)
                    glyph: "discard"
                    glyphSize: Theme.iconSize - 2
                    font.pointSize: Theme.smallPointSize
                    hint: qsTr("Restore defaults")
                    text: parent.width >= Theme.baseMetrics.advanceWidth(hint) + Theme.iconSize
                          + Theme.baseMetrics.averageCharacterWidth * (trail.visible && sessionPicker.visible ? 26 : 13)
                          + 3 * Theme.spaceMedium ? hint : ""
                    onClicked: page.current.restore()
                }
            }
            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                // Leave room for a wrapped scope row at the largest text size.
                Layout.preferredHeight: Math.ceil(2 * Theme.baseMetrics.height) + Theme.spaceMedium
                currentIndex: page.previewing ? 3 : page.scope
                Draft { id: globalDraft }
                Draft { id: projectDraft }
                Draft { id: sessionDraft }
                ScrollPane {
                    wheelInput.outerWheel: page.outer.wheelInput
                    PromptText {
                        id: preview
                        objectName: "promptPreview"
                        property string sources: ""
                        readOnly: true
                        placeholderText: qsTr("Using the built-in prompt without additional instructions.")
                    }
                }
            }
        }
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spaceSmall
        Label {
            id: disclosure
            objectName: "promptDisclosure"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: page.current.invalid ? Theme.error : Theme.secondary
            font.pointSize: Theme.smallPointSize
            text: page.current.invalid ? qsTr("Enter a replacement prompt or restore defaults.")
                                       : qsTr("The model receives this text. Do not include passwords or API keys.")
        }
        ActionButton {
            objectName: "previewPrompt"
            quiet: true
            enabled: !page.composing && (page.invalidScope < 0 || page.invalidScope > page.scope)
            text: page.previewing ? qsTr("Back to editing") : qsTr("Preview")
            font.pointSize: Theme.smallPointSize
            Layout.maximumWidth: page.width * 0.36
            onClicked: page.togglePreview()
        }
    }

    component PromptText: TextArea {
        id: field
        Accessible.name: title.text
        Accessible.description: disclosure.text
        ContextMenu.menu: EditMenu { editor: field }
        placeholderTextColor: Theme.quiet
        color: Theme.text
        selectionColor: Theme.passageSelection
        selectedTextColor: Theme.passageSelectionText
        font.pointSize: Theme.basePointSize
        textFormat: TextEdit.PlainText
        wrapMode: TextEdit.Wrap
        selectByMouse: true
        leftPadding: Theme.spaceMedium
        rightPadding: Theme.spaceMedium
        topPadding: Theme.spaceTiny
        bottomPadding: Theme.spaceMedium
        background: null
    }

    component Draft: ScrollPane {
        id: draft
        property alias editor: input
        property var saved: ({text: "", replace: false})
        property bool replace: false
        property string resetText: ""
        readonly property bool edited: input.text !== saved.text || replace !== saved.replace
        readonly property bool invalid: replace && !input.text.trim()
        wheelInput.outerWheel: page.outer.wheelInput
        function capture(projectId, sessionId) {
            return {projectId: projectId, sessionId: sessionId, text: input.text,
                    replace: replace, cursor: input.cursorPosition}
        }
        function load(entry, pending = null) {
            saved = entry || {text: "", replace: false}
            resetText = ""
            replace = pending?.replace ?? saved.replace
            // clear() is undoable, and Qt ignores an assignment of identical
            // text. Force a distinct assignment only when the old document
            // has history, so Undo/Redo cannot cross targets or dialog visits.
            const text = pending?.text ?? saved.text
            if (input.text === text && (input.canUndo || input.canRedo))
                input.text = text.length ? "" : " "
            input.text = text
            input.cursorPosition = pending?.cursor ?? 0
            scrollToStart()
        }
        function value() {
            return {text: input.text.trim(), replace: replace}
        }
        function restore() {
            const previous = replace ? input.text : ""
            replace = false
            input.remove(0, input.length)
            resetText = previous
            page.focusEditor()
        }
        PromptText {
            id: input
            objectName: "additionalInstructions"
            placeholderText: draft.replace ? qsTr("Describe the role, language and response format.")
                                          : qsTr("Example: Start with the conclusion, then cite file names and addresses.")
            onActiveFocusChanged: if (activeFocus) Qt.callLater(page.reveal)
            onTextChanged: {
                if (draft.resetText && text) {
                    if (text === draft.resetText) draft.replace = true
                    draft.resetText = ""
                }
            }
        }
    }
}
