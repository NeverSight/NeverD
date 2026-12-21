import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A field name is normal reading text, not a hint. Keep the same baseline
// above neighbouring controls even when one translation needs two lines.
Label {
    textFormat: Text.PlainText
    color: Theme.prose
    font.pointSize: Theme.basePointSize
    font.weight: Font.Medium
    wrapMode: Text.Wrap
    Layout.fillWidth: true
    Layout.minimumWidth: 0
    Layout.alignment: Qt.AlignBottom
}
