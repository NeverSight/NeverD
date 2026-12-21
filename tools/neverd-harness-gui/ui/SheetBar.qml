import QtQuick
import QtQuick.Layouts
import NeverD.Harness

// For single-action pickers and readers. Forms with Cancel/Save keep
// their own decision row instead of acquiring a second way to discard.
RowLayout {
    id: bar
    required property string glyph
    required property string text
    required property string closeName
    property color ink: Theme.activityInk
    readonly property alias heading: caption
    signal dismissed()
    spacing: Theme.spaceTiny
    SheetHeading {
        id: caption
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.leftMargin: Theme.dialogPadding
        Layout.topMargin: Theme.spaceMedium
        Layout.bottomMargin: Theme.spaceSmall
        padding: 0
        glyph: bar.glyph
        ink: bar.ink
        text: bar.text
    }
    CaptionButton {
        objectName: bar.closeName
        Layout.topMargin: Theme.spaceSmall
        Layout.rightMargin: Theme.spaceSmall
        kind: "close"
        Accessible.description: "Esc"
        onClicked: bar.dismissed()
    }
}
