pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import NeverD.Harness

// One-shot actions never change what Enter does on the next draft.
Item {
    id: actions
    required property ChatComposer editor
    readonly property bool side: editor.transcript.sideContext
    visible: editor.visible && editor.chatRunning && editor.hasPrompt
    enabled: editor.canSubmit
    Layout.fillWidth: true
    implicitHeight: Theme.navigationHeight

    // Measure the translated pair independently of the captions in use.
    readonly property bool full: later.fullWidth + (now.visible ? now.fullWidth + buttons.spacing : 0) <= width
    // At large interface sizes, drop the decorative icons before either verb.
    readonly property bool tight: !full && now.visible
        && now.shortWidth + buttons.spacing + later.shortWidth > width

    component FollowUp: ActionButton {
        id: action
        required property string title
        required property string shortTitle
        required property string sequence
        required property bool enterAction
        readonly property real extra: glyphSize + Theme.spaceSmall + leftPadding + rightPadding
        readonly property int fullWidth: Math.ceil(fullLabel.advanceWidth + extra)
        readonly property int shortWidth: Math.ceil(shortLabel.advanceWidth + extra)
        TextMetrics { id: fullLabel; font: action.font; text: action.title }
        TextMetrics { id: shortLabel; font: action.font; text: action.shortTitle }
        text: actions.full ? title : shortTitle
        hint: title + " · " + (enterAction ? actions.editor.transcript.backend.shortcutText("Return") + " / " : "")
              + actions.editor.transcript.backend.shortcutText(sequence)
              + (enterAction ? "\n" + qsTranslate("WorkspaceSettings", "Workspace settings") + " → "
                 + qsTranslate("WorkspaceSettings", "General") + " → "
                 + qsTranslate("WorkspaceSettings", "Enter while a task is running") : "")
        font.pointSize: Theme.smallPointSize
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        quiet: true
        glyphSize: Theme.iconSize - 1
        glyphColor: enterAction && !Theme.highContrast ? Theme.activityInk : foreground
        implicitHeight: Theme.navigationHeight
        leftPadding: Theme.spaceSmall + (mirrored && enterAction ? key.width + Theme.spaceTiny : 0)
        rightPadding: Theme.spaceSmall + (!mirrored && enterAction ? key.width + Theme.spaceTiny : 0)
        chip: !enterAction
        Icon {
            id: key
            anchors.right: parent.right
            anchors.rightMargin: Theme.spaceSmall
            anchors.verticalCenter: parent.verticalCenter
            visible: action.enterAction
            name: "enter"
            color: Theme.secondary
            width: Theme.iconSize
            height: width
        }
        background: Rectangle {
            radius: Theme.toolRadius
            color: action.down ? Theme.pressed : action.hovered ? Theme.hover
                   : action.enterAction ? Theme.userBubble : "transparent"
            border.width: action.visualFocus || (Theme.highContrast && (action.enterAction || action.hovered)) ? 1 : 0
            border.color: action.visualFocus ? Theme.buttonFocus
                          : action.hovered ? Theme.toolHoverBorder : Theme.buttonEdge
        }
    }

    RowLayout {
        id: buttons
        anchors.right: parent.right
        width: Math.min(implicitWidth, parent.width)
        spacing: Theme.spaceTiny
        FollowUp {
            id: now
            objectName: actions.side ? "sideSteer" : "requestSteer"
            visible: actions.editor.canSteer
            title: qsTranslate("Conversation", "Add to the current task")
            shortTitle: qsTranslate("InputQueue", "Add now")
            sequence: "Alt+Return"
            enterAction: actions.editor.steerOnEnter
            glyph: actions.tight ? "" : "comment"
            property string pressedRun: ""
            onPressed: pressedRun = actions.editor.runId
            onClicked: {
                if (!actions.editor.canSteer || pressedRun !== actions.editor.runId) return
                actions.editor.forceActiveFocus()
                actions.editor.postInput(true)
            }
        }
        FollowUp {
            id: later
            objectName: actions.side ? "sideQueue" : "requestQueue"
            title: qsTranslate("Conversation", "Queue for the next round")
            shortTitle: qsTranslate("InputQueue", "Queue")
            sequence: "Ctrl+Shift+Return"
            enterAction: !actions.editor.steerOnEnter
            glyph: actions.tight ? "" : "clock"
            onClicked: {
                actions.editor.forceActiveFocus()
                actions.editor.postInput(false)
            }
        }
    }
}
