import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Scope selects the subject of one request. This ceiling applies to agent
// tools in every chat, and only a successful workspace save changes it.
ActionButton {
    id: control
    objectName: "toolAccessButton"
    required property var backend
    readonly property string mode: backend.toolAccess || ""
    readonly property var choices: [
        {key: "full", label: qsTr("Full access"), detail: qsTr("Use granted tools. Existing approvals still apply.")},
        {key: "read-only", label: qsTr("Read only"), detail: qsTr("Use built-in project reads only. No edits or external tools.")},
        {key: "chat-only", label: qsTr("Chat only"), detail: qsTr("Use the conversation and attached context without tools.")}
    ]
    readonly property int selected: choices.findIndex(choice => choice.key === mode)
    visible: selected >= 0
    quiet: true
    chip: true
    font.pointSize: Theme.smallPointSize
    text: selected >= 0 ? choices[selected].label : ""
    hint: qsTr("Tool access · All chats") + " · " + text
    Layout.maximumWidth: 132
    contentItem: Text {
        text: control.text
        textFormat: Text.PlainText
        elide: Text.ElideRight
        font: control.font
        color: control.enabled && control.mode === "full" ? Theme.fullAccessText : control.foreground
        verticalAlignment: Text.AlignVCenter
    }
    onClicked: {
        menu.popup(control.LayoutMirroring.enabled ? control.width - menu.width : 0, -menu.height - Theme.spaceTiny)
        menu.currentIndex = selected + 1
    }
    Menu {
        id: menu
        objectName: "toolAccessMenu"
        width: Math.min(Math.max(354, Math.ceil(Theme.baseMetrics.height * 17)),
                        control.Window.width - 2 * margins)
        margins: Theme.spaceSmall
        padding: Theme.spaceSmall
        background: Rectangle {
            color: Theme.menu
            border.color: Theme.pickerEdge
            radius: Theme.radius
        }
        ThemedMenuItem {
            enabled: false
            text: qsTr("Tool access · All chats")
            font.pointSize: Theme.smallPointSize
            contentItem: Text {
                text: parent.text
                textFormat: Text.PlainText
                color: Theme.quiet
                font: parent.font
                elide: Text.ElideRight
            }
        }
        Repeater {
            model: control.choices
            delegate: ThemedMenuItem {
                id: option
                required property var modelData
                readonly property bool active: control.mode === modelData.key
                text: modelData.label
                Accessible.description: modelData.detail
                Accessible.selected: active
                topPadding: Theme.spaceSmall
                bottomPadding: Theme.spaceSmall
                rightPadding: leftPadding
                implicitHeight: contentItem.implicitHeight + topPadding + bottomPadding
                onTriggered: if (!active) control.backend.updateToolAccess(modelData.key)
                contentItem: RowLayout {
                    spacing: Theme.spaceSmall
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: option.text
                            elide: Text.ElideRight
                            color: option.lit ? Theme.menuSelectionText : Theme.menuText
                            font.weight: option.active ? Font.DemiBold : Font.Normal
                        }
                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            text: option.modelData.detail
                            wrapMode: Text.Wrap
                            color: option.lit && Theme.highContrast ? Theme.menuSelectionText : Theme.secondary
                            font.pointSize: Theme.smallPointSize
                        }
                    }
                    Icon {
                        name: "check"
                        opacity: option.active ? 1 : 0
                        color: option.lit ? Theme.menuSelectionText : Theme.menuText
                    }
                }
            }
        }
    }
}
