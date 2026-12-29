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
    property bool agentPanel: false
    readonly property var agent: room?.agent ?? null
    readonly property bool agentOn: !!agent?.enabled
    readonly property bool myAgent: agentOn && agent.session === sessionId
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
    onConnectionChanged: {
        resetPost()
        agentPanel = false
        objective.clear()
        peer.clear()
        rate.clear()
        // A new channel has fresh defaults. Inbox updates on the existing
        // connection must not reset a smaller limit the user just entered.
        rounds.text = String(room?.defaultRounds ?? "")
        budget.text = String(room?.defaultBudgetUsd ?? "")
        structured.checked = false
    }
    onSentChanged: resetPost()
    onClosed: {
        token.clear()
        server.clear()
        agentPanel = false
        objective.clear()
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
    function usd(micros) {
        return (micros / 1000000).toFixed(6).replace(/0+$/, "").replace(/\.$/, "")
    }
    function stopReason(reason) {
        switch (reason) {
        case "stopped": return qsTr("Agent collaboration is off.")
        case "budget": return qsTr("Stopped: not enough budget for another request.")
        case "rounds": return qsTr("Stopped: round limit reached.")
        case "private": return qsTr("Stopped: the text contains a local path or credential.")
        case "usage": return qsTr("Stopped: token usage could not be verified.")
        case "access": return qsTr("Access denied. Check the channel and token.")
        case "timeout":
        case "receipt": return qsTr("Stopped: no confirmation. Check the channel before retrying.")
        case "format":
        case "context":
        case "model": return qsTr("Stopped: check the model, context window and reply format.")
        default: return qsTr("Stopped: check the server version, connection and peer.")
        }
    }
    function run(action, fields = {}) {
        fields.action = action
        fields.connection = connection
        fields.grant = agent?.grant ?? ""
        const ok = current && backend.collaboration(projectId, sessionId, fields)
        issue = ok ? "" : action === "agentEnable" ? qsTr("Check the chat model, peer, limits and price.")
                  : qsTr("Check the settings or message (up to 8192 UTF-8 bytes).")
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
                    text: qsTr("Off by default. The token is not saved. An agent token enables a separate choice to collaborate automatically.")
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
            RowLayout {
                visible: !!dialog.room
                Layout.fillWidth: true
                Detail {
                    text: [dialog.room?.server, "#" + (dialog.room?.channel || ""),
                           dialog.room?.actor].filter(Boolean).join("  ·  ")
                }
                Command {
                    objectName: "collabAgentOptions"
                    visible: !!dialog.room?.owner
                    text: dialog.agentPanel ? qsTr("Channel") : qsTr("Agent collaboration")
                    checked: dialog.agentOn
                    onClicked: {
                        dialog.issue = ""
                        dialog.agentPanel = !dialog.agentPanel
                        form.scrollToStart()
                    }
                }
            }
            Detail {
                visible: !!dialog.agent?.grant
                    && (dialog.agentPanel || dialog.agentOn || dialog.agent.issue !== "stopped")
                color: Theme.emphasis
                text: visible ? (dialog.agentOn
                      ? (dialog.agent.phase === "listening" ? qsTr("Listening for %1").arg(dialog.agent.peer)
                         : qsTranslate("ExecutionView", "Running") + " · " + dialog.agent.peer)
                      : dialog.stopReason(dialog.agent.issue))
                      + "  ·  " + dialog.agent.model : ""
            }
            Detail {
                visible: !!dialog.agent?.grant && (dialog.agentPanel || dialog.agentOn)
                text: visible ? qsTr("%1/%2 rounds · USD %3/%4 · %5 pending · %6 completed")
                      .arg(dialog.agent.rounds).arg(dialog.agent.maxRounds)
                      .arg(dialog.usd(dialog.agent.usedMicros + dialog.agent.heldMicros))
                      .arg(dialog.usd(dialog.agent.budgetMicros)).arg(dialog.agent.waiting)
                      .arg(dialog.agent.completed) : ""
            }
            ColumnLayout {
                visible: dialog.agentPanel && !!dialog.room?.owner
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Detail {
                    visible: !dialog.agentOn
                    text: qsTr("Off by default. Enable both agents with each other’s name. This chat can delegate text tasks. New tasks from that peer wake a tool-free model, even with this panel closed. Everyone in the channel can read the exchanges.")
                }
                Detail {
                    visible: !dialog.agentOn
                    color: Theme.text
                    text: qsTranslate("SessionModelDialog", "Model for this chat") + " · "
                        + (dialog.backend.sessionModel?.model || "—")
                }
                GridLayout {
                    visible: !dialog.agentOn
                    Layout.fillWidth: true
                    columns: 2
                    uniformCellWidths: true
                    columnSpacing: Theme.spaceMedium
                    rowSpacing: Theme.spaceSmall
                    FormLabel { id: peerLabel; text: qsTr("Peer agent") }
                    FormLabel { id: roundsLabel; text: qsTranslate("GoalEditor", "Maximum rounds") }
                    Field {
                        id: peer
                        objectName: "collabAgentPeer"
                        Accessible.name: peerLabel.text
                        Layout.fillWidth: true
                        maximumLength: 64
                        placeholderText: "agent-b"
                        onAccepted: rounds.forceActiveFocus()
                    }
                    Field {
                        id: rounds
                        objectName: "collabAgentRounds"
                        Accessible.name: roundsLabel.text
                        Layout.fillWidth: true
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: IntValidator { bottom: 1; top: dialog.room?.maxRounds ?? 1 }
                        onAccepted: budget.forceActiveFocus()
                    }
                    FormLabel { id: budgetLabel; text: qsTr("Local budget · USD") }
                    FormLabel { id: rateLabel; text: qsTr("Max USD per million tokens") }
                    Field {
                        id: budget
                        objectName: "collabAgentBudget"
                        Accessible.name: budgetLabel.text
                        Layout.fillWidth: true
                        inputMethodHints: Qt.ImhFormattedNumbersOnly
                        onAccepted: rate.forceActiveFocus()
                    }
                    Field {
                        id: rate
                        objectName: "collabAgentRate"
                        Accessible.name: rateLabel.text
                        Layout.fillWidth: true
                        placeholderText: "USD / 1M"
                        inputMethodHints: Qt.ImhFormattedNumbersOnly
                    }
                }
                Detail {
                    visible: !dialog.agentOn
                    text: qsTr("Use the highest input, output or cache price. Only automatic calls here count against this budget. Ordinary chat and the other machine are billed separately.")
                }
                Detail {
                    readonly property real preview: Math.ceil((dialog.room?.reserveTokens ?? 0)
                        * Math.round(Number(rate.text) * 1000) / 1000)
                    readonly property real reserve: dialog.agentOn || !Number.isFinite(preview) || preview <= 0
                        ? (dialog.agent?.reserveMicros ?? 0) : preview
                    visible: reserve > 0
                    text: qsTr("Reserved per request: USD %1. Unconfirmed: USD %2.")
                        .arg(dialog.usd(reserve)).arg(dialog.usd(dialog.agent?.heldMicros ?? 0))
                }
                CheckField {
                    id: structured
                    objectName: "collabAgentStructured"
                    visible: !dialog.agentOn && !!dialog.room?.chatCompletions
                    Layout.fillWidth: true
                    text: qsTr("Require JSON Schema replies (compatible servers only)")
                }
                Command {
                    objectName: "collabAgentEnable"
                    visible: !dialog.agentOn
                    Layout.alignment: Qt.AlignRight
                    primary: true
                    text: qsTr("Enable for this chat")
                    enabled: dialog.available && !dialog.room?.issue && !dialog.backend.running
                        && !!peer.text.trim() && peer.text.trim() !== dialog.room?.actor
                        && rounds.acceptableInput && Number(budget.text) > 0 && Number(rate.text) > 0
                    onClicked: dialog.run("agentEnable", {
                        peer: peer.text.trim(), maxRounds: Number(rounds.text),
                        budgetUsd: budget.text.trim(), rateUsd: rate.text.trim(),
                        structured: structured.visible && structured.checked
                    })
                }
                Command {
                    visible: dialog.agentOn && !dialog.myAgent
                    text: qsTranslate("CoordinationDialog", "Open chat")
                    onClicked: dialog.backend.selectSession(dialog.projectId, dialog.agent.session)
                }
                Detail {
                    visible: dialog.myAgent
                    text: qsTr("Give one shared goal here or let the main chat delegate a task. Results appear in the channel.")
                }
                ScrollPane {
                    visible: dialog.myAgent
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.max(82, Theme.baseMetrics.height * 4)
                    wheelInput.outerWheel: form.wheelInput
                    NoteField {
                        id: objective
                        objectName: "collabAgentGoal"
                        placeholderText: qsTr("Shared goal")
                    }
                }
                RowLayout {
                    visible: dialog.myAgent
                    Layout.fillWidth: true
                    Command {
                        objectName: "collabAgentStop"
                        text: qsTr("Stop local agent")
                        onClicked: dialog.run("agentStop")
                    }
                    Item { Layout.fillWidth: true }
                    Command {
                        objectName: "collabAgentStart"
                        primary: true
                        text: qsTr("Divide work")
                        enabled: !!dialog.agent?.canStart && !!objective.text.trim()
                            && !objective.inputMethodComposing
                        onClicked: {
                            if (dialog.run("agentStart", {objective: objective.text.trim()}))
                                objective.clear()
                        }
                    }
                }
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
                visible: !dialog.agentPanel && !!dialog.room && !dialog.room.retry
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
                    visible: !dialog.agentPanel && !!dialog.room?.actor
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
                visible: !dialog.agentPanel && !!dialog.room?.actor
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
                                        + (card.row.recipient ? "   → " + card.row.recipient : "")
                                        + (card.row.dispatch === "result" ? "   ✓" : "")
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
                visible: !dialog.agentPanel && !!dialog.room?.actor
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
                visible: !dialog.agentPanel && !!dialog.room?.actor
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
            Layout.rightMargin: dialog.room && (!dialog.room.actor || dialog.agentPanel) ? Theme.dialogPadding : 0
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
            visible: !dialog.agentPanel && !!dialog.room?.actor
            enabled: !!dialog.room?.retry || (dialog.available && !dialog.room?.issue
                     && !!draft.text.trim() && !draft.inputMethodComposing)
            primary: true
            text: dialog.room?.retry ? qsTranslate("TurnUsageLabel", "Retry") : qsTr("Send")
            Layout.rightMargin: Theme.dialogPadding
            onClicked: dialog.room.retry ? dialog.run("retry") : dialog.send()
        }
    }
}
