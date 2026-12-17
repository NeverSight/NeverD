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
    // The title strip can grow taller than the frame. Only the hit area
    // follows it; never paint the entire corner on hover or keyboard focus.
    leftInset: Math.max(0, (width - Theme.iconFaceSize) / 2)
    rightInset: leftInset
    topInset: Math.max(0, (height - Theme.iconFaceSize) / 2)
    bottomInset: topInset
    text: kind === "close" ? qsTr("Close") : kind === "minimize" ? qsTr("Minimize")
          : frame.maximized ? qsTr("Restore") : qsTr("Maximize")
    Accessible.name: text
    ThemedToolTip {
        visible: control.hovered
        text: control.text
        // Even a long translated Close label must stay inside the frame.
        margins: control.frame.shadowMargin + Theme.spaceTiny
    }
    onClicked: {
        if (kind === "close") appWindow.close()
        else if (kind === "minimize") frame.minimize()
        else frame.toggleMaximized()
    }
    background: Rectangle {
        radius: Theme.iconFaceRadius
        color: control.down ? (control.kind === "close" ? Theme.closePressed : Theme.controlPressed)
             : control.hovered ? (control.kind === "close" ? Theme.closeHover : Theme.controlHover)
             : "transparent"
        // Close already has a solid contrast fill; don't add a second accent.
        border.width: control.visualFocus || (Theme.highContrast && control.lit && control.kind !== "close") ? 1 : 0
        border.color: control.visualFocus ? Theme.focus : Theme.toolHoverBorder
    }
    contentItem: Item {
        Icon {
            anchors.centerIn: parent
            // Reduce only the caption ink, never the window hit targets.
            width: 14
            height: width
            name: control.kind === "maximize" && control.frame.maximized ? "restore" : control.kind
            color: control.ink
        }
    }
}
