import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ListView {
    id: messageList
    property var messages: []
    // Keep the reading measure while accepting wheel input in both
    // gutters. This also moves the desktop scrollbar off the last column.
    property real readingInset: 0
    property bool compact: false
    property bool allowQuote: false
    property var backend: null
    property bool sideContext: false
    signal linkRequested(string link)
    signal quoteRequested(string messageId)
    signal reuseRequested(string prompt)
    function isPrompt(entry) {
        return entry.role === "user" && !entry.inherited && !entry.goalId
               && entry.status !== "pending" && entry.text.trim().length > 0
    }
    // Take a snapshot only on opening the picker, not on every stream update.
    function promptHistory() {
        const result = [], seen = new Set()
        const items = messages
        for (let i = items.length - 1; i >= 0; --i) {
            const entry = items[i]
            if (!isPrompt(entry) || seen.has(entry.text)) continue
            seen.add(entry.text)
            result.push({text: entry.text, folded: entry.text.toLowerCase(), createdAt: entry.createdAt})
        }
        return result
    }
    ListModel { id: messageModel }
    function refreshMessages() {
        const items = messages
        let reset = messageModel.count > items.length
        for (let i = 0; !reset && i < messageModel.count; ++i)
            reset = messageModel.get(i).entry.id !== items[i].id
        if (reset) {
            tailMotion.stop()
            messageList.followTail = true
            messageModel.clear()
        }
        // Insert new messages in one batch so the view lays out once, not once per row.
        const known = messageModel.count
        if (items.length > known) messageModel.append(items.slice(known).map(entry => ({entry: entry})))
        for (let i = 0; i < known; ++i) {
            const old = messageModel.get(i).entry
            if (old.text !== items[i].text || old.status !== items[i].status || old.runId !== items[i].runId
                    || old.turnUsage?.elapsedMs !== items[i].turnUsage?.elapsedMs)
                messageModel.setProperty(i, "entry", items[i])
        }
        scheduleFollow()
    }
    Component.onCompleted: refreshMessages()
    onMessagesChanged: refreshMessages()
    onHeightChanged: scheduleFollow()
    // A conversation of several turns is laid out from its first message, so
    // the end is found by going there again as the content is measured.
    // The messages near the end have to outlive those moves: one created
    // anew starts short, the estimated content height collapses with it, and
    // the view chases an end that keeps moving.
    cacheBuffer: 20000
    onContentHeightChanged: scheduleFollow()

    property bool followTail: true
    function scheduleFollow() {
        if (followTail && !followTimer.running) followTimer.start()
    }
    onFollowTailChanged: {
        if (!followTail) {
            followTimer.stop()
            tailMotion.stop()
        }
    }
    // Ease a few newly wrapped lines into view. Never animate a history
    // jump or fight wheel, trackpad, scrollbar or touch input.
    NumberAnimation {
        id: tailMotion
        target: messageList
        property: "contentY"
        duration: 90
        easing.type: Easing.OutCubic
        onFinished: messageList.scheduleFollow()
    }
    Timer {
        id: followTimer
        interval: 0
        onTriggered: {
            if (!messageList.followTail || messageList.atYEnd) return
            const end = messageList.originY + messageList.contentHeight - messageList.height
            const distance = end - messageList.contentY
            const last = messageList.messages[messageList.messages.length - 1]
            if (last?.status === "running" && distance > 1 && distance < messageList.height / 3) {
                if (tailMotion.running && tailMotion.to === end) return
                tailMotion.to = end
                tailMotion.restart()
            } else {
                tailMotion.stop()
                messageList.positionViewAtEnd()
            }
        }
    }
    // Mouse wheels can send a tiny pixel hint alongside an angle. A
    // trackpad, on the other hand, already includes system acceleration
    // and momentum. Apply exactly one delta, even for partial notches.
    FontMetrics { id: bodyMetrics; font.pointSize: Theme.bodyPointSize }
    WheelHandler {
        id: readingWheel
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.NoModifier
        onWheel: event => {
            const pixels = event.pixelDelta.y
            const angle = event.angleDelta.y
            const precise = pixels && (!angle || event.phase !== Qt.NoScrollPhase
                                        || event.device.type === PointerDevice.TouchPad)
            // Two lines of prose per system scroll line, with overlap on
            // short panes. Angle deltas are eighths of a degree (15°/step).
            const step = Math.min(messageList.height * 0.75,
                                  2 * bodyMetrics.lineSpacing * Math.max(1, Qt.styleHints.wheelScrollLines))
            const dy = precise ? pixels : angle / 120 * step
            if (!dy) return
            event.accepted = true
            messageList.cancelFlick()
            const top = messageList.originY
            const end = top + Math.max(0, messageList.contentHeight - messageList.height)
            messageList.followTail = false
            messageList.contentY = Math.max(top, Math.min(end, messageList.contentY - dy))
            messageList.followTail = messageList.atYEnd
        }
    }
    onMovementStarted: followTail = false
    onMovementEnded: followTail = atYEnd
    clip: true
    spacing: Theme.spaceSmall + Theme.spaceTiny
    onWidthChanged: scheduleFollow()
    model: messageModel
    ScrollBar.vertical: ThemedScrollBar {
        active: readingWheel.active || pressed || hovered || messageList.moving
        onPressedChanged: messageList.followTail = !pressed && messageList.atYEnd
    }
    ActionButton {
        id: latest
        objectName: "jumpToLatest"
        parent: messageList
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: Theme.spaceSmall
        z: 2
        visible: !messageList.followTail && !messageList.atYEnd && messageList.contentHeight > messageList.height
        glyph: "latest"
        round: true
        hint: qsTr("Jump to latest")
        onClicked: {
            messageList.cancelFlick()
            messageList.followTail = true
            messageList.positionViewAtEnd()
            messageList.scheduleFollow()
        }
        background: Rectangle {
            radius: height / 2
            color: latest.hovered || latest.down ? Theme.toolHover : Theme.menu
            border.color: latest.visualFocus || (latest.hovered && Theme.highContrast) ? Theme.focusBorder : Theme.borderStrong
        }
    }
    delegate: Item {
        id: messageRow
        required property var entry
        required property int index
        readonly property bool fromUser: entry.role === "user"
        // Who spoke shows by where a message stands: the person's in a
        // bubble at the trailing edge, the answer plain across the column.
        // A name is written only where it says more than that.
        readonly property string speaker: (entry.inherited ? qsTr("%1 · Main conversation") : "%1").arg(
            fromUser ? (entry.goalId ? qsTr("Goal") : qsTr("You"))
                     : entry.goalRound > 0 ? qsTr("NeverD · Goal round %1").arg(entry.goalRound) : "NeverD")
        readonly property bool named: !!entry.inherited || !!entry.goalId || entry.goalRound > 0
        readonly property string statusText: ({running: execution.visible ? "" : qsTr("Analyzing…"), partial: qsTr("Partially completed"), failed: qsTr("Not completed"), cancelled: qsTr("Stopped"), interrupted: qsTr("Interrupted. This turn will not resume automatically."), snapshot: qsTr("Partial reply captured when the side chat was created"), pending: qsTr("Will be added to the task when the current call finishes")}[entry.status] || (entry.inputKind === "steer" ? qsTr("Added to the current task") : ""))
        width: messageList.width
        height: messageColumn.implicitHeight
        onHeightChanged: {
            if (index === messageList.count - 1) messageList.scheduleFollow()
        }
        Accessible.role: Accessible.Paragraph
        Accessible.name: speaker
        HoverHandler { id: messageHover }
        ColumnLayout {
            id: messageColumn
            // Leave room for both ends of a code span at a wrapped line edge.
            x: Math.max(messageList.readingInset, messageRow.fromUser ? 0 : Theme.spaceTiny)
            width: Math.max(0, parent.width - 2 * x)
            spacing: Theme.spaceTiny
            Label {
                textFormat: Text.PlainText
                visible: messageRow.named
                text: messageRow.speaker
                color: Theme.quiet
                font.pointSize: Theme.smallPointSize
                Layout.alignment: messageRow.fromUser ? Qt.AlignRight : Qt.AlignLeft
                Layout.leftMargin: messageRow.fromUser ? 0 : 2
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
            }
            Rectangle {
                id: bubble
                TextMetrics { id: userMetrics; text: messageRow.fromUser ? messageRow.entry.text : ""; font: messageText.font }
                // The person's words are as wide as they are, within four
                // fifths of the column; an answer takes the column.
                Layout.preferredWidth: messageRow.fromUser
                    ? Math.min(messageColumn.width * 0.8, Math.max(64, Math.ceil(userMetrics.advanceWidth) + 2 * Theme.spaceMedium + 2))
                    : messageColumn.width
                Layout.alignment: messageRow.fromUser ? Qt.AlignRight : Qt.AlignLeft
                implicitHeight: bubbleContent.implicitHeight + (messageRow.fromUser ? 22 : 0)
                radius: messageRow.fromUser ? Math.min(Theme.largeRadius, height / 2) : 0
                color: messageRow.fromUser ? Theme.userBubble : Theme.assistantBubble
                // High contrast, whose fills are one, outlines the bubble.
                border.width: messageRow.fromUser ? 1 : 0
                border.color: Theme.bubbleBorder
                antialiasing: true
                ColumnLayout {
                    id: bubbleContent
                    anchors.left: parent.left; anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.leftMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                    anchors.rightMargin: messageRow.fromUser ? Theme.spaceMedium : 0
                    anchors.topMargin: messageRow.fromUser ? 11 : 0
                    spacing: Theme.spaceMedium - Theme.spaceTiny
                    MarkdownView {
                        id: messageText
                        Layout.fillWidth: true
                        source: messageRow.entry.text
                        visible: messageRow.fromUser || source.length > 0
                        canReference: messageList.backend !== null
                        canAskSide: messageList.backend !== null && !messageList.sideContext
                        onReferenceRequested: text => messageList.backend.attachSelection(text, qsTr("Conversation selection"), messageList.sideContext)
                        onSideQuestionRequested: text => messageList.backend.createSideChatFromSelection(text)
                        streaming: messageRow.entry.status === "running"
                        onLinkRequested: link => messageList.linkRequested(link)
                        onContentHeightChanged: {
                            if (messageRow.index === messageList.count - 1) messageList.scheduleFollow()
                        }
                    }
                    ExecutionView {
                        id: execution
                        // Old conversations predate hasExecution. Keep their
                        // logs accessible without opening each one to count it.
                        visible: !!runId && !messageRow.fromUser && backend !== null
                                 && (active || messageRow.entry.turnUsage?.hasExecution !== false)
                        hasReply: messageText.source.length > 0
                        Layout.fillWidth: true
                        backend: messageList.backend
                        runId: messageRow.entry.runId || ""
                        active: messageRow.entry.status === "running"
                        usage: {
                            if (!active || !backend) return {}
                            const owner = messageList.sideContext ? backend.sideChat : backend
                            return owner ? owner.contextUsage : {}
                        }
                        onOpened: {
                            if (messageRow.index === messageList.count - 1) messageList.scheduleFollow()
                        }
                    }
                }
            }
            // Under a message: how it ended, and while the pointer or the
            // keyboard is on it, when it was said and what can be done with it.
            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: messageRow.fromUser ? 0 : -6
                Layout.rightMargin: messageRow.fromUser ? Theme.spaceSmall : 0
                layoutDirection: messageRow.fromUser ? Qt.RightToLeft : Qt.LeftToRight
                spacing: 2
                readonly property bool shown: messageHover.hovered || copyButton.activeFocus || quoteButton.activeFocus
                                              || copyButton.hovered || quoteButton.hovered || copyTimer.running
                                              || reuseButton.hovered || reuseButton.activeFocus
                ColumnLayout {
                    id: summary
                    visible: messageRow.statusText.length > 0 || !!stats.usage
                    spacing: Theme.spaceTiny
                    Layout.fillWidth: true
                    Layout.leftMargin: 6
                    Layout.rightMargin: 6
                    Label {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        visible: messageRow.statusText.length > 0
                        text: messageRow.statusText
                        color: messageRow.entry.status === "failed" ? Theme.error : Theme.secondary
                        font.pointSize: Theme.smallPointSize
                        wrapMode: Text.Wrap
                        horizontalAlignment: messageRow.fromUser ? Text.AlignRight : Text.AlignLeft
                    }
                    TurnUsageLabel {
                        id: stats
                        objectName: "turnUsage"
                        Layout.fillWidth: true
                        lineWidth: summary.width
                        compact: messageList.compact
                        usage: messageRow.fromUser || messageRow.entry.status === "running"
                            ? null : messageRow.entry.turnUsage || null
                    }
                }
                ActionButton {
                    id: copyButton
                    glyph: copyTimer.running ? "check" : "copy"
                    hint: copyTimer.running ? qsTr("Copied") : qsTr("Copy")
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: { messageText.copyMessage(); copyTimer.restart() }
                    Timer { id: copyTimer; interval: 1500 }
                }
                ActionButton {
                    id: reuseButton
                    objectName: "reusePrompt"
                    visible: messageList.isPrompt(messageRow.entry)
                    glyph: "reuse"
                    hint: qsTr("Add to draft")
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: messageList.reuseRequested(messageRow.entry.text)
                }
                ActionButton {
                    id: quoteButton
                    visible: messageList.allowQuote && !messageRow.fromUser && messageRow.entry.status !== "running"
                    glyph: "quote"
                    hint: qsTr("Quote in the main conversation draft")
                    opacity: parent.shown ? 1 : 0
                    implicitHeight: 28
                    onClicked: messageList.quoteRequested(messageRow.entry.id)
                }
                Label {
                    textFormat: Text.PlainText
                    opacity: parent.shown ? 1 : 0
                    text: new Date(messageRow.entry.createdAt).toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                    color: Theme.quiet
                    font.pointSize: Theme.smallPointSize
                    Layout.leftMargin: 6
                    Layout.rightMargin: 6
                }
                Item { visible: !summary.visible; Layout.fillWidth: true }
            }
        }
    }
}
