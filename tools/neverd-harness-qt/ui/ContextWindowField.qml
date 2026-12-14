import QtQuick
import QtQuick.Layouts
import NeverD.Harness

// The numeric field remains the single source of truth, including custom
// limits from an existing profile. A preset only fills it in.
ColumnLayout {
    id: control
    required property string label
    property alias text: editor.text
    signal manualSelection()
    spacing: Theme.spaceSmall

    Field {
        id: editor
        Layout.fillWidth: true
        Accessible.name: control.label
        onTextEdited: control.manualSelection()
        validator: IntValidator { bottom: 1 }
    }
    Flow {
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        spacing: Theme.spaceTiny
        Repeater {
            model: [64, 128, 256, 512, 1024]
            delegate: ActionButton {
                required property int modelData
                readonly property int tokens: modelData * 1024
                objectName: "contextPreset" + tokens
                text: modelData === 1024 ? "1M" : modelData + "K"
                hint: control.label + " · " + tokens.toLocaleString(Qt.locale(), "f", 0)
                font.pointSize: Theme.smallPointSize
                quiet: true
                chip: true
                leftPadding: 8
                rightPadding: 8
                implicitWidth: Math.max(42, contentItem.implicitWidth + leftPadding + rightPadding)
                implicitHeight: Theme.rowHeight - 6
                checked: Number(editor.text) === tokens
                primary: checked
                onClicked: {
                    editor.text = String(tokens)
                    control.manualSelection()
                }
            }
        }
    }
}
