pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// The channel is a separate, plain-text inbox. Never render remote Markdown
// or route a channel post to the chat composer or to a tool.
SheetDialog {
    id: dialog
    objectName: "crossMachine"
    required property var backend
    property string projectId
    property string sessionId
    property string issue
    property var replyTo: null
    readonly property var room: backend.activeProject.collaboration ?? null
    readonly property string connection: room?.connection ?? ""
    readonly property int sent: room?.sent ?? 0
    readonly property bool current: !!backend.activeProject.coordination
        && projectId === backend.activeId && sessionId === backend.activeProject.sessionId
    readonly property bool available: !!room?.actor && !room.busy && !room.retry
    readonly property bool answering: replyTo?.kind === "question" && !replyTo.answered
        && replyTo.assignee === room?.actor
    readonly property var last: visible ? backend.messages[backend.messages.length - 1] : null
    onCurrentChanged: if (!current && visible) close()
    onConnectionChanged: resetPost()
    onSentChanged: resetPost()
    onClosed: {
        token.clear()
        server.clear()
        channel.text = "general"
        resetPost()
    }

    function showForChat() {
        projectId = backend.activeId
        sessionId = backend.activeProject.sessionId
        issue = ""
        form.scrollToStart()
        open()
        if (!room) server.forceActiveFocus(Qt.TabFocusReason)
    }
    function resetPost() {
        replyTo = null
        ask.checked = false
        draft.clear()
        issue = ""
    }
    function run(action, fields = {}) {
        fields.action = action
        fields.connection = connection
        const ok = current && backend.collaboration(projectId, sessionId, fields)
        issue = ok ? "" : qsTr("Check the settings or message (up to 8192 UTF-8 bytes).")
        return ok
    }
    function join() {
        if (run("connect", {server: server.text.trim(), channel: channel.text.trim(),
                            token: token.text.trim()}))
            token.clear()
    }
    function send() {
        run("post", {post: {body: draft.text, reply_to: replyTo?.id ?? 0,
                           kind: answering ? "answer" : ask.checked ? "question" : "message"}})
    }

    modal: true
    focus: true
    Overlay.modal: ModalDim {}
    width: Math.min(Math.max(560, Theme.baseMetrics.height * 30), parent.width - 32)
    height: Math.min(implicitHeight, parent.height - 32)
    horizontalPadding: 0
    topPadding: Theme.spaceTiny
    bottomPadding: Theme.spaceSmall
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetHeading {
        glyph: "chats"
        ink: Theme.chatRowInk
        text: qsTr("Cross-machine collaboration")
    }

    component Detail: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        color: Theme.secondary
        textFormat: Text.PlainText
        font.pointSize: Theme.smallPointSize
        wrapMode: Text.Wrap
    }
    component Command: ActionButton {
        compactFace: true
        wrapLabel: true
        font.pointSize: Theme.smallPointSize
    }

    contentItem: FormScrollView {
        id: form
        ColumnLayout {
            width: form.availableWidth
            spacing: Theme.spaceSmall
            ColumnLayout {
                visible: !dialog.room
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Detail {
                    text: qsTr("Off by default. Connect this project until you disconnect or close it. Only messages you send here are shared. The token is not saved.")
                }
                FormLabel { text: qsTr("NeverD Collab server") }
                Field {
                    id: server
                    objectName: "collabServer"
                    Layout.fillWidth: true
                    placeholderText: "https://collab.example.org"
                    Accessible.name: qsTr("NeverD Collab server")
                    onAccepted: channel.forceActiveFocus()
                }
                FormLabel { text: qsTr("Channel") }
                Field {
                    id: channel
                    objectName: "collabChannel"
                    Layout.fillWidth: true
                    text: "general"
                    maximumLength: 64
                    Accessible.name: qsTr("Channel")
                    onAccepted: token.forceActiveFocus()
                }
                FormLabel { text: qsTr("Personal or agent token") }
                Field {
                    id: token
                    objectName: "collabToken"
                    Layout.fillWidth: true
                    echoMode: TextInput.Password
                    inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
                    Accessible.name: qsTr("Personal or agent token")
                    onAccepted: if (joinButton.enabled) dialog.join()
                }
            }
            Detail {
                visible: !!dialog.room
                text: [dialog.room?.server, "#" + (dialog.room?.channel || ""),
                       dialog.room?.actor].filter(Boolean).join("  ·  ")
            }
            Detail {
                visible: !!text
                color: Theme.text
                text: dialog.issue || (dialog.room?.retry ? qsTr("No receipt. Retry the same message or disconnect.")
                      : dialog.room?.issue === "access" ? qsTr("Access denied. Check the channel and token.")
                      : dialog.room?.issue === "conflict" ? qsTr("The channel changed. Refresh before sending.")
                      : dialog.room?.issue ? qsTr("Cannot read this server. Check the address and refresh.")
                      : dialog.room?.busy ? qsTranslate("ExecutionView", "Running") : "")
            }
            RowLayout {
                visible: !!dialog.room && !dialog.room.retry
                Layout.fillWidth: true
                Command {
                    text: qsTr("Older")
                    visible: !!dialog.room?.more
                    enabled: dialog.available
                    onClicked: dialog.run("older")
                }
                Command {
                    objectName: "collabLatest"
                    text: dialog.room?.issue ? qsTranslate("ToolCenter", "Refresh") : qsTr("Latest")
                    enabled: !dialog.room?.busy
                    onClicked: dialog.run("latest")
                }
                Command {
                    text: qsTr("Open questions")
                    visible: !!dialog.room?.actor
                    checked: dialog.room?.mode === "questions"
                    enabled: dialog.available
                    onClicked: dialog.run("questions")
                }
                Item { Layout.fillWidth: true }
                Command {
                    quiet: true
                    text: qsTr("Mark as read")
                    visible: !!dialog.room?.unread && dialog.room.mode === "latest"
                    enabled: dialog.available && !dialog.room?.issue
                    onClicked: dialog.run("read", {through: dialog.room.latest})
                }
            }
            ScrollPane {
                id: inbox
                visible: !!dialog.room?.actor
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(320, dialog.parent.height * 0.35)
                wheelInput.outerWheel: form.wheelInput
                contentWidth: availableWidth
                ColumnLayout {
                    width: inbox.availableWidth
                    spacing: Theme.spaceTiny
                    Detail {
                        visible: !entries.count
                        text: qsTr("No messages")
                    }
                    Repeater {
                        id: entries
                        model: dialog.visible ? (dialog.room?.messages || []) : []
                        delegate: ColumnLayout {
                            id: card
                            required property var modelData
                            readonly property var row: modelData
                            readonly property bool question: row.kind === "question" && !row.answered
                            Layout.fillWidth: true
                            spacing: Theme.spaceTiny
                            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.border }
                            RowLayout {
                                Layout.fillWidth: true
                                Detail {
                                    text: "#" + card.row.id + "   " + card.row.sender
                                        + (card.row.reply_to ? "   ↳ #" + card.row.reply_to : "")
                                        + (card.question ? "   → " + card.row.assignee + " ?" : "")
                                    color: Theme.emphasis
                                }
                                Command {
                                    quiet: true
                                    text: card.question && card.row.assignee === dialog.room?.actor
                                          ? qsTr("Answer") : qsTr("Reply")
                                    enabled: dialog.available
                                    onClicked: {
                                        dialog.replyTo = card.row
                                        ask.checked = false
                                        draft.forceActiveFocus()
                                    }
                                }
                            }
                            TextEdit {
                                id: message
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: card.row.body
                                color: Theme.text
                                textFormat: TextEdit.PlainText
                                wrapMode: TextEdit.Wrap
                                readOnly: true
                                selectByMouse: true
                                persistentSelection: true
                                selectionColor: Theme.passageSelection
                                selectedTextColor: Theme.passageSelectionText
                                ContextMenu.menu: EditMenu { editor: message }
                            }
                        }
                    }
                }
                onContentHeightChanged: Qt.callLater(function() {
                    if (dialog.visible && dialog.room?.mode === "latest")
                        (inbox.contentItem as Flickable).contentY = Math.max(0, inbox.contentHeight - inbox.availableHeight)
                })
            }
            RowLayout {
                visible: !!dialog.room?.actor
                Layout.fillWidth: true
                Detail {
                    visible: !!dialog.replyTo
                    text: (dialog.answering ? qsTr("Answer") : qsTr("Reply"))
                          + "  #" + (dialog.replyTo?.id ?? "") + "  " + (dialog.replyTo?.sender ?? "")
                }
                Command {
                    visible: !!dialog.replyTo
                    text: qsTranslate("Main", "Cancel")
                    quiet: true
                    enabled: dialog.available
                    onClicked: dialog.replyTo = null
                }
                CheckField {
                    id: ask
                    visible: !!dialog.room?.owner
                    enabled: dialog.available
                    text: qsTr("Ask %1").arg(dialog.room?.owner || "")
                }
                Item { Layout.fillWidth: true }
                Command {
                    visible: dialog.last?.role === "assistant" && dialog.last.status === "succeeded"
                    enabled: dialog.available && !draft.length
                    text: qsTr("Insert last chat reply")
                    onClicked: draft.text = dialog.last.text
                }
            }
            ScrollPane {
                visible: !!dialog.room?.actor
                Layout.fillWidth: true
                Layout.preferredHeight: Math.max(82, Theme.baseMetrics.height * 4)
                wheelInput.outerWheel: form.wheelInput
                NoteField {
                    id: draft
                    objectName: "collabDraft"
                    readOnly: !dialog.available
                    placeholderText: qsTr("Write to this channel")
                }
            }
        }
    }
    footer: RowLayout {
        spacing: Theme.spaceSmall
        Command {
            objectName: "collabDisconnect"
            visible: !!dialog.room
            Layout.leftMargin: Theme.dialogPadding
            text: qsTranslate("ToolCenter", "Disconnect")
            onClicked: dialog.run("disconnect")
        }
        Item { Layout.fillWidth: true }
        Command {
            objectName: "collabClose"
            text: qsTranslate("Main", "Close")
            Layout.topMargin: Theme.spaceMedium
            Layout.bottomMargin: Theme.spaceMedium
            Layout.rightMargin: dialog.room && !dialog.room.actor ? Theme.dialogPadding : 0
            onClicked: dialog.close()
        }
        Command {
            id: joinButton
            objectName: "collabConnect"
            visible: !dialog.room
            enabled: dialog.current && !!server.text.trim() && !!channel.text.trim() && !!token.length
            primary: true
            text: qsTranslate("ToolCenter", "Connect")
            Layout.rightMargin: Theme.dialogPadding
            onClicked: dialog.join()
        }
        Command {
            objectName: "collabSend"
            visible: !!dialog.room?.actor
            enabled: !!dialog.room?.retry || (dialog.available && !dialog.room?.issue
                     && !!draft.text.trim() && !draft.inputMethodComposing)
            primary: true
            text: dialog.room?.retry ? qsTranslate("TurnUsageLabel", "Retry") : qsTr("Send")
            Layout.rightMargin: Theme.dialogPadding
            onClicked: dialog.room.retry ? dialog.run("retry") : dialog.send()
        }
    }
}
