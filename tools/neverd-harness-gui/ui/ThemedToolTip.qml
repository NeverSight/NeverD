import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// A short hint is not a floating window. Only the contrast themes outline
// it. A long path or error still wraps instead of leaving the window.
ToolTip {
    id: tip
    property alias maximumLineCount: label.maximumLineCount
    property alias elide: label.elide
    // Preserve the actual path for accessibility. Only separate a literal
    // basename; revision labels and translated action hints stay intact.
    property string pathLeaf: ""
    readonly property string directory: {
        if (!pathLeaf || !(text.endsWith("/" + pathLeaf) || text.endsWith("\\" + pathLeaf))) return ""
        return text.slice(0, -pathLeaf.length)
    }
    delay: 600
    padding: pathLeaf ? Theme.spaceSmall : Theme.spaceTiny
    leftPadding: Theme.spaceSmall
    rightPadding: Theme.spaceSmall
    contentWidth: Math.min(460, Math.ceil(Math.max(label.implicitWidth, folder.item?.implicitWidth ?? 0)))
    contentItem: Column {
        spacing: Theme.spaceTiny
        Text {
            id: label
            width: parent.width
            textFormat: Text.PlainText
            text: tip.directory ? tip.pathLeaf : tip.text
            font: tip.font
            color: Theme.chrome("ToolTipText")
            // A file name is a single token. A hyphen near the start
            // should not leave a nearly empty line above the rest.
            wrapMode: tip.pathLeaf ? Text.WrapAnywhere : Text.Wrap
        }
        Loader {
            id: folder
            active: !!tip.directory
            visible: active
            width: parent.width
            sourceComponent: Text {
                textFormat: Text.PlainText
                text: tip.directory
                font: tip.font
                color: label.color
                opacity: Theme.highContrast ? 1 : 0.8
                wrapMode: Text.Wrap
            }
        }
    }
    background: Rectangle {
        radius: Theme.iconFaceRadius
        color: Theme.chrome("ToolTipBase")
        border.width: Theme.highContrast ? 1 : 0
        border.color: Theme.chrome("Border")
    }
}
