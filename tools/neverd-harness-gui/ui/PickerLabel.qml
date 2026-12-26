import QtQuick
import NeverD.Harness

// Size the slot before shaping the excerpt. A Text reading its own width
// can change its implicit size mid-layout as the picker replaces its rows.
Item {
    id: slot
    required property string fullText
    required property var words
    required property bool highlighted
    property bool secondary: false
    property bool detailMatch: false
    property alias font: label.font
    property alias horizontalAlignment: label.horizontalAlignment
    readonly property alias color: label.color
    readonly property bool clipped: label.truncated || label.text !== fullText
    implicitHeight: label.implicitHeight

    Text {
        id: label
        objectName: slot.secondary ? "pickerDetail" : "pickerTitle"
        anchors.fill: parent
        // Share Quick Text's half-point grid with the excerpt measurement.
        font.pointSize: Math.round((slot.secondary ? Theme.smallPointSize : Theme.basePointSize) * 2) / 2
        text: slot.words.length && slot.width > 0
              ? appearance.filterExcerpt(slot.fullText, slot.words, font, Math.floor(slot.width)) : slot.fullText
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignLeft
        elide: Text.ElideMiddle
        color: !slot.secondary ? (slot.highlighted ? Theme.menuSelectionText : Theme.menuText)
             : !slot.highlighted ? Theme.secondary
             : Theme.highContrast ? Theme.menuSelectionText
             : slot.detailMatch ? Theme.filterMatch : Theme.secondary
    }
}
