import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Dialog {
    id: dialog
    required property var backend
    property var protocols: ["responses", "messages", "chat-completions"]
    readonly property var tokenFields: ["auto", "max_completion_tokens", "max_tokens"]
    property var capabilities: ({})
    readonly property var efforts: [""].concat(capabilities.effort?.supported_levels || ["low", "medium", "high", "max"])
    readonly property var effortLabels: ({"": qsTr("Server default"), low: qsTr("Low"), medium: qsTr("Medium"),
                                          high: qsTr("High"), max: qsTr("Maximum")})
    function applyCapabilities(caps) {
        const selected = efforts[effort.currentIndex] || ""
        capabilities = caps || {}
        effort.currentIndex = Math.max(0, efforts.indexOf(selected))
    }
    property var baseline: ({})
    property int lookupId: 0
    property int listId: 0
    property bool fetchingModels: false
    property string listError: ""
    property bool checkingLimit: false
    property bool verifiedLimit: false
    property string limitMessage: ""
    property string manualLimit: ""
    readonly property bool contextReady: !followLimit.checked || verifiedLimit
    modal: true
    anchors.centerIn: parent
    Overlay.modal: ModalDim {}
    width: Math.min(Math.max(640, Theme.baseMetrics.height * 28), parent.width - 48)
    height: Math.min(implicitHeight, parent.height - 48)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: Label { textFormat: Text.PlainText; text: qsTr("Model and analysis settings"); color: Theme.text; font.pointSize: Theme.titlePointSize; font.weight: Font.Medium; padding: Theme.dialogPadding; bottomPadding: Theme.spaceSmall }
    function values() {
        return {protocol: protocols[protocol.currentIndex], url: endpoint.text.trim(), model: modelName.text.trim(),
            contextTokens: Number(contextSize.text), followModelContext: followLimit.checked,
            outputTokens: Number(outputSize.text),
            timeoutSeconds: Number(timeout.text), maxAgents: Number(agents.text),
            maxDepth: Number(depth.text), anthropicVersion: version.text,
            completionTokenField: tokenFields[tokenField.currentIndex] || "auto",
            capabilities: capabilities, reasoningEffort: efforts[effort.currentIndex] || ""}
    }
    function serverSettings() {
        return {protocol: protocols[protocol.currentIndex], url: endpoint.text.trim(),
                anthropicVersion: version.text}
    }
    function invalidateModels() {
        ++listId
        if (fetchingModels) backend.cancelModelList()
        fetchingModels = false
        listError = ""
        picker.close()
        picker.models = []
    }
    function serverChanged() {
        applyCapabilities({})
        invalidateModels()
        invalidateLimit()
    }
    function fetchModels() {
        invalidateModels()
        fetchingModels = true
        backend.requestModelList(listId, serverSettings(), secret.text, removeKey.checked)
    }
    function setLimit(tokens) {
        contextSize.text = String(tokens)
        verifiedLimit = true
        limitMessage = qsTr("Server limit · %1 tokens").arg(tokens.toLocaleString(Qt.locale(), "f", 0))
    }
    // Only results for the current edit can replace the number in the form.
    function invalidateLimit() {
        lookupDelay.stop()
        ++lookupId
        if (checkingLimit) backend.cancelModelContext()
        checkingLimit = false
        verifiedLimit = false
        limitMessage = ""
        if (followLimit.checked) contextSize.text = manualLimit
    }
    function useManualLimit() {
        followLimit.checked = false
        manualLimit = contextSize.text
        invalidateLimit()
    }
    function checkLimit() {
        lookupDelay.stop()
        if (!visible || !followLimit.checked || verifiedLimit || checkingLimit ||
            !endpoint.text.trim() || !modelName.text.trim() || backend.credentialBusy) return
        checkingLimit = true
        const settings = serverSettings()
        settings.model = modelName.text.trim()
        backend.requestModelContext(++lookupId, settings, secret.text, removeKey.checked)
    }
    Timer {
        id: lookupDelay
        interval: 650
        onTriggered: dialog.checkLimit()
    }
    // The CLI's saved settings; empty while the CLI is unavailable, when
    // every field starts blank instead of failing.
    function load() {
        baseline = backend.modelSettings || ({})
        const text = value => value === undefined || value === null ? "" : String(value)
        protocol.currentIndex = Math.max(0, protocols.indexOf(baseline.protocol))
        endpoint.text = text(baseline.url); modelName.text = text(baseline.model)
        contextSize.text = text(baseline.contextTokens); outputSize.text = text(baseline.outputTokens)
        manualLimit = baseline.followModelContext ? "" : contextSize.text
        timeout.text = text(baseline.timeoutSeconds)
        agents.text = text(baseline.maxAgents); depth.text = text(baseline.maxDepth)
        version.text = text(baseline.anthropicVersion)
        tokenField.currentIndex = Math.max(0, tokenFields.indexOf(baseline.completionTokenField))
        capabilities = baseline.capabilities || {}
        effort.currentIndex = Math.max(0, efforts.indexOf(baseline.reasoningEffort || ""))
        mcp.text = text(backend.mcpPath); secret.clear(); removeKey.checked = false; reveal.checked = false
        followLimit.checked = !!baseline.followModelContext || !modelName.text
        checkLimit()
    }
    readonly property bool hasSavedKey: !!(baseline && baseline.hasKey)
    onOpened: load()
    onClosed: {
        serverChanged()
        secret.clear()
        backend.cancelConnectionTest()
    }
    Connections {
        target: dialog.backend
        function onModelSettingsSaved() { if (dialog.visible) dialog.close() }
        function onCredentialChanged() {
            if (dialog.backend.credentialBusy) dialog.invalidateModels()
            if (!dialog.backend.credentialBusy && !secret.activeFocus) dialog.checkLimit()
        }
        function onModelListResolved(requestId, models, error) {
            if (requestId !== dialog.listId || !dialog.fetchingModels || !dialog.visible) return
            dialog.fetchingModels = false
            dialog.listError = error
            if (models.length) {
                picker.models = models
                picker.show(modelName.text.trim())
            }
        }
        function onModelContextResolved(requestId, tokens, error, caps) {
            if (requestId !== dialog.lookupId || !dialog.checkingLimit || !dialog.visible) return
            dialog.checkingLimit = false
            if (tokens > 0) {
                dialog.applyCapabilities(caps)
                dialog.setLimit(tokens)
            } else {
                followLimit.checked = false
                dialog.manualLimit = contextSize.text
                dialog.limitMessage = error || qsTr("Limit unavailable. Choose a preset or enter a value.")
            }
        }
    }
    contentItem: ScrollView {
        clip: true
        implicitHeight: contentHeight
        contentWidth: availableWidth
        ColumnLayout {
            width: parent.width
            spacing: 8
            Label { textFormat: Text.PlainText; text: qsTr("API protocol"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
            ChoiceField {
                id: protocol
                model: ["OpenAI Responses", "Anthropic Messages", "OpenAI Chat Completions"]
                Layout.fillWidth: true
                onActivated: { dialog.serverChanged(); dialog.checkLimit() }
            }
            Label { textFormat: Text.PlainText; text: qsTr("API URL"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.topMargin: 8 }
            Field {
                id: endpoint; Layout.fillWidth: true
                onTextEdited: {
                    dialog.applyCapabilities({})
                    dialog.invalidateModels()
                    // A key typed for the previous address needs an explicit new choice.
                    if (secret.text) dialog.useManualLimit()
                    else dialog.invalidateLimit()
                }
                onEditingFinished: dialog.checkLimit()
                placeholderText: protocol.currentIndex === 1 ? "https://api.anthropic.com/v1" : "https://api.openai.com/v1"
            }
            Label { textFormat: Text.PlainText; text: qsTr("Enter an API base URL or a full endpoint URL. Self-hosted services can use HTTP."); color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
            Label { textFormat: Text.PlainText; text: qsTr("API key"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.topMargin: 8 }
            Field {
                id: secret
                Layout.fillWidth: true
                onTextEdited: dialog.serverChanged()
                onEditingFinished: dialog.checkLimit()
                echoMode: reveal.checked ? TextInput.Normal : TextInput.Password
                placeholderText: dialog.hasSavedKey ? qsTr("Saved · Leave empty to keep the current key") : qsTr("Enter an API key, or leave empty for a local service without authentication")
                inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
            }
            RowLayout {
                spacing: 16
                CheckField { id: reveal; text: qsTr("Show new key") }
                CheckField {
                    id: removeKey; visible: dialog.hasSavedKey; text: qsTr("Remove saved key")
                    onToggled: { dialog.serverChanged(); dialog.checkLimit() }
                }
            }
            Label { id: modelLabel; textFormat: Text.PlainText; text: qsTr("Model name"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.topMargin: 8 }
            RowLayout {
                id: modelRow
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Field {
                    id: modelName
                    objectName: "modelName"
                    Accessible.name: modelLabel.text
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    rightPadding: openPicker.visible && !mirrored ? openPicker.width + 4 : 10
                    leftPadding: openPicker.visible && mirrored ? openPicker.width + 4 : 10
                    placeholderText: qsTr("Model ID used by the server")
                    onTextEdited: {
                        dialog.applyCapabilities({})
                        if (dialog.fetchingModels) dialog.invalidateModels()
                        dialog.listError = ""
                        dialog.invalidateLimit()
                        if (followLimit.checked) lookupDelay.restart()
                    }
                    onEditingFinished: dialog.checkLimit()
                    ActionButton {
                        id: openPicker
                        visible: picker.models.length > 0
                        x: mirrored ? 1 : parent.width - width - 1
                        anchors.verticalCenter: parent.verticalCenter
                        glyph: "chevron_down"
                        hint: qsTr("Choose a model")
                        onClicked: picker.show(modelName.text.trim())
                    }
                }
                ActionButton {
                    objectName: "fetchModels"
                    text: dialog.fetchingModels ? qsTr("Fetching…") : qsTr("Fetch models")
                    enabled: !dialog.fetchingModels && !dialog.backend.credentialBusy && !!endpoint.text.trim()
                    onClicked: dialog.fetchModels()
                }
                ModelPicker {
                    id: picker
                    parent: modelRow
                    onSelected: (modelId, tokens, caps) => {
                        modelName.text = modelId
                        dialog.applyCapabilities(caps)
                        dialog.invalidateLimit()
                        if (followLimit.checked && tokens > 0) dialog.setLimit(tokens)
                        else dialog.checkLimit()
                        modelName.forceActiveFocus()
                    }
                }
            }
            Label {
                visible: text.length > 0
                text: dialog.listError
                textFormat: Text.PlainText
                color: Theme.error
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceTiny
                spacing: Theme.spaceMedium
                CheckField {
                    id: followLimit
                    objectName: "followModelContext"
                    text: qsTr("Follow model context limit")
                    onToggled: {
                        dialog.invalidateLimit()
                        if (checked) dialog.checkLimit()
                        else if (dialog.manualLimit) contextSize.text = dialog.manualLimit
                    }
                }
                Label {
                    textFormat: Text.PlainText
                    text: dialog.checkingLimit ? qsTr("Checking server…") : dialog.limitMessage
                    color: Theme.secondary
                    font.pointSize: Theme.smallPointSize
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
            }
            GridLayout {
                Layout.fillWidth: true
                Layout.topMargin: 8
                columns: 2; columnSpacing: 16; rowSpacing: 8
                uniformCellWidths: true
                Label {
                    id: contextLabel
                    textFormat: Text.PlainText
                    text: qsTr("Context window · tokens")
                    color: Theme.secondary; font.pointSize: Theme.smallPointSize
                    wrapMode: Text.Wrap; Layout.fillWidth: true
                }
                Label {
                    id: outputLabel
                    textFormat: Text.PlainText
                    text: qsTr("Output limit per response · tokens")
                    color: Theme.secondary; font.pointSize: Theme.smallPointSize
                    wrapMode: Text.Wrap; Layout.fillWidth: true
                }
                ContextWindowField {
                    id: contextSize
                    objectName: "contextWindow"
                    label: contextLabel.text
                    onManualSelection: dialog.useManualLimit()
                    Layout.fillWidth: true
                }
                Field {
                    id: outputSize
                    objectName: "modelOutputLimit"
                    Accessible.name: outputLabel.text
                    Layout.fillWidth: true; Layout.alignment: Qt.AlignTop
                    validator: IntValidator { bottom: 1 }
                }
            }
            Label {
                textFormat: Text.PlainText
                visible: !!dialog.capabilities.max_output_tokens
                text: qsTr("Chat output: %1 · Server maximum: %2").arg(Math.min(Number(outputSize.text), dialog.capabilities.max_output_tokens || 0)).arg(dialog.capabilities.max_output_tokens || 0)
                color: Theme.secondary; font.pointSize: Theme.smallPointSize; wrapMode: Text.Wrap; Layout.fillWidth: true
            }
            Label {
                textFormat: Text.PlainText
                text: qsTr("Output space is reserved, and context is compacted automatically at 80% of the available input allowance. Compaction keeps the current question, key evidence and the latest complete calls; the original records stay in the project. Server-reported usage calibrates the local estimate.")
                color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true
            }
            Label { textFormat: Text.PlainText; text: qsTr("External MCP server executable"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.topMargin: 8 }
            Field { id: mcp; Layout.fillWidth: true; placeholderText: qsTr("Leave empty to use built-in NeverD tools") }
            Label { textFormat: Text.PlainText; text: qsTr("Analysis uses NeverD tools. Each object runs in its own process, and files are opened read-only."); color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
            CheckField { id: advanced; text: qsTr("Advanced run settings"); Layout.topMargin: 8 }
            GridLayout {
                visible: advanced.checked; columns: 2; Layout.fillWidth: true; columnSpacing: 16; rowSpacing: 8
                Label { textFormat: Text.PlainText; text: qsTr("Request timeout · seconds"); color: Theme.secondary; font.pointSize: Theme.smallPointSize }
                Label { textFormat: Text.PlainText; text: qsTr("Concurrent analysis tasks"); color: Theme.secondary; font.pointSize: Theme.smallPointSize }
                Field { id: timeout; validator: IntValidator { bottom: 1 } Layout.fillWidth: true }
                Field { id: agents; validator: IntValidator { bottom: 1 } Layout.fillWidth: true }
                Label { textFormat: Text.PlainText; text: qsTr("Maximum subtask depth"); color: Theme.secondary; font.pointSize: Theme.smallPointSize }
                Label { textFormat: Text.PlainText; text: qsTr("Reasoning effort"); color: Theme.secondary; font.pointSize: Theme.smallPointSize }
                Field { id: depth; validator: IntValidator { bottom: 0 } Layout.fillWidth: true }
                ChoiceField {
                    id: effort
                    model: dialog.efforts.map(key => key === "" && dialog.capabilities.effort?.default_level
                        ? dialog.effortLabels[""] + " · " + dialog.effortLabels[dialog.capabilities.effort.default_level]
                        : dialog.effortLabels[key])
                    Layout.fillWidth: true
                }
                Label { textFormat: Text.PlainText; text: qsTr("Anthropic API version"); color: Theme.secondary; font.pointSize: Theme.smallPointSize }
                Label { textFormat: Text.PlainText; text: qsTr("Chat output field"); color: Theme.secondary; font.pointSize: Theme.smallPointSize }
                Field {
                    id: version; Layout.fillWidth: true
                    onTextEdited: dialog.serverChanged()
                    onEditingFinished: dialog.checkLimit()
                }
                ChoiceField {
                    id: tokenField
                    model: [qsTr("Automatic")].concat(dialog.tokenFields.slice(1))
                    Layout.fillWidth: true
                }
            }
            Label {
                textFormat: Text.PlainText
                visible: advanced.checked
                text: qsTr("The main conversation works directly. It can start optional subtasks when useful. Set concurrency to 1 or subtask depth to 0 to disable them. Ordinary questions have no cumulative token limit. Goals keep their configured budgets.")
                color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true
            }
            Label { textFormat: Text.PlainText; text: backend.connectionStatus; visible: text.length > 0; color: Theme.text; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { textFormat: Text.PlainText; text: backend.credentialStatus; visible: text.length > 0; color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
            ActionButton { text: qsTr("Reload key from system keychain"); visible: dialog.hasSavedKey; enabled: !backend.credentialBusy; onClicked: backend.reloadCredential() }
            Label { textFormat: Text.PlainText; text: qsTr("After saving, new tasks use the new settings; running tasks keep their original settings."); color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
        }
    }
    footer: RowLayout {
        spacing: 8
        ActionButton {
            Layout.leftMargin: Theme.dialogPadding; Layout.bottomMargin: Theme.dialogPadding - 4
            text: backend.testingConnection ? qsTr("Stop test") : qsTr("Test connection")
            onClicked: backend.testingConnection ? backend.cancelConnectionTest() : backend.testConnection(dialog.values(), secret.text, removeKey.checked)
        }
        Item { Layout.fillWidth: true }
        ActionButton { text: qsTr("Cancel"); Layout.bottomMargin: Theme.dialogPadding - 4; onClicked: dialog.close() }
        ActionButton {
            text: qsTr("Save"); primary: true; Layout.rightMargin: Theme.dialogPadding; Layout.bottomMargin: Theme.dialogPadding - 4
            enabled: !backend.credentialBusy && dialog.contextReady
            onClicked: backend.updateModelSettings(dialog.values(), secret.text, removeKey.checked, mcp.text)
        }
    }
}
