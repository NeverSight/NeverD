pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

SheetDialog {
    id: dialog
    objectName: "toolCenter"
    required property var backend
    property var providers: []
    property string gateway: ""
    property string problem: ""
    property string registration: ""
    property var clients: []
    property var probe: ({})
    property var testing: ({})
    property var historyClient: ({})
    property var historyData: ({})
    readonly property var versions: historyData.versions || []
    property string historyAction: ""
    property var preview: ({})
    readonly property bool canRestore: preview.registration === "preview" && !!preview.revision
    property int probeId: 0
    readonly property var discovered: probe.scope === "timeout" ? [] : (probe.tools || [])
    property string page: "list"
    property string removing: ""
    readonly property bool adding: page === "mcp" || page === "plugin"

    modal: true
    closePolicy: overview.encryptionRequest ? Popup.NoAutoClose : Popup.CloseOnEscape
    width: Math.min(720, parent.width - 48)
    // Fit empty lists and short forms to their actions. Long lists and argument
    // editors scroll within the usual cap, leaving the footer accessible.
    readonly property bool emptyList: page === "list" && !providers.length && !problem
    readonly property bool shortBackup: page === "backups"
        && (overview.protecting || (overview.browsing && !overview.clients.length))
    height: Math.min(560, parent.height - 48, adding || emptyList || shortBackup ? implicitHeight : 560)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; color: Theme.background }
    header: SheetHeading {
        ink: dialog.page === "backups" ? Theme.draftInk
           : dialog.page === "plugin" || dialog.page === "gateway" ? Theme.workbenchInk : Theme.activityInk
        glyph: dialog.page === "backups" ? "archive" : dialog.page === "history" ? "clock"
             : dialog.page === "plugin" ? "extensions" : dialog.page === "mcp" ? "options"
             : dialog.page === "probe" ? "sync" : dialog.page === "gateway" ? "link" : "settings"
        text: dialog.page === "mcp" ? qsTr("Add MCP server")
            : dialog.page === "plugin" ? qsTr("Add process plugin")
            : dialog.page === "probe" ? qsTr("Test connection") + " · " + (dialog.testing.title || "")
            : dialog.page === "history" ? qsTr("Backup history") + " · " + (dialog.historyClient.title || "")
            : dialog.page === "backups" ? (overview.previewing ? qsTr("Review backup changes")
                : overview.managingKeys ? qsTranslate("BackupKeys", "Keys and transfer")
                : overview.history ? qsTr("Restore history") : qsTr("Backup overview"))
            : dialog.page === "gateway" ? qsTr("Connect external clients")
            : qsTr("Tool Center")
    }

    function manage(args) {
        const result = backend.manageTools(args)
        problem = result.error || (result.providers === undefined
            ? qsTranslate("neverd::harness::WorkspaceClient", "NeverD Harness CLI did not answer the request.") : "")
        if (problem) return false
        providers = result.providers
        gateway = result.gateway
        removing = ""
        return true
    }
    function refreshClients() {
        const reply = backend.manageTools(["clients"])
        clients = reply.clients || []
        problem = reply.clients ? "" : qsTranslate("neverd::harness::WorkspaceClient", "NeverD Harness CLI did not answer the request.")
        registration = ""
    }

    function testClient(info) {
        changePage("probe")
        testing = info
        const reply = backend.manageTools(["test", info.id, info.path])
        probeId = reply.requestId || 0
        if (!probeId)
            probe = { scope: "changed" }
    }

    Connections {
        target: dialog.backend
        function onGatewayTested(requestId, result) {
            if (dialog.page === "probe" && requestId === dialog.probeId) {
                dialog.probeId = 0
                dialog.probe = result
            }
        }
    }

    function versionLabel(items, index) {
        const v = items[index]
        return (index + 1) + "/" + items.length + " · "
            + Qt.formatDateTime(new Date(v.created), "yyyy-MM-dd hh:mm:ss.zzz")
            + " · " + (v.restore ? qsTr("Before restore")
                : v.action === "connect" ? qsTr("Before connecting") : qsTr("Before disconnecting"))
    }
    function operationLabel(operation) {
        switch (operation) {
        case "delete": return qsTr("Remove the unchanged file created by Tool Center.")
        case "create": return qsTr("Recreate the file with only the gateway.")
        case "add": return qsTr("Add the gateway. Keep all other settings.")
        default: return qsTr("Remove the gateway. Keep all other settings.")
        }
    }
    function showHistory(info) {
        const selected = versions[versionPicker.currentIndex]?.id
        changePage("history")
        historyClient = info
        historyData = backend.manageTools(["history", info.id, info.path])
        backupLimit.text = historyData.retention ? String(historyData.retention) : ""
        if (versions.length) {
            versionPicker.currentIndex = Math.max(0, versions.findIndex(v => v.id === selected))
            previewVersion(versionPicker.currentIndex)
            versionPicker.forceActiveFocus()
        }
    }
    function previewVersion(index) {
        const info = historyClient
        preview = backend.manageTools(["preview", info.id, info.path, versions[index].id])
        diffScroll.scrollToStart()
    }
    function editHistory(action) {
        const info = historyClient
        const value = action === "set-retention" ? String(Number(backupLimit.text))
            : versions[action === "clear-old" ? 0 : versionPicker.currentIndex].id
        const reply = backend.manageTools([action, info.id, info.path, value, historyData.revision])
        showHistory(info)
        if (reply.registration === "cleanup-incomplete")
            problem = qsTr("History updated, but some backup files could not be deleted.")
        else if (reply.registration !== "history-updated")
            problem = qsTr("Could not update backup history. Review the refreshed list and check the backup files.")
    }
    function changeClient(info, action) {
        const title = info.title
        const args = [action, info.id, info.path]
        if (action === "restore") args.push(versions[versionPicker.currentIndex].id, preview.revision)
        const result = backend.manageTools(args)
        if (action === "restore") changePage("gateway")
        else refreshClients()
        switch (result.registration) {
        case "restored":
            registration = qsTr("%1: selected gateway setting restored. Restart the client.").arg(title)
            break
        case "history-retained":
            problem = qsTr("%1: settings changed, but the oldest backup could not be deleted. Restart the client.").arg(title)
            break
        case "restore-blocked":
            problem = qsTr("%1: the backup or gateway has changed. Nothing was restored. Refresh and check the settings.").arg(title)
            break
        case "backup-failed":
            problem = qsTr("%1: backup failed. Check client-backups in the Harness data directory. No client settings changed.").arg(title)
            break
        case "backup-locked":
            problem = qsTranslate("BackupOverview", "Backups locked. Unlock the system credential store and refresh.")
            break
        case "added":
            registration = qsTr("%1: gateway registered. Restart the client to load it.").arg(title)
            break
        case "removed":
            registration = qsTr("%1: gateway removed. Restart the client to apply the change.").arg(title)
            break
        case "existing":
            registration = qsTr("%1: already registered. No settings changed.").arg(title)
            break
        case "conflict":
            problem = qsTr("%1 already has a different “neverd” server. Nothing was replaced.").arg(title)
            break
        case "missing":
        case "unmanaged":
        case "modified":
        case "disabled":
            problem = qsTr("The %1 settings changed. Nothing was removed.").arg(title)
            break
        case "invalid":
            problem = qsTr("Cannot safely edit the %1 configuration. Check the file or copy the configuration below.").arg(title)
            break
        default:
            problem = qsTr("Could not save the %1 configuration. Check file permissions and try again.").arg(title)
        }
    }
    function changePage(next) {
        if (probeId) backend.manageTools(["cancel-test"])
        probeId = 0
        probe = ({})
        testing = ({})
        historyClient = ({})
        historyData = ({})
        historyAction = ""
        preview = ({})
        registration = ""
        page = next
        problem = ""
        removing = ""
        sourceId.clear()
        program.clear()
        catalog.clear()
        argumentsList.clear()
        if (page === "gateway") refreshClients()
        if (page === "backups") overview.refresh()
        if (adding) sourceId.forceActiveFocus()
    }
    function addSource() {
        const name = sourceId.text.trim()
        let args
        if (page === "mcp") {
            args = ["add-mcp", name, "--", program.text]
            for (let i = 0; i < argumentsList.count; ++i)
                args.push(argumentsList.get(i).value)
        } else {
            args = ["add-plugin", program.text, "--catalog", catalog.text]
            if (name) args.push("--id", name)
        }
        if (manage(args)) {
            changePage("list")
            sources.positionViewAtEnd()
        }
    }
    onAboutToShow: {
        changePage("list")
        providers = []
        gateway = ""
        manage(["list"])
    }
    onClosed: changePage("list")

    ListModel { id: argumentsList }
    PathDialog {
        id: picker
        objectName: "toolFileDialog"
        property var field
        function choose(target) {
            field = target
            title = target.Accessible.name
            open()
        }
        fileMode: PathDialog.OpenFile
        onAccepted: field.text = dialog.backend.pathFromUrl(selectedFile.toString())
    }

    component BrowseAction: ActionButton {
        required property Field field
        text: qsTr("Browse…")
        hint: text + " · " + field.Accessible.name
        glyphSize: Theme.iconSize - 2
        compactFace: true
        onClicked: picker.choose(field)
    }

    component GrantField: CheckField {
        // The check is a Shape. Clip only the indicator at the list edge;
        // never cache the label or offer an optimistic permission change.
        indicator.layer.enabled: checked && Theme.clipsGlyph(indicator, sources)
        nextCheckState: () => checkState
    }

    component GatewayText: TextArea {
        id: gatewayText
        textFormat: TextEdit.PlainText
        readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap
        font.family: "JetBrains Mono NL"
        color: Theme.text; padding: 12
        selectionColor: Theme.selection; selectedTextColor: Theme.selectionText
        ContextMenu.menu: EditMenu { editor: gatewayText }
        background: InputSurface {
            paper: Theme.toolPaper
            activePaper: Theme.graphite ? Theme.fieldActive : Theme.composer
            focused: gatewayText.activeFocus
            hovered: gatewayText.enabled && gatewayText.hovered
        }
    }

    component ClientRow: GridLayout {
        id: row
        required property var modelData
        readonly property var info: modelData
        readonly property string code: info.registration
        readonly property bool registered: code === "connected"
        readonly property string suffix: info.id === "codex" ? "Codex" : info.id === "claude-code" ? "Claude" : info.id
        Layout.fillWidth: true
        // Let the row shrink before its buttons decide how many columns fit.
        Layout.minimumWidth: 0
        columns: width >= controls.implicitWidth + 260 ? 2 : 1
        columnSpacing: Theme.spaceSmall
        rowSpacing: Theme.spaceTiny

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.spaceTiny
            Label {
                objectName: "status" + row.suffix
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: row.info.title + " · " + description
                readonly property string description: {
                    switch (row.code) {
                    case "connected": return qsTr("Registered")
                    case "missing": return qsTr("Not registered")
                    case "unmanaged": return qsTr("Registered · not managed")
                    case "modified": return qsTr("Customized entry · protected")
                    case "disabled": return qsTr("Disabled entry · protected")
                    case "conflict": return qsTr("Name conflict: neverd")
                    default: return qsTr("Cannot verify configuration")
                    }
                }
                color: Theme.text
                font.weight: Font.Medium
                wrapMode: Text.Wrap
            }
            Label {
                id: location
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: row.info.path || ""
                font.pointSize: Theme.smallPointSize
                color: Theme.secondary
                elide: Text.ElideMiddle
                ThemedToolTip { visible: pathHover.hovered && location.truncated; text: location.text }
                HoverHandler { id: pathHover }
            }
        }
        GridLayout {
            id: controls
            Layout.alignment: Qt.AlignRight
            columnSpacing: Theme.spaceSmall
            rowSpacing: Theme.spaceTiny
            columns: row.width >= testButton.implicitWidth + changeButton.implicitWidth
                     + restoreButton.implicitWidth + 2 * columnSpacing ? 3 : 2
            visible: row.info.testable || row.code === "missing" || !!row.info.hasHistory
            ActionButton {
                id: testButton
                objectName: "test" + row.suffix
                visible: !!row.info.testable
                text: qsTr("Test connection")
                hint: row.info.id === "vscode" ? qsTr("Opens a temporary VS Code window without your profile or extensions.") : text
                onClicked: dialog.testClient(row.info)
            }
            ActionButton {
                id: changeButton
                objectName: (row.registered ? "disconnect" : "connect") + row.suffix
                visible: row.registered || row.code === "missing"
                text: row.registered ? qsTr("Disconnect") : qsTr("Connect")
                hint: row.registered ? qsTr("Disconnect %1").arg(row.info.title)
                    : qsTr("Connect %1").arg(row.info.title)
                onClicked: dialog.changeClient(row.info, row.registered ? "disconnect" : "connect")
            }
            ActionButton {
                id: restoreButton
                objectName: "restore" + row.suffix
                visible: !!row.info.hasHistory
                text: qsTr("Backup history")
                hint: text + " · " + row.info.title
                onClicked: dialog.showHistory(row.info)
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 12
        Label {
            textFormat: Text.PlainText
            Layout.fillWidth: true
            visible: dialog.page === "list"
            text: qsTr("Only grant access to programs you trust. Start a new Harness run or reconnect external clients to pick up changes.")
            color: Theme.secondary
            wrapMode: Text.Wrap
        }
        RowLayout {
            Layout.fillWidth: true
            visible: dialog.page === "list"
            spacing: Theme.spaceSmall
            // Keep Refresh in reach even when translated commands need a
            // second line. Their natural widths must not widen the dialog.
            Flow {
                id: sourceActions
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                ActionButton {
                    objectName: "addMcpServer"
                    text: qsTr("Add MCP server…")
                    compactFace: true
                    primary: true
                    width: Math.min(sourceActions.width, implicitWidth)
                    onClicked: dialog.changePage("mcp")
                }
                ActionButton {
                    objectName: "addProcessPlugin"
                    text: qsTr("Add process plugin…")
                    compactFace: true
                    width: Math.min(sourceActions.width, implicitWidth)
                    onClicked: dialog.changePage("plugin")
                }
            }
            ActionButton {
                Layout.alignment: Qt.AlignTop
                hint: qsTr("Refresh")
                glyph: "refresh"
                glyphColor: Theme.resultInk
                onClicked: dialog.manage(["list"])
            }
        }
        Rectangle {
            visible: dialog.page === "list"
            Layout.fillWidth: true; Layout.fillHeight: true
            implicitHeight: emptyHint.implicitHeight + 2 * Theme.spaceLarge
            radius: Theme.controlRadius
            color: Theme.toolPaper
            border.color: Theme.paneLine
            PaneHint {
                id: emptyHint
                anchors.centerIn: parent
                width: parent.width
                visible: dialog.emptyList
                glyph: ""
                text: qsTr("No tool sources yet. Add a server or plugin, then choose who can use it.")
            }
            ScrollList {
                id: sources
                objectName: "toolSources"
                anchors.fill: parent
                anchors.margins: Theme.spaceSmall
                clip: true
                // A confirmation can grow below the fold. Reveal the focused
                // control, not the top of a row with a multi-line path.
                function revealControl() {
                    const control = Window.window?.activeFocusItem
                    if (!activeFocus || !control || control === sources) return
                    forceLayout()
                    const y = control.mapToItem(sources, 0, 0).y
                    const delta = y < 0 ? y : Math.max(0, y + control.height - height)
                    if (!delta) return
                    stopWheel()
                    cancelFlick()
                    contentY += delta
                }
                Connections {
                    target: sources.visible ? sources.Window.window : null
                    function onActiveFocusItemChanged() {
                        if (sources.activeFocus) Qt.callLater(sources.revealControl)
                    }
                }
                // Keep the row and keyboard focus when a grant changes.
                model: dialog.providers.length
                delegate: ColumnLayout {
                    id: row
                    required property int index
                    readonly property var source: dialog.providers[index] || ({})
                    width: Math.max(0, sources.width - sources.bar.width)
                    transform: sources.rowInset
                    spacing: Theme.spaceTiny
                    // Wrapping a translated confirmation can shift the buttons
                    // after the initial focus change.
                    onHeightChanged: {
                        if (cancelRemoval.activeFocus || requestRemoval.activeFocus)
                            Qt.callLater(sources.revealControl)
                    }
                    // A clipped ID still identifies the exact grant to a screen reader.
                    function actionName(label) { return label + " · " + sourceName.text }
                    function askRemove(ask, keyboard) {
                        dialog.removing = ask ? row.source.id : ""
                        const target = ask ? cancelRemoval : requestRemoval
                        target.forceActiveFocus(keyboard ? Qt.TabFocusReason : Qt.MouseFocusReason)
                    }
                    RowLayout {
                        Layout.topMargin: Theme.spaceSmall
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        spacing: Theme.spaceSmall
                        Icon {
                            name: row.source.type === "mcp" ? "options" : "extensions"
                            color: Theme.highContrast ? Theme.text : row.source.type === "mcp"
                                   ? Theme.chrome("RowIconNavigation") : Theme.chrome("RowIconLibrary")
                            layer.enabled: Theme.clipsGlyph(this, sources)
                        }
                        // Keep the kind readable even when a long ID needs elision.
                        Label {
                            id: sourceName
                            objectName: "toolSourceName" + row.index
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            textFormat: Text.PlainText
                            text: row.source.id || ""
                            // Keep Latin IDs next to the icon in mirrored layouts.
                            horizontalAlignment: Text.AlignLeft
                            color: Theme.emphasis
                            font.weight: Font.Medium
                            elide: Text.ElideMiddle
                            HoverHandler { id: nameHover }
                            ThemedToolTip {
                                objectName: "toolSourceHint" + row.index
                                // The popup lives outside the list clip. A grant can
                                // keep keyboard focus after its title has scrolled out.
                                readonly property real titleY: row.y + sourceName.parent.y + sourceName.y - sources.contentY
                                visible: sourceName.truncated && grants.visible && !dialog.removing
                                    && (nameHover.hovered || available.visualFocus || agent.visualFocus
                                        || external.visualFocus || requestRemoval.visualFocus)
                                    && !sources.scrolling && !sources.bar.pressed
                                    && titleY >= 0 && titleY + sourceName.height <= sources.height
                                text: sourceName.text
                            }
                        }
                        Label {
                            textFormat: Text.PlainText
                            Layout.maximumWidth: Math.max(1, row.width / 2)
                            wrapMode: Text.Wrap
                            text: row.source.type === "mcp" ? qsTr("MCP server") : qsTr("Process plugin")
                            color: Theme.secondary
                            font.pointSize: Theme.smallPointSize
                        }
                    }
                    Label {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        text: row.source.command || (row.source.manifest + "\n" + row.source.catalog)
                        horizontalAlignment: Text.AlignLeft
                        color: Theme.secondary
                        font.pointSize: Theme.smallPointSize
                        wrapMode: Text.WrapAnywhere
                    }
                    GridLayout {
                        id: grants
                        visible: dialog.removing !== row.source.id
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        columnSpacing: Theme.spaceMedium
                        rowSpacing: Theme.spaceTiny
                        // Never squeeze a grant name or push Remove out of the list.
                        columns: {
                            const single = available.implicitWidth + agent.implicitWidth
                                + external.implicitWidth + requestRemoval.implicitWidth + 3 * columnSpacing
                            if (row.width >= single) return 4
                            const pair = Math.max(available.implicitWidth, external.implicitWidth)
                                + Math.max(agent.implicitWidth, requestRemoval.implicitWidth) + columnSpacing
                            return row.width >= pair ? 2 : 1
                        }
                        GrantField {
                            id: available
                            Accessible.name: row.actionName(text)
                            text: qsTr("Enabled")
                            checked: !!row.source.enabled
                            onClicked: dialog.manage([checked ? "disable" : "enable", row.source.id])
                        }
                        GrantField {
                            id: agent
                            Accessible.name: row.actionName(text)
                            text: qsTr("NeverD Harness")
                            checked: !!row.source.agent
                            onClicked: dialog.manage([checked ? "revoke" : "grant", row.source.id, "agent"])
                        }
                        GrantField {
                            id: external
                            objectName: "toolExternal" + row.index
                            Accessible.name: row.actionName(text)
                            text: qsTr("External clients")
                            checked: !!row.source.external
                            onClicked: dialog.manage([checked ? "revoke" : "grant", row.source.id, "external"])
                        }
                        // Let empty space expand, never a grant's hit target.
                        Item {
                            Layout.fillWidth: true
                            implicitWidth: requestRemoval.implicitWidth
                            implicitHeight: requestRemoval.implicitHeight
                            ActionButton {
                                id: requestRemoval
                                objectName: "askRemoveTool" + row.index
                                Accessible.name: row.actionName(text)
                                anchors.right: parent.right
                                quiet: true; text: qsTr("Remove…")
                                glyph: "trash"; glyphSize: Theme.iconSize - 2
                                clipGlyph: Theme.clipsGlyph(this, sources)
                                glyphColor: hovered || visualFocus ? Theme.error : Theme.secondary
                                onClicked: row.askRemove(true, visualFocus)
                            }
                        }
                    }
                    GridLayout {
                        visible: dialog.removing === row.source.id
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        columns: row.width >= warning.implicitWidth + decisions.implicitWidth + columnSpacing ? 2 : 1
                        columnSpacing: Theme.spaceSmall; rowSpacing: Theme.spaceTiny
                        Keys.onEscapePressed: row.askRemove(false, true)
                        Label {
                            id: warning
                            textFormat: Text.PlainText
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            text: qsTr("Remove %1 from the list? Its files will be kept.").arg(dialog.removing)
                            color: Theme.text
                            wrapMode: Text.Wrap
                        }
                        RowLayout {
                            id: decisions
                            Layout.alignment: Qt.AlignRight
                            spacing: Theme.spaceSmall
                            ActionButton {
                                objectName: "removeTool" + row.index
                                Accessible.name: row.actionName(text)
                                text: qsTr("Remove")
                                glyph: "trash"; glyphSize: Theme.iconSize - 2
                                clipGlyph: Theme.clipsGlyph(this, sources)
                                glyphColor: Theme.highContrast ? Theme.text : Theme.error
                                onClicked: dialog.manage(["remove", row.source.id])
                            }
                            // Keep the trigger's whole trailing slot safe if a
                            // second click lands before the pointer has moved.
                            ActionButton {
                                id: cancelRemoval
                                objectName: "cancelRemoveTool" + row.index
                                Accessible.name: row.actionName(text)
                                Layout.preferredWidth: Math.max(implicitWidth, requestRemoval.implicitWidth)
                                text: qsTr("Cancel")
                                onClicked: row.askRemove(false, visualFocus)
                            }
                        }
                    }
                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine; visible: row.index + 1 < sources.count }
                }
            }
        }
        FormScrollView {
            id: sourceForm
            objectName: "toolSourceForm"
            visible: dialog.adding
            horizontalInset: 0
            Layout.fillWidth: true; Layout.fillHeight: true
            Layout.preferredHeight: sourceFields.implicitHeight
            // After the new row is laid out, leave Add ready for another
            // click. If only one row fits, the editor takes priority.
            function revealArgument(field) {
                if (!field?.activeFocus) return
                revealItem(addArgument)
                const top = field.mapToItem(sourceForm, 0, 0).y
                if (top < 0) contentItem.contentY += top
            }
            ColumnLayout {
                id: sourceFields
                width: sourceForm.availableWidth
                spacing: Theme.spaceSmall
                Label {
                    textFormat: Text.PlainText
                    Layout.fillWidth: true
                    text: qsTr("Adding a source does not grant access. Choose who can use it in the list.")
                    color: Theme.secondary
                    wrapMode: Text.Wrap
                }
                Label { id: nameLabel; textFormat: Text.PlainText; text: qsTr("Source ID"); color: Theme.text; Layout.topMargin: Theme.spaceSmall }
                Field {
                    id: sourceId
                    Layout.fillWidth: true
                    Accessible.name: nameLabel.text
                    placeholderText: dialog.page === "mcp" ? qsTr("e.g. local_docs") : qsTr("Leave empty to use the plugin ID")
                }
                Label {
                    id: programLabel
                    textFormat: Text.PlainText
                    text: dialog.page === "mcp" ? qsTr("Server executable") : qsTr("Plugin manifest (plugin.json)")
                    Layout.topMargin: Theme.spaceSmall
                    color: Theme.text
                }
                RowLayout {
                    Layout.fillWidth: true
                    Field {
                        id: program
                        objectName: "toolPath"
                        Layout.fillWidth: true
                        Accessible.name: programLabel.text
                        placeholderText: qsTr("Absolute local path")
                    }
                    BrowseAction {
                        objectName: "browseTool"
                        field: program
                        glyph: dialog.page === "plugin" ? "file" : "open"
                        glyphColor: dialog.page === "plugin" ? Theme.chrome("IconFile") : Theme.folderInk
                    }
                }
                Label {
                    id: catalogLabel
                    textFormat: Text.PlainText
                    visible: dialog.page === "plugin"
                    text: qsTr("Tool catalog (tools.json)")
                    color: Theme.text
                    Layout.topMargin: Theme.spaceSmall
                }
                RowLayout {
                    visible: dialog.page === "plugin"
                    Layout.fillWidth: true
                    Field { id: catalog; Layout.fillWidth: true; Accessible.name: catalogLabel.text; placeholderText: qsTr("Absolute local path") }
                    BrowseAction {
                        objectName: "browseCatalog"
                        field: catalog
                        glyph: "outline"
                        glyphColor: Theme.resultInk
                    }
                }
                Label {
                    textFormat: Text.PlainText
                    visible: dialog.page === "mcp"
                    Layout.topMargin: Theme.spaceSmall
                    Layout.fillWidth: true
                    text: qsTr("Arguments are saved locally. Enter one per field, without shell quotes or secrets.")
                    wrapMode: Text.Wrap
                    color: Theme.secondary
                }
                Repeater {
                    id: argumentRows
                    model: argumentsList
                    delegate: RowLayout {
                        id: argument
                        required property int index
                        required property string value
                        Layout.fillWidth: true
                        property alias editor: valueField
                        // A second append may arrive before the first layout
                        // settles. Reveal only the row that actually moved.
                        onYChanged: {
                            if (valueField.activeFocus && index === argumentsList.count - 1)
                                Qt.callLater(sourceForm.revealArgument, valueField)
                        }
                        Field {
                            id: valueField
                            Layout.fillWidth: true
                            placeholderText: qsTr("Argument %1").arg(argument.index + 1)
                            Accessible.name: placeholderText
                            text: argument.value
                            onTextEdited: argumentsList.setProperty(argument.index, "value", text)
                            objectName: "toolArgument" + argument.index
                            Component.onCompleted: forceActiveFocus()
                        }
                        ActionButton {
                            glyph: "close_small"
                            hint: qsTr("Remove argument %1").arg(argument.index + 1)
                            objectName: "removeToolArgument" + argument.index
                            onClicked: {
                                const next = argumentRows.itemAt(argument.index + 1)?.editor ?? addArgument
                                argumentsList.remove(argument.index)
                                next.forceActiveFocus(Qt.TabFocusReason)
                            }
                        }
                    }
                }
                ActionButton {
                    id: addArgument
                    objectName: "addToolArgument"
                    visible: dialog.page === "mcp"
                    glyph: "plus"; glyphColor: Theme.activityInk; text: qsTr("Add argument")
                    onClicked: argumentsList.append({value: ""})
                }
            }
        }
        RowLayout {
            visible: dialog.page === "gateway"
            Layout.fillWidth: true
            Label {
                textFormat: Text.PlainText
                Layout.fillWidth: true
                text: qsTr("Status reflects user settings. Testing starts enabled sources with external access but never calls a tool.")
                    + "\n" + qsTr("Each change backs up the file locally. Restore only changes the gateway.")
                color: Theme.secondary
                wrapMode: Text.Wrap
            }
            ColumnLayout {
                spacing: Theme.spaceTiny
                ActionButton {
                    objectName: "refreshClients"
                    text: qsTr("Refresh"); glyph: "refresh"
                    onClicked: dialog.refreshClients()
                }
                ActionButton {
                    objectName: "backupOverview"
                    text: qsTr("Backup overview")
                    onClicked: dialog.changePage("backups")
                }
            }
        }
        Label {
            objectName: "registrationResult"
            visible: dialog.page === "gateway" && !!(dialog.registration || dialog.problem)
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: dialog.problem || dialog.registration
            color: dialog.problem ? Theme.error : Theme.text
            wrapMode: Text.Wrap
        }
        ScrollPane {
            id: clientScroll
            visible: dialog.page === "gateway"
            Layout.fillWidth: true; Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true
            ColumnLayout {
                width: clientScroll.availableWidth
                spacing: Theme.spaceMedium
                Repeater {
                    model: dialog.clients
                    ClientRow {}
                }
                GatewayText {
                    id: configuration
                    Layout.fillWidth: true
                    text: dialog.gateway
                    Accessible.name: qsTr("MCP configuration")
                }
            }
        }
        BackupOverview {
            id: overview
            backend: dialog.backend
            versionLabel: dialog.versionLabel
            operationLabel: dialog.operationLabel
            visible: dialog.page === "backups"
            // A two-column grid must not set the minimum width used to
            // decide when the page should fold back to a single column.
            Layout.minimumWidth: 0
            Layout.fillWidth: true; Layout.fillHeight: true
        }
        ColumnLayout {
            visible: dialog.page === "history"
            Layout.fillWidth: true; Layout.fillHeight: true
            spacing: Theme.spaceSmall
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: dialog.historyClient.path || ""
                color: Theme.secondary
                wrapMode: Text.WrapAnywhere
                maximumLineCount: 2; elide: Text.ElideMiddle
            }
            RowLayout {
                visible: !!dialog.historyData.revision
                enabled: !dialog.historyAction
                Layout.fillWidth: true
                Label {
                    id: retentionLabel
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: qsTr("Backups to keep (1–%1)").arg(dialog.historyData.maxRetention || "")
                    wrapMode: Text.Wrap
                    color: Theme.text
                }
                Field {
                    id: backupLimit
                    objectName: "backupRetention"
                    Accessible.name: retentionLabel.text
                    Layout.preferredWidth: 64
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: IntValidator { bottom: 1; top: dialog.historyData.maxRetention || 1 }
                }
                ActionButton {
                    objectName: "saveRetention"
                    text: qsTr("Save")
                    enabled: backupLimit.acceptableInput && Number(backupLimit.text) !== dialog.historyData.retention
                    onClicked: {
                        if (Number(backupLimit.text) < dialog.versions.length)
                            dialog.historyAction = "set-retention"
                        else
                            dialog.editHistory("set-retention")
                    }
                }
            }
            ChoiceField {
                id: versionPicker
                objectName: "backupVersion"
                Layout.fillWidth: true
                Accessible.name: qsTr("Backup history")
                visible: count > 0
                enabled: !dialog.historyAction
                model: dialog.versions.map((v, i) => dialog.versionLabel(dialog.versions, i))
                onActivated: index => dialog.previewVersion(index)
            }
            GridLayout {
                visible: dialog.versions.length > 0 && !dialog.historyAction
                Layout.fillWidth: true
                columns: width >= deleteBackup.implicitWidth + clearOld.implicitWidth + columnSpacing ? 2 : 1
                columnSpacing: Theme.spaceSmall; rowSpacing: Theme.spaceTiny
                ActionButton {
                    id: deleteBackup
                    objectName: "deleteBackup"
                    text: qsTr("Delete version…")
                    onClicked: dialog.historyAction = "delete-backup"
                }
                ActionButton {
                    id: clearOld
                    objectName: "clearOldBackups"
                    text: qsTr("Clear old backups…")
                    enabled: dialog.versions.length > 1
                    onClicked: dialog.historyAction = "clear-old"
                }
            }
            Label {
                objectName: "historyConfirmation"
                visible: !!dialog.historyAction
                Layout.fillWidth: true; Layout.fillHeight: true
                textFormat: Text.PlainText
                color: Theme.text
                wrapMode: Text.Wrap
                text: (dialog.historyAction === "delete-backup" ? qsTr("Permanently delete the selected backup?")
                    : dialog.historyAction === "clear-old" ? qsTr("Keep only the newest backup? Backups to delete: %1.").arg(dialog.versions.length - 1)
                    : qsTr("Set the limit to %1? Older backups to delete: %2.").arg(backupLimit.text).arg(dialog.versions.length - Number(backupLimit.text)))
                    + "\n" + qsTr("This cannot be undone. Client settings will not change.")
            }
            Label {
                objectName: "restoreSummary"
                visible: !dialog.historyAction
                Layout.fillWidth: true
                Layout.fillHeight: !dialog.canRestore
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: dialog.canRestore || dialog.preview.registration === "unchanged"
                    || (!!dialog.historyData.revision && !dialog.versions.length) ? Theme.text : Theme.error
                text: {
                    if (dialog.historyData.revision && !dialog.versions.length)
                        return qsTr("No backups yet.")
                    if (dialog.preview.registration === "unchanged")
                        return qsTr("The gateway already matches this version. Nothing to restore.")
                    if (!dialog.canRestore)
                        return qsTr("Cannot safely restore this version. Check the backup and the current gateway settings.")
                    return dialog.operationLabel(dialog.preview.operation)
                }
            }
            ScrollPane {
                id: diffScroll
                visible: !dialog.historyAction && dialog.canRestore
                Layout.fillWidth: true; Layout.fillHeight: true
                clip: true
                GatewayText {
                    objectName: "restoreDiff"
                    text: dialog.preview.diff || ""
                    Accessible.name: qsTr("Gateway changes")
                }
            }
        }
        ColumnLayout {
            visible: dialog.page === "probe"
            Layout.fillWidth: true; Layout.fillHeight: true
            spacing: Theme.spaceMedium
            Label {
                objectName: "probeSummary"
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: ["failed", "client-failed", "timeout", "changed"].includes(dialog.probe.scope) ? Theme.error : Theme.text
                text: {
                    switch (dialog.probe.scope) {
                    case "client": return qsTr("The client confirmed these tools in an isolated profile.")
                    case "module": return qsTr("The client’s MCP module confirmed these tools in an isolated profile.")
                    case "omp-missing": return qsTr("Gateway only. OMP needs Bun and the @oh-my-pi/pi-coding-agent package.")
                    case "health": return dialog.testing.id === "gemini"
                        ? qsTr("Gemini CLI connected. Names are from the gateway. To list tools in the client, install @google/gemini-cli-core alongside Gemini CLI.")
                        : qsTr("The client connected. Tool names are from the gateway.")
                    case "observed": return qsTr("An active connection using this registration requested this list. The client may filter it.")
                    case "gateway": return dialog.testing.registration === "connected"
                        ? qsTr("Gateway only. Refresh “neverd” in %1, keep it connected and test again.").arg(dialog.testing.title)
                        : qsTr("Gateway only. Tool Center does not manage this registration.")
                    case "not-installed": return qsTr("Client not found on PATH. Showing gateway tools only.")
                    case "client-failed": return qsTr("Client verification failed. Showing gateway tools only.")
                    case "changed": return qsTr("Settings or tools changed. Refresh and test again.")
                    case "timeout": return qsTr("Connection test timed out.")
                    case "failed": return qsTr("Gateway discovery failed. Check the enabled sources and their permissions.")
                    default: return qsTr("Testing connection…")
                    }
                }
            }
            Label {
                visible: dialog.probe.tools !== undefined && !["failed", "timeout", "changed"].includes(dialog.probe.scope)
                textFormat: Text.PlainText
                Layout.fillWidth: true
                text: dialog.discovered.length ? qsTr("Tools listed: %1").arg(dialog.discovered.length)
                                              : qsTr("No tools listed. Check external access in Tool Center.")
                color: Theme.text
                font.weight: Font.Medium
                wrapMode: Text.Wrap
            }
            ScrollList {
                objectName: "discoveredTools"
                Layout.fillWidth: true; Layout.fillHeight: true
                clip: true
                spacing: Theme.spaceSmall
                model: dialog.discovered
                delegate: ColumnLayout {
                    id: tool
                    required property var modelData
                    width: ListView.view.width - Theme.spaceMedium
                    spacing: Theme.spaceTiny
                    Label {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        text: tool.modelData.name
                        color: Theme.text
                        font.family: "JetBrains Mono NL"
                        wrapMode: Text.WrapAnywhere
                    }
                    Label {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        text: tool.modelData.type === "mcp" ? qsTr("MCP server") : qsTr("Process plugin")
                        color: Theme.secondary
                        font.pointSize: Theme.smallPointSize
                        wrapMode: Text.Wrap
                    }
                }
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTr("Discovery only. No tool was called. Project settings and client approvals still apply.")
                color: Theme.secondary
                wrapMode: Text.Wrap
            }
        }
        Label {
            textFormat: Text.PlainText
            Layout.fillWidth: true
            visible: dialog.page !== "gateway" && dialog.problem.length > 0
            text: dialog.problem
            color: Theme.error
            wrapMode: Text.WrapAnywhere
        }
        RowLayout {
            id: footer
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            ActionButton {
                objectName: "externalClients"
                visible: dialog.page === "list"
                // Let the link elide before it widens the list and hides Close.
                Layout.maximumWidth: Math.max(0, dialog.availableWidth - back.implicitWidth - 2 * footer.spacing)
                glyph: "link"; text: qsTr("Connect external clients…")
                glyphColor: Theme.workbenchInk
                enabled: !!dialog.gateway
                onClicked: dialog.changePage("gateway")
            }
            ActionButton {
                objectName: "refreshPreview"
                visible: dialog.page === "history" && !dialog.historyAction
                text: qsTr("Refresh"); glyph: "refresh"
                onClicked: dialog.showHistory(dialog.historyClient)
            }
            GridLayout {
                visible: dialog.page === "backups" && overview.browsing
                columns: dialog.availableWidth >= restorePreview.implicitWidth + cleanup.implicitWidth
                         + columnSpacing + back.implicitWidth + 2 * footer.spacing ? 2 : 1
                columnSpacing: Theme.spaceSmall; rowSpacing: Theme.spaceTiny
                ActionButton {
                    id: restorePreview
                    objectName: "previewRestore"
                    compactFace: true
                    enabled: overview.canRestore
                    text: qsTr("Preview restore…")
                    onClicked: overview.review("restore")
                }
                ActionButton {
                    id: cleanup
                    objectName: "previewCleanup"
                    compactFace: true
                    enabled: overview.canClean
                    text: qsTr("Clear old backups…")
                    onClicked: overview.review("clear-old")
                }
            }
            ActionButton {
                objectName: "previewUndo"
                compactFace: true
                visible: dialog.page === "backups" && overview.history && !overview.previewing
                enabled: overview.undoSelection.length > 0
                text: qsTr("Preview undo…")
                onClicked: overview.review("undo")
            }
            Item { Layout.fillWidth: true }
            ActionButton {
                id: back
                compactFace: true
                objectName: "toolCenterBack"
                enabled: !overview.encryptionRequest
                text: dialog.adding || dialog.probeId || dialog.historyAction || (dialog.page === "backups" && (overview.previewing || overview.protecting))
                    ? qsTr("Cancel") : dialog.page === "list" ? qsTr("Close") : qsTr("Back")
                onClicked: {
                    if (dialog.historyAction) dialog.historyAction = ""
                    else if (dialog.page === "backups" && (overview.previewing || overview.protecting)) overview.cancel()
                    else if (dialog.page === "backups" && overview.history) overview.showHistory(false)
                    else if (dialog.page === "list") dialog.close()
                    else dialog.changePage(["probe", "history", "backups"].includes(dialog.page) ? "gateway" : "list")
                }
            }
            ActionButton {
                compactFace: true
                objectName: "confirmEncryption"
                enabled: overview.canConfirm
                visible: dialog.page === "backups" && overview.protecting
                primary: true
                text: overview.confirmText
                onClicked: overview.encrypt()
            }
            ActionButton {
                compactFace: true
                objectName: "confirmBackupBatch"
                visible: dialog.page === "backups" && overview.previewing
                primary: true
                enabled: !!overview.plan.changes
                text: overview.plan.undo ? qsTr("Undo batch") : overview.restoring ? qsTr("Restore") : qsTr("Apply changes")
                onClicked: overview.apply()
            }
            ActionButton {
                compactFace: true
                objectName: "confirmHistoryDelete"
                visible: !!dialog.historyAction
                text: qsTr("Delete")
                onClicked: dialog.editHistory(dialog.historyAction)
            }
            ActionButton {
                compactFace: true
                objectName: "confirmRestore"
                visible: dialog.page === "history" && !dialog.historyAction
                text: qsTr("Restore"); primary: true
                enabled: dialog.canRestore
                onClicked: dialog.changeClient(dialog.historyClient, "restore")
            }
            ActionButton {
                compactFace: true
                objectName: "retestClient"
                visible: dialog.page === "probe" && !dialog.probeId
                text: qsTr("Test again")
                onClicked: dialog.testClient(dialog.testing)
            }
            ActionButton {
                compactFace: true
                visible: dialog.adding
                text: qsTr("Add"); primary: true
                enabled: program.text.length > 0 && (dialog.page === "mcp" ? sourceId.text.trim().length > 0 : catalog.text.length > 0)
                onClicked: dialog.addSource()
            }
            ActionButton {
                compactFace: true
                visible: dialog.page === "gateway"
                primary: true
                text: copied.running ? qsTr("Copied") : qsTr("Copy configuration")
                onClicked: { configuration.selectAll(); configuration.copy(); copied.restart() }
                Timer { id: copied; interval: 1500 }
            }
        }
    }
}
