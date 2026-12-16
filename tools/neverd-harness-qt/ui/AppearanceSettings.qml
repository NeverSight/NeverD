import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Keep the edit in the controls until Save. A preview never changes the
// language, layout direction or font of the dialog being used to edit it.
ColumnLayout {
    id: page
    spacing: Theme.spaceMedium

    function load() {
        const saved = appearance.preferences
        languagePicker.currentIndex = languagePicker.indexOfValue(saved.language)
        themePicker.currentIndex = themePicker.indexOfValue(saved.theme)
        interfaceSize.select(saved.interfacePx)
        conversationSize.select(saved.conversationPx)
        codeSize.select(saved.codePx)
    }
    function restoreDefaults() {
        languagePicker.currentIndex = 0
        themePicker.currentIndex = 0
        interfaceSize.select(0)
        conversationSize.select(0)
        codeSize.select(0)
    }
    function values() {
        return Object.assign({}, appearance.preferences, {
            language: languagePicker.currentValue, theme: themePicker.currentValue,
            interfacePx: interfaceSize.pixels, conversationPx: conversationSize.pixels,
            codePx: codeSize.pixels
        })
    }
    readonly property var inherited: [
        {id: "workbench", name: qsTr("Follow NeverD")},
        {id: "system", name: qsTr("Follow system")}
    ]
    component Caption: Label {
        textFormat: Text.PlainText
        color: Theme.text
        wrapMode: Text.Wrap
        Layout.fillWidth: true
    }
    component SizeField: ChoiceField {
        required property string setting
        readonly property int automatic: appearance.defaults[setting]
        readonly property int pixels: currentIndex > 0 ? appearance.sizes[currentIndex - 1] : 0
        function select(px) { currentIndex = appearance.sizes.indexOf(px) + 1 }
        model: [qsTr("Default (%1 px)").arg(automatic)].concat(
                   appearance.sizes.map(px => qsTr("%1 px").arg(px)))
        Layout.fillWidth: true
    }

    GridLayout {
        Layout.fillWidth: true
        columns: 2
        columnSpacing: Theme.spaceMedium
        rowSpacing: 12
        Caption { id: languageLabel; text: qsTr("Language") }
        ChoiceField {
            id: languagePicker
            objectName: "harnessLanguage"
            Accessible.name: languageLabel.text
            model: page.inherited.concat(Array.from(appearance.languages))
            textRole: "name"
            valueRole: "id"
            Layout.preferredWidth: 320
            Layout.fillWidth: true
        }
        Caption { id: themeLabel; text: qsTr("Theme") }
        ChoiceField {
            id: themePicker
            objectName: "harnessTheme"
            Accessible.name: themeLabel.text
            model: page.inherited.concat([
                {id: "dark", name: qsTr("Dark")},
                {id: "light", name: qsTr("Light")},
                {id: "hc-dark", name: qsTr("High contrast dark")},
                {id: "hc-light", name: qsTr("High contrast light")}
            ])
            textRole: "name"
            valueRole: "id"
            Layout.fillWidth: true
        }
        Rectangle { Layout.columnSpan: 2; Layout.fillWidth: true; implicitHeight: 1; color: Theme.softLine }
        Caption { id: interfaceLabel; text: qsTr("Interface font size") }
        SizeField { id: interfaceSize; setting: "interfacePx"; Accessible.name: interfaceLabel.text }
        Caption { id: conversationLabel; text: qsTr("Conversation font size") }
        SizeField { id: conversationSize; setting: "conversationPx"; Accessible.name: conversationLabel.text }
        Caption { id: codeLabel; text: qsTr("Code font size") }
        SizeField { id: codeSize; setting: "codePx"; Accessible.name: codeLabel.text }
    }
    Pane {
        Layout.fillWidth: true
        padding: Theme.spaceMedium
        background: Rectangle {
            radius: Theme.radius
            color: Theme.content
            border.width: 1
            border.color: Theme.softLine
        }
        contentItem: ColumnLayout {
            spacing: Theme.spaceTiny
            Caption {
                text: qsTr("Font preview")
                font.pixelSize: interfaceSize.pixels || interfaceSize.automatic
                font.weight: Font.Medium
                color: Theme.secondary
            }
            Caption {
                text: qsTr("The project is ready for analysis.")
                font.pixelSize: conversationSize.pixels || conversationSize.automatic
            }
            Caption {
                text: "int main() { return 0; }"
                font.family: "JetBrains Mono NL"
                font.pixelSize: codeSize.pixels || codeSize.automatic
                font.weight: Font.Medium
            }
        }
    }
}
