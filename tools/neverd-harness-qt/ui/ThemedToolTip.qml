import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// A short hint is not a floating window. Only the contrast themes outline
// it. A long path or error still wraps instead of leaving the window.
ToolTip {
    id: tip
    delay: 600
    padding: Theme.spaceTiny
    leftPadding: Theme.spaceSmall
    rightPadding: Theme.spaceSmall
    contentWidth: Math.min(Math.ceil(label.implicitWidth), 460)
    contentItem: Text {
        id: label
        textFormat: Text.PlainText
        text: tip.text
        font: tip.font
        color: Theme.chrome("ToolTipText")
        wrapMode: Text.Wrap
    }
    background: Rectangle {
        radius: Theme.iconFaceRadius
        color: Theme.chrome("ToolTipBase")
        border.width: Theme.highContrast ? 1 : 0
        border.color: Theme.chrome("Border")
    }
}
