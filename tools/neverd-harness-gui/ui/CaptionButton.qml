import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// A caption owns only its paint and accessible state. Its owner decides
// whether a click acts on the host window or an in-window sheet.
ToolButton {
    id: control
    objectName: "windowControl-" + kind
    required property string kind
    property bool maximized: false
    property bool activeWindow: true
    property int shadowMargin: 0
    readonly property bool lit: hovered || down
    readonly property color ink: kind === "close" && lit ? Theme.closeText
                                : activeWindow ? Theme.titleText : Theme.titleInactiveText
    hoverEnabled: true
    implicitWidth: Theme.captionButtonSize
    implicitHeight: Theme.topBarHeight
    padding: 0
    // Hover, press and keyboard focus all follow the same inset face.
    leftInset: Math.max(0, (width - Theme.captionFaceSize) / 2)
    rightInset: leftInset
    topInset: Math.max(0, (height - Theme.captionFaceSize) / 2)
    bottomInset: topInset
    text: kind === "close" ? qsTranslate("WindowControl", "Close") : kind === "minimize" ? qsTranslate("WindowControl", "Minimize")
          : maximized ? qsTranslate("WindowControl", "Restore") : qsTranslate("WindowControl", "Maximize")
    Accessible.name: text
    ThemedToolTip {
        visible: control.hovered
        text: control.text
        // Even a long translated Close label must stay inside the frame.
        margins: control.shadowMargin + Theme.spaceTiny
    }
    background: Rectangle {
        radius: Theme.spaceTiny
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
            width: 14
            height: width
            name: control.kind === "maximize" && control.maximized ? "restore" : control.kind
            color: control.ink
        }
    }
}
