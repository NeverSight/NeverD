import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Both pickers use the same wire values. In the form the value is a draft;
// in a composer it belongs to the saved model, shared by both conversations.
ChoiceField {
    id: choice
    property var backend: null
    property Item editor: null
    property bool compact: false
    readonly property var profile: backend?.modelSettings || ({})
    property var capabilities: profile.capabilities || ({})
    property bool nativeDeepSeek: !!(backend?.modelConfigured &&
        backend.modelDefaults(profile.model, profile.url, 0, 0).deepSeekServer)
    property string selection: profile.reasoningEffort || ""
    signal picked(string key)

    readonly property var levels: {
        const supported = capabilities.effort?.supported_levels || ["low", "medium", "high", "xhigh", "max"]
        if (!nativeDeepSeek) return [""].concat(supported)
        return ["", "off"].concat(["low", "high", "max"].filter(key =>
            supported.includes(key) || (key === "high" && (supported.includes("medium") || supported.includes("xhigh")))))
    }
    readonly property var labels: ({"": qsTranslate("ModelSettings", "Default"),
        off: qsTranslate("ModelSettings", "Off"), low: qsTranslate("ModelSettings", "Low"),
        medium: qsTranslate("ModelSettings", "Medium"), high: qsTranslate("ModelSettings", "High"),
        xhigh: qsTranslate("ModelSettings", "Extra high"), max: qsTranslate("ModelSettings", "Maximum")})
    readonly property string defaultKey: nativeDeepSeek ? "high" : (capabilities.effort?.default_level || "")
    readonly property string title: qsTranslate("ModelSettings", "Reasoning effort")
    readonly property int selected: Math.max(0, levels.indexOf(nativeDeepSeek && (selection === "medium" || selection === "xhigh") ? "high" : selection))
    model: levels.map(key => labels[key] || key)
    readonly property string defaultHint: defaultKey ? labels[""] + " · " + (labels[defaultKey] || defaultKey) : labels[""]
    currentIndex: selected
    quiet: !!backend
    TextMetrics { id: tokenSize; font.pointSize: Theme.smallPointSize; text: "medium" }
    // Fit the checkmark, label and optional token at larger interface sizes.
    popup.width: Math.max(width, quiet ? 220 : 0,
        Math.min(360, fittingWidth + Theme.spaceLarge + (quiet ? Math.ceil(tokenSize.advanceWidth) : 0)))
    popup.x: quiet && !mirrored ? width - popup.width : 0
    popup.y: quiet ? -popup.height - Theme.spaceTiny : height + Theme.spaceTiny
    visible: !backend || !!backend.modelConfigured
    enabled: !backend || !backend.credentialBusy
    font.pointSize: quiet ? Theme.smallPointSize : Theme.basePointSize
    displayText: !quiet || compact ? currentText : qsTr("Effort: %1").arg(currentText)
    TextMetrics { id: labelSize; font: choice.font; text: choice.displayText }
    implicitWidth: quiet ? Math.min(160, Math.ceil(labelSize.advanceWidth) + leftPadding + rightPadding + 6) : 160
    Accessible.name: title
    Accessible.description: currentIndex === 0 ? defaultHint : currentText
    // The check marks the saved value, independently of the row being
    // previewed by the keyboard. Keep the wire spelling for /effort.
    delegate: ItemDelegate {
        id: row
        required property var modelData
        required property int index
        readonly property string token: choice.levels[index] || ""
        width: ListView.view ? ListView.view.width : choice.width - 8
        implicitHeight: Theme.rowHeight - 2
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        readonly property int gutter: ListView.view?.contentHeight > ListView.view?.height ? ListView.view.bar.width : 0
        leftPadding: Theme.spaceSmall + (mirrored ? gutter : 0)
        rightPadding: Theme.spaceSmall + (mirrored ? 0 : gutter)
        text: modelData
        highlighted: choice.highlightedIndex === index
        Accessible.selected: index === choice.selected
        ThemedToolTip {
            visible: row.hovered && row.index === 0 && !!choice.defaultKey
            text: choice.defaultHint
        }
        contentItem: RowLayout {
            spacing: Theme.spaceSmall
            Icon {
                name: "check"
                opacity: row.index === choice.selected ? 1 : 0
                color: row.highlighted || row.hovered ? Theme.menuSelectionText : Theme.menuText
                Layout.preferredWidth: 16
                Layout.preferredHeight: 16
            }
            Label {
                text: row.text
                textFormat: Text.PlainText
                font: choice.font
                color: row.highlighted || row.hovered ? Theme.menuSelectionText : Theme.menuText
                elide: Text.ElideRight
                Layout.minimumWidth: 0
                Layout.fillWidth: true
            }
            Label {
                visible: choice.quiet && row.index > 0 && row.text.toLowerCase() !== row.token
                text: row.token
                textFormat: Text.PlainText
                font.pointSize: Theme.smallPointSize
                color: row.highlighted || row.hovered ? Theme.menuSelectionText : Theme.quiet
            }
        }
        background: Rectangle {
            radius: Theme.toolRadius
            color: row.highlighted || row.hovered ? Theme.menuSelection : "transparent"
            border.width: Theme.highContrast && (row.highlighted || row.hovered) ? 1 : 0
            border.color: Theme.menuSelectionBorder
        }
    }
    Shortcut {
        id: shortcut
        sequence: Qt.platform.os === "osx" ? "Meta+Shift+M" : "Ctrl+Shift+M"
        enabled: choice.visible && choice.enabled && !!choice.editor?.activeFocus && !choice.editor.inputMethodComposing
        autoRepeat: false
        onActivated: {
            choice.popup.open()
            choice.forceActiveFocus(Qt.ShortcutFocusReason)
        }
    }
    Connections {
        target: choice.popup
        function onClosed() {
            if (choice.editor && choice.activeFocus) choice.editor.forceActiveFocus()
        }
    }
    ThemedToolTip {
        visible: choice.hovered && !choice.popup.visible &&
                 (choice.quiet || (choice.currentIndex === 0 && !!choice.defaultKey))
        text: choice.title + " · " + choice.Accessible.description + (choice.quiet ? " · " + shortcut.nativeText : "")
    }

    function command(openSettings) {
        return {key: "effort", icon: "options", label: title, acceptsText: true, run: openSettings,
            options: !visible || !enabled ? [] : levels.map((key, index) => ({
                key: "effort " + (key || "auto"), token: key || "auto", label: model[index],
                icon: index === selected ? "check" : "options", run: () => pick(key)
            }))}
    }
    onActivated: index => pick(levels[index])
    function pick(key) {
        if (backend && key !== selection) {
            const settings = Object.assign({}, profile, {reasoningEffort: key})
            if (!backend.updateModelSettings(settings, "", false, backend.mcpPath)) {
                currentIndex = Qt.binding(() => selected)
                return false
            }
        }
        picked(key)
        return true
    }
}
