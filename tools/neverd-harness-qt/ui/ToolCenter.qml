pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import NeverD.Harness

Dialog {
    id: dialog
    objectName: "toolCenter"
    required property var backend
    property var providers: []
    property string gateway: ""
    property string problem: ""
    property string page: "list"
    property string removing: ""
    readonly property bool adding: page === "mcp" || page === "plugin"

    modal: true
    anchors.centerIn: parent
    closePolicy: Popup.CloseOnEscape
    width: Math.min(720, parent.width - 48)
    height: Math.min(560, parent.height - 48)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; color: Theme.background }
    header: Label {
        textFormat: Text.PlainText
        text: dialog.page === "mcp" ? qsTr("Add MCP server")
            : dialog.page === "plugin" ? qsTr("Add process plugin")
            : dialog.page === "gateway" ? qsTr("Connect external clients")
            : qsTr("Tool Center")
        color: Theme.text
        font.pointSize: Theme.titlePointSize
        font.weight: Font.Medium
        padding: Theme.dialogPadding
        bottomPadding: Theme.spaceSmall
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
    function changePage(next) {
        page = next
        problem = ""
        removing = ""
        sourceId.clear()
        program.clear()
        catalog.clear()
        argumentsList.clear()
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
    FileDialog {
        id: picker
        property var field
        function choose(target) {
            field = target
            title = target.Accessible.name
            open()
        }
        fileMode: FileDialog.OpenFile
        onAccepted: field.text = dialog.backend.pathFromUrl(selectedFile.toString())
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
            ActionButton { text: qsTr("Add MCP server…"); primary: true; onClicked: dialog.changePage("mcp") }
            ActionButton { text: qsTr("Add process plugin…"); onClicked: dialog.changePage("plugin") }
            Item { Layout.fillWidth: true }
            ActionButton { text: qsTr("Refresh"); glyph: "refresh"; onClicked: dialog.manage(["list"]) }
        }
        Rectangle {
            visible: dialog.page === "list"
            Layout.fillWidth: true; Layout.fillHeight: true
            radius: Theme.controlRadius
            color: Theme.content
            border.color: Theme.paneLine
            Label {
                textFormat: Text.PlainText
                anchors.centerIn: parent
                width: parent.width - Theme.spaceLarge
                visible: !sources.count && !dialog.problem
                text: qsTr("No tool sources yet. Add a server or plugin, then choose who can use it.")
                color: Theme.secondary
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
            }
            ListView {
                id: sources
                anchors.fill: parent
                anchors.margins: Theme.spaceSmall
                clip: true
                ScrollBar.vertical: ThemedScrollBar {}
                // Keep the row and keyboard focus when a grant changes.
                model: dialog.providers.length
                delegate: ColumnLayout {
                    id: row
                    required property int index
                    readonly property var source: dialog.providers[index] || ({})
                    width: sources.width - Theme.spaceLarge
                    x: Theme.spaceSmall
                    spacing: Theme.spaceTiny
                    Label {
                        textFormat: Text.PlainText
                        Layout.topMargin: Theme.spaceSmall
                        Layout.fillWidth: true
                        text: row.source.id + " · " + (row.source.type === "mcp" ? qsTr("MCP server") : qsTr("Process plugin"))
                        color: Theme.text
                        font.weight: Font.Medium
                        elide: Text.ElideRight
                    }
                    Label {
                        textFormat: Text.PlainText
                        Layout.fillWidth: true
                        text: row.source.command || (row.source.manifest + "\n" + row.source.catalog)
                        color: Theme.secondary
                        font.pointSize: Theme.smallPointSize
                        wrapMode: Text.WrapAnywhere
                    }
                    RowLayout {
                        visible: dialog.removing !== row.source.id
                        Layout.fillWidth: true
                        spacing: Theme.spaceMedium
                        // Only the CLI's saved state changes a check mark.
                        CheckField {
                            text: qsTr("Enabled")
                            checked: !!row.source.enabled
                            nextCheckState: () => checkState
                            onClicked: dialog.manage([checked ? "disable" : "enable", row.source.id])
                        }
                        CheckField {
                            text: qsTr("NeverD Harness")
                            checked: !!row.source.agent
                            nextCheckState: () => checkState
                            onClicked: dialog.manage([checked ? "revoke" : "grant", row.source.id, "agent"])
                        }
                        CheckField {
                            text: qsTr("External clients")
                            checked: !!row.source.external
                            nextCheckState: () => checkState
                            onClicked: dialog.manage([checked ? "revoke" : "grant", row.source.id, "external"])
                        }
                        Item { Layout.fillWidth: true }
                        ActionButton { quiet: true; text: qsTr("Remove…"); onClicked: dialog.removing = row.source.id }
                    }
                    RowLayout {
                        visible: dialog.removing === row.source.id
                        Layout.fillWidth: true
                        Label {
                            textFormat: Text.PlainText
                            Layout.fillWidth: true
                            text: qsTr("Remove %1 from the list? Its files will be kept.").arg(dialog.removing)
                            color: Theme.text
                            wrapMode: Text.Wrap
                        }
                        ActionButton { text: qsTr("Cancel"); onClicked: dialog.removing = "" }
                        ActionButton { text: qsTr("Remove"); onClicked: dialog.manage(["remove", row.source.id]) }
                    }
                    Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.border; visible: row.index + 1 < sources.count }
                }
            }
        }
        ScrollView {
            visible: dialog.adding
            Layout.fillWidth: true; Layout.fillHeight: true
            clip: true; contentWidth: availableWidth
            ScrollBar.vertical: ThemedScrollBar {}
            ColumnLayout {
                width: parent.width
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
                    Field { id: program; Layout.fillWidth: true; Accessible.name: programLabel.text; placeholderText: qsTr("Absolute local path") }
                    ActionButton { text: qsTr("Browse…"); glyph: "open"; onClicked: picker.choose(program) }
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
                    ActionButton { text: qsTr("Browse…"); glyph: "open"; onClicked: picker.choose(catalog) }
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
                    model: argumentsList
                    delegate: RowLayout {
                        id: argument
                        required property int index
                        required property string value
                        Layout.fillWidth: true
                        Field {
                            Layout.fillWidth: true
                            placeholderText: qsTr("Argument %1").arg(argument.index + 1)
                            Accessible.name: placeholderText
                            text: argument.value
                            onTextEdited: argumentsList.setProperty(argument.index, "value", text)
                            Component.onCompleted: forceActiveFocus()
                        }
                        ActionButton {
                            glyph: "close_small"
                            hint: qsTr("Remove argument %1").arg(argument.index + 1)
                            onClicked: argumentsList.remove(argument.index)
                        }
                    }
                }
                ActionButton {
                    visible: dialog.page === "mcp"
                    glyph: "plus"; text: qsTr("Add argument")
                    onClicked: argumentsList.append({value: ""})
                }
            }
        }
        Label {
            textFormat: Text.PlainText
            visible: dialog.page === "gateway"
            Layout.fillWidth: true
            text: qsTr("Register this MCP server once per client. Only enabled sources with external access are available.")
            color: Theme.secondary
            wrapMode: Text.Wrap
        }
        ScrollView {
            visible: dialog.page === "gateway"
            Layout.fillWidth: true; Layout.fillHeight: true
            clip: true
            ScrollBar.vertical: ThemedScrollBar {}
            TextArea {
                id: configuration
                textFormat: TextEdit.PlainText
                text: dialog.gateway
                Accessible.name: qsTr("MCP configuration")
                readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap
                font.family: "JetBrains Mono NL"
                color: Theme.text; padding: 12
                selectionColor: Theme.selection; selectedTextColor: Theme.selectionText
                ContextMenu.menu: EditMenu { editor: configuration }
                background: Rectangle {
                    color: Theme.content; radius: Theme.controlRadius
                    border.color: configuration.activeFocus ? Theme.focusBorder : Theme.inputBorder
                }
            }
        }
        Label {
            textFormat: Text.PlainText
            Layout.fillWidth: true
            visible: dialog.problem.length > 0
            text: dialog.problem
            color: Theme.error
            wrapMode: Text.WrapAnywhere
        }
        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            ActionButton {
                visible: dialog.page === "list"
                glyph: "link"; text: qsTr("Connect external clients…")
                enabled: !!dialog.gateway
                onClicked: dialog.changePage("gateway")
            }
            Item { Layout.fillWidth: true }
            ActionButton {
                text: dialog.adding ? qsTr("Cancel") : dialog.page === "gateway" ? qsTr("Back") : qsTr("Close")
                onClicked: dialog.page === "list" ? dialog.close() : dialog.changePage("list")
            }
            ActionButton {
                visible: dialog.adding
                text: qsTr("Add"); primary: true
                enabled: program.text.length > 0 && (dialog.page === "mcp" ? sourceId.text.trim().length > 0 : catalog.text.length > 0)
                onClicked: dialog.addSource()
            }
            ActionButton {
                visible: dialog.page === "gateway"
                primary: true
                text: copied.running ? qsTr("Copied") : qsTr("Copy configuration")
                onClicked: { configuration.selectAll(); configuration.copy(); copied.restart() }
                Timer { id: copied; interval: 1500 }
            }
        }
    }
}
