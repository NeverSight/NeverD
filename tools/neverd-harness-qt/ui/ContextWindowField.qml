import QtQuick
import QtQuick.Layouts
import NeverD.Harness

// The numeric field remains the single source of truth, including custom
// limits from an existing profile. A preset only fills it in.
ColumnLayout {
    id: control
    required property string label
    property alias text: editor.text
    readonly property bool acceptableInput: editor.acceptableInput && Number.isInteger(Number(editor.text))
    property bool output: false
    property bool showPresets: true
    property real contextTokens: 0
    signal manualSelection()
    spacing: Theme.spaceTiny

    Field {
        id: editor
        objectName: control.output ? "modelOutputLimit" : ""
        Layout.fillWidth: true
        Accessible.name: control.label
        onTextEdited: control.manualSelection()
        validator: IntValidator { bottom: 1 }
    }
    Flow {
        id: presets
        visible: control.showPresets
        Layout.fillWidth: true
        Layout.preferredWidth: 0
        spacing: Theme.spaceTiny
        Repeater {
            model: control.output ? [4, 8, 16, 32, 64] : [64, 128, 256, 512, 1024]
            delegate: ActionButton {
                required property int modelData
                readonly property int tokens: modelData * 1024
                objectName: (control.output ? "outputPreset" : "contextPreset") + tokens
                enabled: !control.output || !control.contextTokens || tokens < control.contextTokens
                text: modelData === 1024 ? "1M" : modelData + "K"
                hint: control.label + " · " + tokens.toLocaleString(Qt.locale(), "f", 0)
                font.pointSize: Theme.smallPointSize
                quiet: true
                leftPadding: Theme.spaceTiny
                rightPadding: Theme.spaceTiny
                implicitWidth: Math.max(contentItem.implicitWidth + leftPadding + rightPadding,
                                        Math.floor((presets.width - 4 * presets.spacing) / 5))
                implicitHeight: Theme.navigationHeight - Theme.spaceTiny
                checked: Number(editor.text) === tokens
                onClicked: {
                    editor.text = String(tokens)
                    control.manualSelection()
                }
            }
        }
    }
}
