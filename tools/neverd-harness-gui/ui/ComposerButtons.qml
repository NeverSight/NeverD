import QtQuick
import NeverD.Harness

// Separate hit targets: a press that starts on Stop must never send a draft
// if the response finishes before the mouse is released (or vice versa).
Row {
    id: buttons
    required property ChatComposer editor
    required property bool queueing
    readonly property bool side: editor.transcript.sideContext
    signal stopRequested()

    ActionButton {
        id: stop
        objectName: buttons.side ? "sideStop" : "requestStop"
        visible: buttons.editor.chatRunning
        primary: true
        round: true
        hint: qsTranslate("Conversation", "Stop the current task and pause the queue")
        contentItem: Item {
            Rectangle {
                anchors.centerIn: parent
                color: stop.foreground
                width: 11
                height: width
                radius: 2
            }
        }
        onClicked: buttons.stopRequested()
    }
    ActionButton {
        objectName: buttons.side ? "sideSend" : "requestSend"
        visible: !buttons.editor.chatRunning
        primary: true
        round: true
        glyph: buttons.queueing ? "clock" : "send"
        hint: buttons.queueing ? qsTranslate("Conversation", "Queue for the next round · Enter")
                               : qsTranslate("Conversation", "Send · Enter")
        enabled: buttons.editor.canSubmit
        onClicked: buttons.editor.submitRequested()
    }
}
