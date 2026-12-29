pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Both composers use this sheet. Opening it only reads the active chat;
// the provider is contacted only on an explicit model-list request.
SheetDialog {
    id: dialog
    required property var backend
    signal globalRequested()
    property var target: ({})
    property var global: ({})
    property int listId: 0
    property bool fetching: false
    property string issue: ""
    property string effort: ""
    readonly property string selectedModel: followModel.checked ? global.model || "" : modelId.text.trim()
    readonly property var metadata: selectedModel === global.model ? global.capabilities || ({})
        : picker.models.find(entry => entry.id === selectedModel)?.capabilities
            || (selectedModel === target.model ? target.capabilities : null) || ({})
    readonly property bool nativeDeepSeek: !!global.url &&
        backend.modelDefaults(selectedModel, global.url, 0, 0).deepSeekServer
    modal: true
    focus: true
    Overlay.modal: ModalDim {}
    width: Math.min(Math.max(466, Theme.baseMetrics.height * 24), parent.width - 32)
    height: Math.min(implicitHeight, parent.height - 32)
    horizontalPadding: 0
    topPadding: Theme.spaceTiny
    bottomPadding: Theme.spaceSmall
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetHeading {
        glyph: "options"
        ink: Theme.workspaceInk(glyph)
        text: qsTr("Model for this chat")
    }

    function showFor(side, focusEffort = false) {
        const chat = side ? backend.sideSessionModel : backend.sessionModel
        if (!backend.modelConfigured || !chat?.projectId) {
            globalRequested()
            return
        }
        target = chat
        global = backend.modelSettings
        issue = ""
        picker.models = []
        modelId.text = chat.model
        followModel.checked = chat.overrides.model === undefined
        followEffort.checked = chat.overrides.effort === undefined
        effort = chat.effort
        open()
        if (focusEffort) level.forceActiveFocus(Qt.ShortcutFocusReason)
        else {
            modelId.forceActiveFocus(Qt.OtherFocusReason)
            modelId.selectAll()
        }
    }
    function save() {
        if (!saveButton.enabled) return
        const overrides = {}
        if (!followModel.checked) overrides.model = selectedModel
        if (!followEffort.checked) overrides.effort = effort
        if (backend.updateSessionModel({projectId: target.projectId, sessionId: target.sessionId,
                                        side: target.side, overrides: overrides}))
            close()
    }
    function choose() {
        if (fetching || backend.credentialBusy) return
        issue = ""
        if (!picker.models.length) {
            fetching = true
            ++listId
            picker.show()
            backend.requestModelList(listId, global, "", false)
        } else {
            picker.show()
        }
    }
    function cancelList() {
        if (!fetching) return
        fetching = false
        backend.cancelModelList()
    }
    onClosed: {
        picker.close()
        cancelList()
        picker.models = []
    }
    Connections {
        target: dialog.backend
        function onModelListResolved(requestId, models, error) {
            if (!dialog.visible || requestId !== dialog.listId || !dialog.fetching) return
            dialog.fetching = false
            dialog.issue = error
            if (error && !models.length) picker.close()
            else picker.models = models
        }
        function onSessionModelChanged() {
            if (!dialog.visible) return
            const chat = dialog.target.side ? dialog.backend.sideSessionModel : dialog.backend.sessionModel
            const current = dialog.backend.modelSettings
            if (chat?.sessionId !== dialog.target.sessionId || chat?.projectId !== dialog.target.projectId ||
                current.url !== dialog.global.url || current.protocol !== dialog.global.protocol ||
                !!current.autoProtocol !== !!dialog.global.autoProtocol)
                dialog.close()
        }
    }
    // The two controls share a caption. Mark the whole keyboard target
    // and let the check alone say whether this field follows the profile.
    component FollowCheck: CheckField {
        id: option
        required property string fieldName
        text: qsTr("Follow global")
        Accessible.name: fieldName + " · " + text
        font.pointSize: Theme.smallPointSize
        padding: Theme.spaceTiny
        horizontalPadding: Theme.spaceSmall
        Layout.maximumWidth: form.availableWidth * 0.64
        background: Rectangle {
            radius: Theme.toolRadius
            color: option.down ? Theme.pressed : option.hovered ? Theme.hover : "transparent"
            border.width: option.visualFocus || (Theme.highContrast && option.hovered) ? 1 : 0
            border.color: option.visualFocus ? Theme.quietFocus : Theme.toolHoverBorder
        }
    }
    contentItem: FormScrollView {
        id: form
        ColumnLayout {
            width: form.availableWidth
            spacing: Theme.spaceSmall
            Label {
                text: qsTr("Uses your global provider. Changes apply to the next request in this chat.")
                color: Theme.secondary
                textFormat: Text.PlainText
                font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceMedium
                spacing: Theme.spaceSmall
                FormLabel {
                    id: modelLabel
                    text: qsTranslate("ModelSettings", "Model name")
                    Layout.alignment: Qt.AlignVCenter
                }
                FollowCheck {
                    id: followModel
                    objectName: "sessionFollowModel"
                    fieldName: modelLabel.text
                    onToggled: {
                        dialog.issue = ""
                        if (checked) modelId.text = dialog.global.model
                        else {
                            modelId.forceActiveFocus()
                            modelId.selectAll()
                        }
                    }
                }
            }
            Field {
                id: modelId
                objectName: "sessionModelName"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                Accessible.name: modelLabel.text
                placeholderText: qsTranslate("ModelSettings", "Model ID used by the server")
                rightPadding: LayoutMirroring.enabled ? 10 : openPicker.width + 4
                leftPadding: LayoutMirroring.enabled ? openPicker.width + 4 : 10
                onTextEdited: {
                    followModel.checked = false
                    dialog.issue = ""
                }
                onAccepted: dialog.save()
                Keys.onDownPressed: dialog.choose()
                ActionButton {
                    id: openPicker
                    objectName: "sessionModelList"
                    glyph: "chevron_down"
                    hint: qsTranslate("ModelSettings", "Choose a model")
                    checked: picker.visible
                    enabled: !dialog.backend.credentialBusy && !dialog.fetching
                    x: mirrored ? 1 : parent.width - width - 1
                    anchors.verticalCenter: parent.verticalCenter
                    onClicked: dialog.choose()
                }
                ModelPicker {
                    id: picker
                    parent: modelId
                    currentId: dialog.selectedModel
                    fetching: dialog.fetching
                    rowLimit: 5
                    onClosed: dialog.cancelList()
                    onSelected: model => {
                        modelId.text = model
                        followModel.checked = false
                        modelId.forceActiveFocus()
                    }
                }
            }
            Label {
                visible: !!text
                text: dialog.issue
                textFormat: Text.PlainText
                color: Theme.error
                font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceSmall
                spacing: Theme.spaceSmall
                FormLabel {
                    id: effortLabel
                    text: qsTranslate("ModelSettings", "Reasoning effort")
                    Layout.alignment: Qt.AlignVCenter
                }
                FollowCheck {
                    id: followEffort
                    objectName: "sessionFollowEffort"
                    fieldName: effortLabel.text
                    onToggled: if (checked) dialog.effort = dialog.target.globalEffort
                }
            }
            ReasoningChoice {
                id: level
                objectName: "sessionEffort"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                capabilities: dialog.metadata
                nativeDeepSeek: dialog.nativeDeepSeek
                selection: dialog.effort
                onLevelsChanged: {
                    if (dialog.opened && !followEffort.checked && !levels.includes(dialog.effort))
                        dialog.effort = ""
                }
                onPicked: key => {
                    followEffort.checked = false
                    dialog.effort = key
                }
            }
        }
    }
    footer: RowLayout {
        id: actions
        readonly property real buttonWidth: Math.max(cancelButton.implicitWidth, saveButton.implicitWidth)
        spacing: Theme.spaceSmall
        ActionButton {
            quiet: true
            glyph: "settings"
            glyphColor: Theme.workspaceInk(glyph)
            wrapLabel: true
            text: qsTr("Global model settings…")
            objectName: "sessionGlobalSettings"
            font.pointSize: Theme.smallPointSize
            Layout.leftMargin: Theme.dialogPadding - Theme.spaceSmall
            Layout.minimumWidth: 0
            Layout.fillWidth: true
            Layout.maximumWidth: implicitWidth
            Layout.topMargin: Theme.spaceMedium
            Layout.bottomMargin: Theme.spaceMedium
            onClicked: { dialog.close(); dialog.globalRequested() }
        }
        Item { Layout.fillWidth: true }
        ActionButton {
            id: cancelButton
            objectName: "cancelSessionModel"
            compactFace: true
            Layout.preferredWidth: actions.buttonWidth
            text: qsTranslate("ModelSettings", "Cancel")
            font.pointSize: Theme.smallPointSize
            Layout.topMargin: Theme.spaceMedium
            Layout.bottomMargin: Theme.spaceMedium
            onClicked: dialog.close()
        }
        ActionButton {
            id: saveButton
            compactFace: true
            Layout.preferredWidth: actions.buttonWidth
            text: qsTranslate("ModelSettings", "Save")
            objectName: "saveSessionModel"
            primary: true
            enabled: !!dialog.selectedModel && !dialog.fetching &&
                (followEffort.checked || level.levels.includes(dialog.effort))
            font.pointSize: Theme.smallPointSize
            Layout.rightMargin: Theme.dialogPadding
            Layout.topMargin: Theme.spaceMedium
            Layout.bottomMargin: Theme.spaceMedium
            onClicked: dialog.save()
        }
    }
}
