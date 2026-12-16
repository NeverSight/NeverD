import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

ToolButton {
    id: control
    // The workbench's caption metrics and glyph shapes, painted in QML.
    required property string kind
    required property var frame
    required property var appWindow
    readonly property bool lit: hovered || down
    readonly property color ink: kind === "close" && lit ? Theme.closeText
                                : appWindow.active ? Theme.titleText : Theme.titleInactiveText
    implicitWidth: frame.buttonWidth
    implicitHeight: frame.titleHeight
    padding: 0
    text: kind === "close" ? qsTr("Close") : kind === "minimize" ? qsTr("Minimize")
          : frame.maximized ? qsTr("Restore") : qsTr("Maximize")
    Accessible.name: text
    ThemedToolTip { visible: control.hovered; text: control.text }
    onClicked: {
        if (kind === "close") appWindow.close()
        else if (kind === "minimize") frame.minimize()
        else frame.toggleMaximized()
    }
    background: Rectangle {
        color: control.down ? (control.kind === "close" ? Theme.closePressed : Theme.controlPressed)
             : control.hovered ? (control.kind === "close" ? Theme.closeHover : Theme.controlHover)
             : "transparent"
        border.width: control.visualFocus ? 1 : 0
        border.color: Theme.focus
    }
    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            name: control.kind === "maximize" && control.frame.maximized ? "restore" : control.kind
            color: control.ink
        }
    }
}
