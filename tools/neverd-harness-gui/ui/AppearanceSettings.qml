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
    component Caption: FormLabel {
        Layout.alignment: Qt.AlignVCenter
    }
    // Preview the actual selected pixels, not the current form label font.
    component SampleText: Label {
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        Layout.fillWidth: true
    }
    // Only the sample follows a hover or arrow. The check stays with
    // the draft until the user selects a row.
    component PreviewField: ChoiceField {
        // The script's fallback font can be taller than the base font.
        readonly property int optionHeight: Math.max(Theme.navigationHeight, contentItem.implicitHeight + Theme.spaceSmall)
        readonly property int previewIndex: popup.visible && highlightedIndex >= 0
                                            ? highlightedIndex : currentIndex
    }
    component SizeField: PreviewField {
        id: field
        required property string setting
        readonly property int automatic: appearance.defaults[setting]
        function pixelsAt(index) { return index > 0 ? appearance.sizes[index - 1] : 0 }
        readonly property int pixels: pixelsAt(currentIndex)
        readonly property int previewPixels: pixelsAt(previewIndex) || automatic
        // Measure after scrolling, before the popup decides whether to flip
        // over the sample. Keep the menu still while trying larger fonts.
        popup.y: -popup.height - Theme.spaceTiny
        popup.onAboutToShow: {
            const inset = 2 * field.popup.padding
            const room = field.mapToItem(null, 0, 0).y - Theme.spaceTiny - field.popup.margins - inset
            const rows = Math.max(1, Math.min(field.count, 7, Math.floor(room / field.optionHeight)))
            field.popup.height = rows * field.optionHeight + inset
        }
        function select(px) { currentIndex = appearance.sizes.indexOf(px) + 1 }
        model: [qsTr("Default (%1 px)").arg(automatic)].concat(
                   appearance.sizes.map(px => qsTr("%1 px").arg(px)))
        Layout.fillWidth: true
    }

    GridLayout {
        Layout.fillWidth: true
        columns: 2
        columnSpacing: Theme.spaceMedium
        // Grow the space between fields with the menu rows, so the sixth
        // theme stays clear of the sample even at large interface sizes.
        rowSpacing: Math.ceil(themePicker.optionHeight / 3)
        Caption { id: themeLabel; text: qsTr("Theme") }
        PreviewField {
            id: themePicker
            objectName: "harnessTheme"
            Accessible.name: themeLabel.text
            // Match the workbench's two-stroke swatches. Inherited themes
            // identify their source, not today's coincidentally equal colors.
            optionMark: Component {
                Item {
                    id: mark
                    readonly property string key: parent.optionValue
                    readonly property bool inherited: key === "workbench" || key === "system"
                    readonly property var scheme: inherited ? null : appearance.previewTheme(key)
                    readonly property var tones: scheme ? Theme.readingPalette(scheme.mode, scheme.light, scheme.highContrast) : null
                    Icon {
                        visible: mark.inherited
                        name: mark.key === "system" ? "desktop" : "split_horizontal"
                        color: Theme.workbenchInk
                    }
                    Rectangle {
                        visible: !!mark.scheme
                        anchors.fill: parent
                        anchors.margins: 1
                        radius: 3
                        color: mark.tones?.content ?? "transparent"
                        border.color: mark.scheme?.highContrast ? appearance.chromeColor("Separator", mark.scheme.mode)
                                                              : Theme.tint(Theme.text, 0.32)
                        Rectangle { x: 3; y: 4; width: 8; height: 2; color: mark.tones?.syntax.type ?? "transparent" }
                        Rectangle { x: 3; y: 8; width: 5; height: 2; color: mark.tones?.syntax["function"] ?? "transparent" }
                    }
                }
            }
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
        Rectangle { Layout.columnSpan: 2; Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        Caption { id: interfaceLabel; text: qsTr("Interface font size") }
        SizeField { id: interfaceSize; setting: "interfacePx"; Accessible.name: interfaceLabel.text }
        Caption { id: conversationLabel; text: qsTr("Conversation font size") }
        SizeField { id: conversationSize; setting: "conversationPx"; Accessible.name: conversationLabel.text }
        Caption { id: codeLabel; text: qsTr("Code font size") }
        SizeField { id: codeSize; setting: "codePx"; Accessible.name: codeLabel.text }
    }
    Pane {
        id: sample
        objectName: "appearancePreview"
        Layout.fillWidth: true
        padding: Theme.spaceMedium
        readonly property string candidate: themePicker.valueAt(themePicker.previewIndex) || ""
        readonly property var choice: candidate === appearance.preferences.theme || !candidate
                                      ? appearance : appearance.previewTheme(candidate)
        readonly property int mode: choice === appearance ? appearance.themeMode : choice.mode
        readonly property color accent: appearance.chromeColor("IconNavigation", mode)
        readonly property var colors: Theme.readingPalette(mode, choice.light, choice.highContrast)
        background: Rectangle {
            radius: Theme.controlRadius
            color: sample.colors.content
            border.color: sample.choice.highContrast || Theme.highContrast
                          ? appearance.chromeColor("Separator", sample.mode)
                          : Theme.tint(sample.colors.text, 0.15)
        }
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Icon { name: "comment"; color: sample.accent }
                SampleText {
                    text: qsTr("Font preview")
                    font.pixelSize: interfaceSize.previewPixels
                    font.weight: Font.Medium
                    color: sample.colors.secondary
                }
            }
            SampleText {
                text: qsTr("The project is ready for analysis.")
                font.pixelSize: conversationSize.previewPixels
                color: sample.colors.prose
            }
            Pane {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                padding: Theme.spaceSmall
                background: Rectangle {
                    color: sample.colors.code
                    radius: Theme.checkRadius
                    border.width: sample.choice.highContrast ? 1 : 0
                    border.color: appearance.chromeColor("Separator", sample.mode)
                }
                // Keep the example left to right, including in a mirrored form.
                contentItem: Flow {
                    LayoutMirroring.enabled: false
                    LayoutMirroring.childrenInherit: true
                    Repeater {
                        model: ["int", " main", "() { ", "return", " ", "0", "; }"]
                        delegate: Label {
                            required property int index
                            required property string modelData
                            textFormat: Text.PlainText
                            text: modelData
                            font.family: "JetBrains Mono NL"
                            font.pixelSize: codeSize.previewPixels
                            font.weight: Font.Medium
                            color: index === 0 ? sample.colors.syntax.type
                                 : index === 1 ? sample.colors.syntax["function"]
                                 : index === 3 ? sample.colors.syntax.control
                                 : index === 5 ? sample.colors.syntax.number : sample.colors.prose
                        }
                    }
                }
            }
        }
    }
}
