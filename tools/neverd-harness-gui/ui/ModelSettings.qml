import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Dialog {
    id: dialog
    required property var backend
    property var protocols: ["responses", "messages", "chat-completions"]
    readonly property var tokenFields: ["auto", "max_completion_tokens", "max_tokens"]
    readonly property string selectedProtocol: protocols[protocol.currentIndex]
    // Hidden fields keep their saved values. In particular, a partially
    // edited Messages version must not block a switch to Responses.
    readonly property string apiVersion: selectedProtocol === "messages"
                                         ? version.text : (baseline.anthropicVersion || "")
    property var capabilities: ({})
    readonly property bool nativeDeepSeek: !!defaults.deepSeekServer
    property string selectedEffort: ""
    readonly property var efforts: {
        const levels = capabilities.effort?.supported_levels || ["low", "medium", "high", "max"]
        if (!nativeDeepSeek) return [""].concat(levels)
        return ["", "off"].concat(["low", "high", "max"].filter(key =>
            levels.includes(key) || (key === "high" && levels.includes("medium"))))
    }
    readonly property var effortLabels: ({"": qsTr("Server default"), off: qsTr("Off"), low: qsTr("Low"), medium: qsTr("Medium"),
                                          high: qsTr("High"), max: qsTr("Maximum")})
    function applyCapabilities(caps) {
        capabilities = caps || {}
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
    property bool usingDefaults: false
    property int serverWindow: 0
    readonly property var defaults: backend.modelDefaults(modelName.text.trim(), endpoint.text.trim(),
                                                          serverWindow, capabilities.max_output_tokens || 0)
    readonly property bool invalidLimits: contextReady && !validTokenPair
    readonly property bool validTokenPair: outputSize.acceptableInput && contextSize.acceptableInput
                                           && Number(outputSize.text) < Number(contextSize.text)
    readonly property bool contextReady: !followLimit.checked || verifiedLimit || (usingDefaults && !checkingLimit)
    modal: true
    anchors.centerIn: parent
    Overlay.modal: ModalDim {}
    width: Math.min(Math.max(640, Theme.baseMetrics.height * 28), parent.width - 48)
    height: Math.min(implicitHeight, parent.height - 48)
    horizontalPadding: 0
    bottomPadding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: Label { textFormat: Text.PlainText; text: qsTr("Model and analysis settings"); color: Theme.text; font.pointSize: Theme.titlePointSize; font.weight: Font.Medium; padding: Theme.dialogPadding; bottomPadding: Theme.spaceSmall }
    function values() {
        return {protocol: selectedProtocol, url: endpoint.text.trim(), model: modelName.text.trim(),
            contextTokens: Number(contextSize.text), followModelContext: followLimit.checked,
            outputTokens: Number(outputSize.text), useModelDefaults: usingDefaults,
            timeoutSeconds: Number(timeout.text), maxAgents: Number(agents.text),
            maxDepth: Number(depth.text), anthropicVersion: apiVersion,
            completionTokenField: selectedProtocol === "chat-completions"
                                  ? tokenFields[tokenField.currentIndex] : (baseline.completionTokenField || "auto"),
            capabilities: capabilities, reasoningEffort: efforts[effort.currentIndex] || ""}
    }
    function serverSettings() {
        return {protocol: selectedProtocol, url: endpoint.text.trim(),
                anthropicVersion: apiVersion}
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
        serverWindow = 0
        invalidateModels()
        invalidateLimit()
        if (usingDefaults) useDefaults()
    }
    function fetchModels() {
        invalidateModels()
        fetchingModels = true
        picker.show()
        backend.requestModelList(listId, serverSettings(), secret.text, removeKey.checked)
    }
    function chooseModel() {
        if (picker.models.length) picker.show()
        else fetchModels()
    }
    function useDefaults() {
        usingDefaults = defaults.known
        contextSize.text = String(defaults.contextTokens)
        outputSize.text = String(defaults.outputTokens)
        manualLimit = contextSize.text
    }
    function selectModel(tokens, caps, keepManual) {
        applyCapabilities(caps)
        serverWindow = tokens
        invalidateLimit()
        // Never carry a large automatic budget to an unrelated model.
        if (!keepManual && (defaults.known || usingDefaults)) useDefaults()
        if (followLimit.checked && tokens > 0) setLimit(tokens)
    }
    function setLimit(tokens) {
        serverWindow = tokens
        if (usingDefaults) useDefaults()
        else contextSize.text = String(tokens)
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
        if (!usingDefaults && followLimit.checked) contextSize.text = manualLimit
    }
    function useManualLimit() {
        usingDefaults = false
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
        limitsHelp.checked = false
        const text = value => value === undefined || value === null ? "" : String(value)
        protocol.currentIndex = Math.max(0, protocols.indexOf(baseline.protocol))
        endpoint.text = text(baseline.url); modelName.text = text(baseline.model)
        contextSize.text = text(baseline.contextTokens); outputSize.text = text(baseline.outputTokens)
        manualLimit = baseline.followModelContext && !baseline.useModelDefaults ? "" : contextSize.text
        timeout.text = text(baseline.timeoutSeconds)
        agents.text = text(baseline.maxAgents); depth.text = text(baseline.maxDepth)
        version.text = text(baseline.anthropicVersion)
        tokenField.currentIndex = Math.max(0, tokenFields.indexOf(baseline.completionTokenField))
        capabilities = baseline.capabilities || {}
        usingDefaults = !!baseline.useModelDefaults && defaults.known
        serverWindow = usingDefaults ? baseline.contextTokens : 0
        selectedEffort = baseline.reasoningEffort || ""
        mcp.text = text(backend.mcpPath); secret.clear(); removeKey.checked = false; reveal.checked = false
        followLimit.checked = !!baseline.followModelContext || !modelName.text
        checkLimit()
    }
    readonly property bool hasSavedKey: !!(baseline && baseline.hasKey)
    property bool focusEffort: false
    function openEffort() {
        focusEffort = true
        open()
    }
    onAboutToShow: advanced.expanded = true
    onOpened: {
        load()
        form.scrollToStart()
        if (focusEffort) {
            focusEffort = false
            // A just-expanded grid still has the collapsed height until polish.
            fields.ensurePolished()
            effort.forceActiveFocus(Qt.ShortcutFocusReason)
        }
    }
    onClosed: {
        // The next /effort must focus and reveal the row again, even if
        // this dialog was dismissed with focus still on the same control.
        form.focus = false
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
            if (error && !models.length) picker.close()
            else picker.models = models
        }
        function onModelContextResolved(requestId, tokens, error, caps) {
            if (requestId !== dialog.lookupId || !dialog.checkingLimit || !dialog.visible) return
            dialog.checkingLimit = false
            if (tokens > 0 || caps?.max_output_tokens) {
                const current = Object.assign({}, caps || {})
                if (dialog.usingDefaults && !current.max_output_tokens && dialog.capabilities.max_output_tokens)
                    current.max_output_tokens = dialog.capabilities.max_output_tokens
                dialog.applyCapabilities(current)
            }
            if (tokens > 0) {
                dialog.setLimit(tokens)
            } else if (dialog.usingDefaults) {
                dialog.useDefaults()
                dialog.verifiedLimit = true
                dialog.limitMessage = error || qsTr("Using built-in limits")
            } else {
                followLimit.checked = false
                dialog.manualLimit = contextSize.text
                dialog.limitMessage = error || qsTr("Limit unavailable. Choose a preset or enter a value.")
            }
        }
    }
    contentItem: FormScrollView {
        id: form
        objectName: "modelForm"
        wheelStep: Theme.controlHeight * Math.max(4, Qt.styleHints.wheelScrollLines)
        ColumnLayout {
            id: fields
            width: form.availableWidth
            spacing: Theme.spaceSmall
            GridLayout {
                Layout.fillWidth: true
                // Keep the protocol picker legible when the window narrows.
                columns: form.availableWidth >= Math.max(520, Theme.baseMetrics.height * 24) ? 2 : 1
                columnSpacing: Theme.spaceMedium
                rowSpacing: Theme.spaceSmall
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 2
                    spacing: Theme.spaceSmall
                    Label { textFormat: Text.PlainText; text: qsTr("API protocol"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
                    ChoiceField {
                        id: protocol
                        objectName: "modelProtocol"
                        model: ["OpenAI Responses", "Anthropic Messages", "OpenAI Chat Completions"]
                        Layout.fillWidth: true
                        onActivated: { dialog.serverChanged(); dialog.checkLimit() }
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 3
                    spacing: Theme.spaceSmall
                    Label { textFormat: Text.PlainText; text: qsTr("API URL"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
                    Field {
                        id: endpoint; Layout.fillWidth: true
                        onTextEdited: {
                            // A key typed for the previous address needs an explicit new choice.
                            if (secret.text) followLimit.checked = false
                            dialog.serverChanged()
                        }
                        onEditingFinished: dialog.checkLimit()
                        placeholderText: protocol.currentIndex === 1 ? "https://api.anthropic.com/v1" : "https://api.openai.com/v1"
                    }
                }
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
            GridLayout {
                Layout.fillWidth: true
                columns: removeKey.visible && reveal.implicitWidth + columnSpacing + removeKey.implicitWidth > form.availableWidth ? 1 : 2
                columnSpacing: Theme.spaceMedium
                rowSpacing: Theme.spaceTiny
                CheckField {
                    id: reveal
                    text: qsTr("Show new key")
                    Layout.maximumWidth: form.availableWidth
                }
                CheckField {
                    id: removeKey
                    visible: dialog.hasSavedKey
                    text: qsTr("Remove saved key")
                    Layout.maximumWidth: form.availableWidth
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
                    rightPadding: !mirrored ? openPicker.width + 4 : 10
                    leftPadding: mirrored ? openPicker.width + 4 : 10
                    placeholderText: qsTr("Model ID used by the server")
                    Keys.onDownPressed: event => {
                        event.accepted = openPicker.enabled
                        if (event.accepted) dialog.chooseModel()
                    }
                    onTextEdited: {
                        if (dialog.fetchingModels) dialog.invalidateModels()
                        dialog.listError = ""
                        dialog.selectModel(0, {}, false)
                        if (followLimit.checked) lookupDelay.restart()
                    }
                    onEditingFinished: dialog.checkLimit()
                    ActionButton {
                        id: openPicker
                        objectName: "chooseModel"
                        enabled: refreshModels.enabled
                        checked: picker.visible
                        x: mirrored ? 1 : parent.width - width - 1
                        anchors.verticalCenter: parent.verticalCenter
                        glyph: "chevron_down"
                        hint: qsTr("Choose a model")
                        onClicked: dialog.chooseModel()
                    }
                }
                ActionButton {
                    id: refreshModels
                    objectName: "fetchModels"
                    glyph: "refresh"
                    text: qsTr("Fetch models")
                    enabled: !dialog.fetchingModels && !dialog.backend.credentialBusy && !!endpoint.text.trim()
                    onClicked: dialog.fetchModels()
                }
                ModelPicker {
                    id: picker
                    parent: modelRow
                    fetching: dialog.fetchingModels
                    currentId: modelName.text.trim()
                    onClosed: if (dialog.fetchingModels) dialog.invalidateModels()
                    onSelected: (modelId, tokens, caps) => {
                        // An ID-only list must not forget a lower limit already
                        // reported for this model on this server.
                        const same = modelName.text.trim() === modelId
                        const window = tokens || (same ? dialog.serverWindow : 0)
                        const metadata = same ? Object.assign({}, dialog.capabilities, caps) : caps
                        modelName.text = modelId
                        dialog.selectModel(window, metadata, same && !dialog.usingDefaults)
                        dialog.checkLimit()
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
                    text: dialog.usingDefaults ? qsTr("Check server limits") : qsTr("Follow model context limit")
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
                    Layout.alignment: Qt.AlignTop
                    showPresets: !dialog.usingDefaults
                    onManualSelection: dialog.useManualLimit()
                    Layout.fillWidth: true
                }
                ContextWindowField {
                    id: outputSize
                    output: true
                    showPresets: !dialog.usingDefaults
                    onManualSelection: dialog.usingDefaults = false
                    contextTokens: Number(contextSize.text)
                    label: outputLabel.text
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignTop
                }
            }
            Label {
                textFormat: Text.PlainText
                objectName: "tokenLimitError"
                visible: dialog.invalidLimits && !!dialog.baseline.outputTokens
                text: qsTranslate("neverd::harness::ModelProfile", "The context window must be larger than the output limit, and both must be positive integers.")
                color: Theme.error
                font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Label {
                textFormat: Text.PlainText
                objectName: "chatOutputLimit"
                readonly property int ceiling: dialog.capabilities.max_output_tokens || 0
                visible: ceiling > 0 && dialog.validTokenPair
                text: qsTr("Chat output: %1 · Server maximum: %2")
                      .arg(Math.min(Number(outputSize.text), ceiling).toLocaleString(Qt.locale(), "f", 0))
                      .arg(ceiling.toLocaleString(Qt.locale(), "f", 0))
                color: Theme.secondary; font.pointSize: Theme.smallPointSize; wrapMode: Text.Wrap; Layout.fillWidth: true
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                ActionButton {
                    id: limitsHelp
                    text: qsTr("How limits work")
                    glyph: checked ? "chevron_down" : "chevron_right"
                    checkable: true
                    font.pointSize: Theme.smallPointSize
                    implicitHeight: Theme.navigationHeight
                    Layout.maximumWidth: form.availableWidth / 2
                }
                Item { visible: dialog.defaults.known; Layout.fillWidth: true }
                CheckField {
                    objectName: "useModelDefaults"
                    visible: dialog.defaults.known
                    Layout.maximumWidth: form.availableWidth / 2
                    text: qsTr("Use model defaults")
                    checked: dialog.usingDefaults
                    onToggled: {
                        if (checked) dialog.useDefaults()
                        else dialog.usingDefaults = false
                    }
                }
                Label {
                    objectName: "outputDefault"
                    visible: !dialog.defaults.known && !!dialog.baseline.outputTokens
                    text: qsTr("Default output: %1 tokens").arg(dialog.defaults.outputTokens.toLocaleString(Qt.locale(), "f", 0))
                    textFormat: Text.PlainText
                    color: Theme.secondary
                    font.pointSize: Theme.smallPointSize
                    horizontalAlignment: Text.AlignRight
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
            }
            Label {
                visible: limitsHelp.checked
                textFormat: Text.PlainText
                text: qsTr("Output space is reserved, and context is compacted automatically at 80% of the available input allowance. Compaction keeps the current question, key evidence and the latest complete calls; the original records stay in the project. Server-reported usage calibrates the local estimate.")
                color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true
            }
            Label { textFormat: Text.PlainText; text: qsTr("External MCP server executable"); color: Theme.secondary; font.pointSize: Theme.smallPointSize; Layout.topMargin: 8 }
            Field { id: mcp; Layout.fillWidth: true; placeholderText: qsTr("Leave empty to use built-in NeverD tools") }
            Label { textFormat: Text.PlainText; text: qsTr("Analysis uses NeverD tools. Each object runs in its own process, and files are opened read-only."); color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceSmall
                spacing: Theme.spaceSmall
                ActionButton {
                    id: advanced
                    objectName: "advancedSettings"
                    property bool expanded: true
                    Accessible.expandable: true
                    Accessible.expanded: expanded
                    text: qsTr("Advanced run settings")
                    font.weight: Font.Medium
                    glyph: expanded ? "chevron_down" : "chevron_right"
                    onClicked: expanded = !expanded
                    Layout.maximumWidth: form.availableWidth
                }
                Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.softLine }
            }
            GridLayout {
                visible: advanced.expanded
                columns: 2
                uniformCellWidths: true
                Layout.fillWidth: true
                columnSpacing: Theme.spaceMedium
                rowSpacing: Theme.spaceSmall
                component Caption: Label {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignBottom
                    textFormat: Text.PlainText
                    color: Theme.secondary
                    font.pointSize: Theme.smallPointSize
                    wrapMode: Text.Wrap
                }
                Caption { id: timeoutLabel; text: qsTr("Request timeout · seconds") }
                Caption { id: agentsLabel; text: qsTr("Concurrent analysis tasks") }
                Field {
                    id: timeout
                    Accessible.name: timeoutLabel.text
                    validator: IntValidator { bottom: 1 }
                    Layout.fillWidth: true
                }
                Field {
                    id: agents
                    Accessible.name: agentsLabel.text
                    validator: IntValidator { bottom: 1 }
                    Layout.fillWidth: true
                }
                Caption { id: depthLabel; text: qsTr("Maximum subtask depth") }
                Caption { id: effortLabel; text: qsTr("Reasoning effort") }
                Field {
                    id: depth
                    Accessible.name: depthLabel.text
                    validator: IntValidator { bottom: 0 }
                    Layout.fillWidth: true
                }
                ChoiceField {
                    id: effort
                    objectName: "modelReasoningEffort"
                    Accessible.name: effortLabel.text
                    readonly property string defaultKey: dialog.nativeDeepSeek ? "high" : (dialog.capabilities.effort?.default_level || "")
                    model: dialog.efforts.map(key => key === "" && defaultKey
                        ? dialog.effortLabels[""] + " · " + dialog.effortLabels[defaultKey]
                        : dialog.effortLabels[key])
                    currentIndex: Math.max(0, dialog.efforts.indexOf(dialog.nativeDeepSeek && dialog.selectedEffort === "medium" ? "high" : dialog.selectedEffort))
                    onActivated: index => dialog.selectedEffort = dialog.efforts[index]
                    Layout.fillWidth: true
                }
                Caption {
                    id: versionLabel
                    visible: dialog.selectedProtocol === "messages"
                    Layout.columnSpan: 2
                    text: qsTr("Anthropic API version")
                }
                Field {
                    id: version
                    objectName: "modelApiVersion"
                    Accessible.name: versionLabel.text
                    visible: dialog.selectedProtocol === "messages"
                    Layout.columnSpan: 2
                    Layout.fillWidth: true
                    onTextEdited: dialog.serverChanged()
                    onEditingFinished: dialog.checkLimit()
                }
                Caption {
                    id: tokenFieldLabel
                    visible: dialog.selectedProtocol === "chat-completions"
                    Layout.columnSpan: 2
                    text: qsTr("Chat output field")
                }
                ChoiceField {
                    id: tokenField
                    objectName: "modelChatOutputField"
                    Accessible.name: tokenFieldLabel.text
                    visible: dialog.selectedProtocol === "chat-completions"
                    Layout.columnSpan: 2
                    model: [qsTr("Automatic")].concat(dialog.tokenFields.slice(1))
                    Layout.fillWidth: true
                }
            }
            Label {
                textFormat: Text.PlainText
                visible: advanced.expanded
                text: qsTr("The main conversation works directly. It can start optional subtasks when useful. Set concurrency to 1 or subtask depth to 0 to disable them. Ordinary questions have no cumulative token limit. Goals keep their configured budgets.")
                color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true
            }
            Label { textFormat: Text.PlainText; text: backend.connectionStatus; visible: text.length > 0; color: Theme.text; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Label { textFormat: Text.PlainText; text: backend.credentialStatus; visible: text.length > 0; color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
            ActionButton {
                text: qsTr("Reload key from system keychain")
                visible: dialog.hasSavedKey
                enabled: !backend.credentialBusy
                Layout.maximumWidth: form.availableWidth
                onClicked: backend.reloadCredential()
            }
            Label { textFormat: Text.PlainText; text: qsTr("After saving, new tasks use the new settings; running tasks keep their original settings."); color: Theme.secondary; wrapMode: Text.Wrap; font.pointSize: Theme.smallPointSize; Layout.fillWidth: true }
        }
    }
    footer: RowLayout {
        id: modelActions
        readonly property real buttonWidth: Math.max(cancelButton.implicitWidth, saveButton.implicitWidth)
        spacing: Theme.spaceSmall
        ActionButton {
            Layout.leftMargin: Theme.dialogPadding; Layout.bottomMargin: Theme.dialogPadding - 4
            quiet: !backend.testingConnection
            text: backend.testingConnection ? qsTr("Stop test") : qsTr("Test connection")
            enabled: backend.testingConnection || dialog.validTokenPair
            onClicked: backend.testingConnection ? backend.cancelConnectionTest() : backend.testConnection(dialog.values(), secret.text, removeKey.checked)
        }
        Item { Layout.fillWidth: true }
        ActionButton {
            id: cancelButton
            compactFace: true
            font.pointSize: Theme.smallPointSize
            Layout.preferredWidth: modelActions.buttonWidth
            Layout.bottomMargin: Theme.dialogPadding - 4
            text: qsTr("Cancel")
            onClicked: dialog.close()
        }
        ActionButton {
            id: saveButton
            compactFace: true
            font.pointSize: Theme.smallPointSize
            objectName: "saveModelSettings"
            Layout.preferredWidth: modelActions.buttonWidth
            Layout.rightMargin: Theme.dialogPadding
            Layout.bottomMargin: Theme.dialogPadding - 4
            text: qsTr("Save")
            primary: true
            enabled: !backend.credentialBusy && dialog.contextReady && dialog.validTokenPair
            onClicked: backend.updateModelSettings(dialog.values(), secret.text, removeKey.checked, mcp.text)
        }
    }
}
