import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Saving the optional tool and sending a manual question are separate actions.
// Neither action changes the chat model or sends the user's composer draft.
Dialog {
    id: dialog
    required property var editor
    readonly property var backend: editor.transcript?.backend ?? null
    property var baseline: ({})
    property string request: ""
    property string question: ""
    property string failure: ""
    property bool answered: false
    property int lookup: 0
    readonly property bool waiting: !!request
    readonly property bool dirty: automatic.checked !== !!baseline.automaticAdvisor
                                  || assess.checked !== !!baseline.effortAdvisor
                                  || model.text.trim() !== (baseline.advisorModel || "")
    readonly property bool ready: !!model.text.trim() && !model.inputMethodComposing
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(560, parent ? parent.width - 48 : 560)
    height: Math.min(implicitHeight, parent ? parent.height - 48 : implicitHeight)
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    padding: Theme.spaceMedium
    horizontalPadding: 0
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }

    function openWith(value) {
        if (!backend) return
        baseline = backend.modelSettings
        model.text = baseline.advisorModel || ""
        automatic.checked = !!baseline.automaticAdvisor
        assess.checked = !!baseline.effortAdvisor
        body.text = value
        body.cursorPosition = body.length
        answered = false
        failure = ""
        open()
    }
    function chooseModel() {
        if (!picker.models.length && !lookup) {
            lookup = Math.max(1, Date.now() % 2147483647)
            failure = ""
            backend.requestModelList(lookup, baseline, "", false)
        }
        picker.show()
    }
    function stop() {
        const id = request
        request = ""
        if (id) backend.cancelAdvisor(id)
    }
    onOpened: {
        form.scrollToStart()
        if (!model.text) model.forceActiveFocus()
        else body.forceActiveFocus()
    }
    onClosed: {
        stop()
        picker.close()
        picker.models = []
        body.clear()
        question = ""
    }
    Connections {
        target: dialog.visible ? dialog.backend : null
        function onModelListResolved(id, models, error) {
            if (id !== dialog.lookup) return
            dialog.lookup = 0
            if (error) {
                picker.close()
                dialog.failure = error
            } else picker.models = models
        }
        function onAdvisorResolved(id, text, error) {
            if (!dialog.request || id !== dialog.request) return
            dialog.request = ""
            dialog.failure = error
            if (!text) return
            dialog.answered = true
            body.text = text
            body.cursorPosition = 0
            body.forceActiveFocus()
        }
    }
    contentItem: FormScrollView {
        id: form
        ColumnLayout {
            width: form.availableWidth
            spacing: Theme.spaceSmall
            RowLayout {
                Layout.fillWidth: true
                SheetHeading {
                    glyph: "comment"
                    padding: 0
                    text: qsTr("Advisor")
                    Layout.maximumWidth: form.availableWidth * 0.6
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignRight
                    textFormat: Text.PlainText
                    text: dialog.baseline.url || ""
                    font.pointSize: Theme.smallPointSize
                    color: Theme.secondary
                    elide: Text.ElideMiddle
                    ThemedToolTip { visible: hostHover.hovered && parent.truncated; text: parent.text }
                    HoverHandler { id: hostHover }
                }
            }
            Field {
                id: model
                objectName: "advisorModel"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                placeholderText: qsTranslate("ModelSettings", "Choose a model")
                Accessible.name: qsTranslate("ModelSettings", "Model name")
                readOnly: dialog.waiting || dialog.answered
                onTextChanged: if (text.trim() !== dialog.baseline.advisorModel) assess.checked = false
                rightPadding: LayoutMirroring.enabled ? 10 : openPicker.width + 4
                leftPadding: LayoutMirroring.enabled ? openPicker.width + 4 : 10
                Keys.onDownPressed: event => {
                    event.accepted = openPicker.enabled
                    if (event.accepted) dialog.chooseModel()
                }
                ActionButton {
                    id: openPicker
                    enabled: !model.readOnly && !!dialog.baseline.url
                    checked: picker.visible
                    x: mirrored ? 1 : parent.width - width - 1
                    anchors.verticalCenter: parent.verticalCenter
                    glyph: "chevron_down"
                    hint: qsTranslate("ModelSettings", "Choose a model")
                    onClicked: dialog.chooseModel()
                }
                ModelPicker {
                    id: picker
                    parent: model
                    fetching: !!dialog.lookup
                    currentId: model.text.trim()
                    onClosed: if (dialog.lookup) {
                        dialog.lookup = 0
                        dialog.backend.cancelModelList()
                    }
                    onSelected: modelId => model.text = modelId
                }
            }
            RowLayout {
                Layout.fillWidth: true
                CheckField {
                    id: automatic
                    objectName: "automaticAdvisor"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: qsTr("Allow automatic consultation")
                    enabled: !dialog.waiting && !dialog.answered
                }
                ActionButton {
                    objectName: "saveAdvisor"
                    ThemedToolTip { id: savedHint; delay: 0 }
                    compactFace: true
                    font.pointSize: Theme.smallPointSize
                    text: qsTranslate("ModelSettings", "Save")
                    enabled: dialog.dirty && !model.readOnly && !model.inputMethodComposing
                             && (!(automatic.checked || assess.checked) || dialog.ready)
                    onClicked: {
                        if (dialog.backend.configureAdvisorOptions(dialog.baseline.url, model.text.trim(),
                                                                   automatic.checked, assess.checked)) {
                            dialog.baseline = dialog.backend.modelSettings
                            dialog.failure = ""
                            savedHint.show(qsTr("Advisor settings saved"), 1600)
                        }
                    }
                }
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                text: qsTr("When enabled, the main model can send one question per turn, including relevant context. No advisor tools. Extra tokens apply.")
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
            }
            CheckField {
                id: assess
                objectName: "effortAdvisor"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: qsTr("Use advisor for Auto effort checks")
                enabled: !model.readOnly && dialog.ready
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                text: qsTr("For unclear tasks, send excerpts of the current and previous user prompts to the advisor instead of the main model for one billable check. The main model still answers.")
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
            }
            Rectangle {
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceTiny
                Layout.bottomMargin: Theme.spaceTiny
                implicitHeight: 1
                color: Theme.softLine
            }
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    color: Theme.text
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    text: dialog.waiting ? qsTranslate("neverd::harness::HarnessController", "Contacting the model.")
                        : dialog.answered ? qsTranslate("TurnUsageLabel", "Answer") : qsTr("One-time question")
                }
                ActionButton {
                    objectName: "advisorReplyAction"
                    ThemedToolTip { id: replyHint; delay: 0 }
                    glyph: dialog.answered ? "copy" : "plus"
                    text: dialog.answered ? qsTranslate("ChatTranscript", "Copy") : qsTr("Latest reply")
                    font.pointSize: Theme.smallPointSize
                    enabled: !dialog.waiting
                    onClicked: {
                        if (dialog.answered) {
                            dialog.editor.copyText(body.text)
                            return
                        }
                        const parts = dialog.editor.transcript.replyForCopy(1, true)
                        if (!parts.length) {
                            replyHint.show(qsTranslate("ChatComposer", "No matching completed reply in this chat."), 2200)
                            return
                        }
                        body.insert(body.length, (body.length ? "\n\n" : "") + parts[0].text)
                        body.forceActiveFocus()
                    }
                }
            }
            ScrollPane {
                wheelInput.outerWheel: form.wheelInput
                Layout.fillWidth: true
                Layout.preferredHeight: Math.max(136, Theme.baseMetrics.height * 8)
                clip: true
                TextArea {
                    id: body
                    objectName: "advisorText"
                    ContextMenu.menu: EditMenu { editor: body }
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.Wrap
                    padding: 10
                    readOnly: dialog.waiting || dialog.answered
                    selectByMouse: true
                    placeholderText: qsTr("Only this text will be sent. Your chat stays unchanged.")
                    placeholderTextColor: Theme.quiet
                    color: Theme.text
                    selectionColor: Theme.passageSelection
                    selectedTextColor: Theme.passageSelectionText
                    background: Rectangle {
                        radius: Theme.controlRadius
                        color: Theme.raised
                        border.color: Theme.fieldEdge(body.activeFocus, body.enabled && body.hovered)
                    }
                }
            }
            Label {
                visible: !!text
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Theme.error
                text: dialog.failure
            }
        }
    }
    footer: RowLayout {
        spacing: 6
        Item { Layout.fillWidth: true }
        ActionButton {
            objectName: "closeAdvisor"
            Layout.bottomMargin: Theme.spaceSmall
            compactFace: true
            font.pointSize: Theme.smallPointSize
            text: qsTranslate("WindowControl", "Close")
            onClicked: dialog.close()
        }
        ActionButton {
            objectName: "askAdvisor"
            Layout.rightMargin: Theme.dialogPadding
            Layout.bottomMargin: Theme.spaceSmall
            primary: !dialog.waiting
            compactFace: true
            font.pointSize: Theme.smallPointSize
            text: dialog.waiting ? qsTranslate("ChatComposer", "Cancel request")
                : dialog.answered ? qsTranslate("ToolCenter", "Back") : qsTr("Ask once")
            enabled: dialog.waiting || dialog.answered || (dialog.ready && !!body.text.trim() && !body.inputMethodComposing)
            onClicked: {
                if (dialog.waiting) dialog.stop()
                else if (dialog.answered) {
                    dialog.answered = false
                    dialog.failure = ""
                    body.text = dialog.question
                    body.forceActiveFocus()
                } else {
                    dialog.failure = ""
                    dialog.request = dialog.editor.conversationKey + ":" + Date.now()
                    dialog.question = body.text
                    dialog.backend.askAdvisor(dialog.request, dialog.baseline.url, model.text.trim(), dialog.question)
                }
            }
        }
    }
}
