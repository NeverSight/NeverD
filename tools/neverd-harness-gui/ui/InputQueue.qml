import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Rectangle {
    id: queue
    required property var backend
    property bool side: false
    property var inputs: []
    property var rowInputs: []
    property bool active: false
    property bool paused: false
    readonly property bool queueing: active || inputs.length > 0
    readonly property var run: active ? (side ? backend.sideChat : backend)?.contextUsage?.run : null
    signal discardRequested(string inputId)
    signal resumeRequested()

    visible: inputs.length > 0
    implicitHeight: panel.implicitHeight + 2 * Theme.spaceTiny
    color: Theme.chip
    radius: Theme.radius
    border.width: Theme.highContrast ? 1 : 0
    border.color: Theme.inputLine
    onInputsChanged: {
        // The draft and the queue share a notification. Typing should not
        // recreate a focused or pressed button on an unchanged row. Only
        // the text of a captured input can be edited in place.
        if (inputs.length !== rowInputs.length || inputs.some((item, i) =>
                item.id !== rowInputs[i].id || item.text !== rowInputs[i].text))
            rowInputs = inputs.slice()
        if (!inputs.length) fold.checked = false
        if (editor.visible && !inputs.some(item => item.id === editor.entry.id))
            editor.close()
    }
    onVisibleChanged: if (!visible) editor.close()

    function move(inputId, direction, reason) {
        if (!backend.updateQueuedInput(inputId, direction, "", side)) return
        // The workspace publishes a new list. Follow the message, not
        // the old row number or the delegate that initiated the move.
        Qt.callLater(() => {
            const index = inputs.findIndex(item => item.id === inputId)
            if (index < 0 || !rows.visible) return
            rows.currentIndex = index
            rows.positionViewAtIndex(index, ListView.Contain)
            rows.forceActiveFocus(reason)
        })
    }

    component QueueTool: ActionButton {
        groupedTool: true
        implicitHeight: Theme.navigationHeight
        clipGlyph: Theme.clipsGlyph(this, rows)
    }

    ColumnLayout {
        id: panel
        anchors.fill: parent
        anchors.margins: Theme.spaceTiny
        spacing: 0
        // The translated header must not widen the list in a side chat.
        // Keep the count and shorten the verb before eliding either one.
        Item {
            id: header
            Layout.fillWidth: true
            implicitHeight: Theme.navigationHeight
            ActionButton {
                id: fold
                anchors.left: parent.left
                width: Math.min(implicitWidth, Math.max(0, header.width - dispatch.width - Theme.spaceSmall))
                objectName: "foldQueuedInputs"
                checkable: true
                glyph: checked ? "chevron_right" : "chevron_down"
                text: (queue.paused ? qsTr("Queued: %1 · Paused") : qsTr("Queued: %1")).arg(queue.inputs.length)
                font.pointSize: Theme.smallPointSize
                implicitHeight: Theme.navigationHeight
            }
            ActionButton {
                id: dispatch
                anchors.right: parent.right
                width: Math.min(implicitWidth, header.width / 2)
                leftPadding: Theme.spaceSmall
                rightPadding: Theme.spaceSmall
                objectName: "toggleQueueDispatch"
                readonly property bool canPause: queue.active && !queue.paused
                hint: canPause ? qsTr("Pause queue") : qsTr("Resume queue")
                TextMetrics { id: fullLabel; font: dispatch.font; text: dispatch.hint }
                text: fullLabel.advanceWidth + leftPadding + rightPadding + fold.implicitWidth + Theme.spaceSmall <= header.width
                      ? hint : canPause ? qsTranslate("GoalStrip", "Pause") : qsTranslate("GoalStrip", "Resume")
                font.pointSize: Theme.smallPointSize
                compactFace: true
                implicitHeight: Theme.navigationHeight
                onClicked: {
                    if (!queue.inputs.length) return
                    if (canPause) queue.backend.updateQueuedInput(queue.inputs[0].id, "pause", "", queue.side)
                    else queue.resumeRequested()
                }
            }
        }
        ScrollList {
            id: rows
            objectName: "queuedInputs"
            visible: !fold.checked
            Layout.fillWidth: true
            // Budget a fifth of the pane, including the header. Keep
            // one full row usable even at a large interface font size.
            readonly property int capacity: Math.min(3, Math.max(1,
                Math.floor(((queue.parent?.height || 0) / 5 - 2 * Theme.spaceTiny) / Theme.navigationHeight) - 1))
            Layout.preferredHeight: Math.min(capacity, count) * Theme.navigationHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            snapMode: ListView.SnapToItem
            model: queue.rowInputs
            wheelStep: Math.max(1, capacity - 1) * Theme.navigationHeight
            bar.policy: count > capacity ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            delegate: ItemDelegate {
                id: row
                required property var modelData
                required property int index
                objectName: "queuedInput-" + index
                readonly property bool controls: tracking.hovered || visualFocus || upButton.visualFocus
                                                 || downButton.visualFocus || steer.visualFocus
                                                 || edit.visualFocus || remove.visualFocus
                readonly property bool canSteer: !!queue.run?.canSteer && !modelData.textRecovery
                                                 && modelData.objectId === queue.run.objectId
                readonly property real reorderWidth: rows.count > 1 ? upButton.implicitWidth + downButton.implicitWidth : 0
                // Reserve a readable excerpt and the reorder pair even at rest.
                readonly property real commandSpace: availableWidth - Math.max(Theme.iconSize, number.implicitWidth)
                    - Theme.spaceSmall - 3 * Theme.iconSize - reorderWidth - remove.implicitWidth
                readonly property string modifier: Qt.platform.os === "osx" ? "⌥" : "Alt+"
                readonly property string editHint: queue.paused ? qsTr("Edit queued message") : qsTr("Pause queue and edit")
                width: rows.width - (rows.count > rows.capacity ? rows.ScrollBar.vertical.width : 0)
                height: Theme.navigationHeight
                padding: 0
                leftPadding: Theme.spaceSmall
                focusPolicy: Qt.StrongFocus
                Accessible.name: editHint + ": " + modelData.text
                onClicked: editor.begin(modelData)
                Keys.onPressed: event => {
                    if (event.modifiers === Qt.AltModifier && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)) {
                        event.accepted = true
                        queue.move(modelData.id, event.key === Qt.Key_Up ? "up" : "down", Qt.TabFocusReason)
                    } else if (activeFocus && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                        event.accepted = true
                        if (event.isAutoRepeat) return
                        const modifiers = event.modifiers & ~Qt.KeypadModifier
                        if (modifiers === (Qt.ControlModifier | Qt.ShiftModifier)) {
                            if (canSteer) queue.backend.steerQueuedInput(modelData.id, queue.run.id, queue.side)
                        } else if (modifiers === Qt.NoModifier) editor.begin(modelData)
                    }
                }
                HoverHandler { id: tracking }
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: row.down ? Theme.pressed : row.controls ? Theme.hover : "transparent"
                    border.width: row.visualFocus ? 1 : 0
                    border.color: Theme.focusBorder
                }
                contentItem: RowLayout {
                    spacing: 0
                    Label {
                        id: number
                        textFormat: Text.PlainText
                        text: row.index + 1
                        color: Theme.quiet
                        font.pointSize: Theme.smallPointSize
                        horizontalAlignment: Text.AlignHCenter
                        Layout.minimumWidth: Theme.iconSize
                        Layout.rightMargin: Theme.spaceSmall
                    }
                    Label {
                        id: preview
                        objectName: "queuedPreview-" + row.index
                        textFormat: Text.PlainText
                        text: row.modelData.text.trim().replace(/\s+/g, " ")
                        elide: Text.ElideRight
                        color: row.controls ? Theme.text : Theme.secondary
                        font.pointSize: Theme.smallPointSize
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        // Keep the same excerpt when hover or keyboard focus reveals the arrows.
                        Layout.rightMargin: row.controls ? 0 : row.reorderWidth
                        HoverHandler { id: previewHover }
                        ThemedToolTip {
                            visible: preview.truncated && previewHover.hovered && !editor.visible
                            text: preview.text
                            maximumLineCount: 3
                            elide: Text.ElideRight
                        }
                    }
                    QueueTool {
                        id: upButton
                        visible: row.controls && rows.count > 1
                        enabled: row.index > 0
                        glyph: "chevron_down"
                        rotation: 180
                        hint: qsTr("Move up") + " · " + row.modifier + "↑"
                        onClicked: queue.move(row.modelData.id, "up", focusReason)
                    }
                    QueueTool {
                        id: downButton
                        objectName: "moveQueuedDown-" + row.index
                        visible: row.controls && rows.count > 1
                        enabled: row.index + 1 < rows.count
                        glyph: "chevron_down"
                        hint: qsTr("Move down") + " · " + row.modifier + "↓"
                        onClicked: queue.move(row.modelData.id, "down", focusReason)
                    }
                    QueueTool {
                        id: steer
                        objectName: "steerQueuedInput-" + row.index
                        visible: row.canSteer
                        property string pressedRun: ""
                        TextMetrics { id: verb; font: steer.font; text: qsTr("Steer") }
                        text: verb.advanceWidth + 2 * Theme.spaceSmall + edit.implicitWidth <= row.commandSpace
                              ? verb.text : ""
                        glyph: labelled ? "" : "send"
                        groupedTool: !labelled
                        quiet: true
                        leftPadding: labelled ? Theme.spaceSmall : 7
                        rightPadding: leftPadding
                        font.pointSize: Theme.smallPointSize
                        hint: qsTranslate("Conversation", "Add to the current task")
                              + (Qt.platform.os === "osx" ? " · ⇧⌘↩" : " · Ctrl+Shift+Enter")
                        onPressed: pressedRun = queue.run.id
                        onClicked: queue.backend.steerQueuedInput(row.modelData.id, pressedRun, queue.side)
                    }
                    QueueTool {
                        id: edit
                        // The row itself still opens the editor in a narrow pane.
                        visible: !row.canSteer || row.commandSpace >= implicitWidth + steer.implicitWidth
                        glyph: "edit"
                        hint: row.editHint
                        onClicked: editor.begin(row.modelData)
                    }
                    QueueTool {
                        id: remove
                        glyph: "close_small"
                        hint: qsTr("Remove from queue")
                        onClicked: queue.discardRequested(row.modelData.id)
                    }
                }
            }
        }
    }

    // Keep the editor outside the delegate: progress and queue changes can
    // recreate rows. Saving changes only this request; it never starts a run.
    Popup {
        id: editor
        property var entry: null
        property bool failed: false
        function begin(item) {
            if (!queue.backend.updateQueuedInput(item.id, "pause", "", queue.side)) return
            entry = item
            body.text = item.text
            body.cursorPosition = body.length
            failed = false
            open()
            body.forceActiveFocus()
        }
        function save() {
            if (!saveButton.enabled) return
            if (queue.backend.updateQueuedInput(entry.id, "edit", body.text, queue.side)) close()
            else failed = true
        }
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: parent ? Math.min(520, parent.width - 40) : 0
        padding: Theme.spaceMedium
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        onClosed: { entry = null; body.clear() }
        Overlay.modal: ModalDim {}
        background: Surface { glass: true }
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            Label {
                textFormat: Text.PlainText
                text: qsTr("Edit queued message")
                font.weight: Font.DemiBold
                color: Theme.text
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            ScrollPane {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(180, queue.Window.height * 0.25)
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                TextArea {
                    id: body
                    objectName: "queuedInputEditor"
                    Accessible.name: qsTr("Edit queued message")
                    ContextMenu.menu: EditMenu { editor: body }
                    textFormat: TextEdit.PlainText
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    font.pointSize: Theme.bodyPointSize
                    padding: Theme.spaceMedium
                    color: Theme.text
                    selectionColor: Theme.passageSelection
                    selectedTextColor: Theme.passageSelectionText
                    background: InputSurface { focused: body.activeFocus; hovered: body.enabled && body.hovered }
                    onTextChanged: editor.failed = false
                    Keys.onPressed: event => {
                        if (inputMethodComposing) return
                        if ((event.key === Qt.Key_Enter || event.key === Qt.Key_Return)
                                && event.modifiers === Qt.ControlModifier) {
                            event.accepted = true
                            if (!event.isAutoRepeat) editor.save()
                        }
                    }
                }
            }
            ContextChips {
                references: editor.entry?.context || []
                removable: false
                Layout.fillWidth: true
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: editor.failed ? qsTranslate("ChatTranscript", "Could not save this edit.")
                                    : qsTr("Queue paused. Resume when ready.")
                color: editor.failed ? Theme.error : Theme.secondary
                font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap
            }
            RowLayout {
                readonly property real buttonWidth: Math.max(cancelButton.implicitWidth, saveButton.implicitWidth)
                Layout.alignment: Qt.AlignRight
                spacing: 6
                ActionButton {
                    id: cancelButton
                    compactFace: true
                    font.pointSize: Theme.smallPointSize
                    Layout.preferredWidth: parent.buttonWidth
                    text: qsTranslate("Main", "Cancel")
                    hint: text + " · Esc"
                    onClicked: editor.close()
                }
                ActionButton {
                    id: saveButton
                    objectName: "saveQueuedInput"
                    compactFace: true
                    primary: true
                    font.pointSize: Theme.smallPointSize
                    Layout.preferredWidth: parent.buttonWidth
                    text: qsTranslate("FunctionModesEditor", "Save")
                    hint: text + " · " + (Qt.platform.os === "osx" ? "⌘↵" : "Ctrl+↵")
                    enabled: !body.inputMethodComposing && body.text.trim().length > 0 && body.text !== editor.entry?.text
                    onClicked: editor.save()
                }
            }
        }
    }
}
