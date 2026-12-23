import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// An empty view explains the next step, without another inset card.
Label {
    id: hint
    required property string glyph
    property color ink: Theme.workspaceInk(glyph)
    horizontalAlignment: Text.AlignHCenter
    wrapMode: Text.Wrap
    textFormat: Text.PlainText
    color: Theme.secondary
    leftPadding: Theme.spaceMedium
    rightPadding: Theme.spaceMedium
    topPadding: glyph ? Theme.iconSize + Theme.spaceSmall : 0
    Icon {
        anchors.horizontalCenter: parent.horizontalCenter
        visible: !!hint.glyph
        name: hint.glyph
        color: Theme.highContrast ? Theme.text : hint.ink
    }
}
