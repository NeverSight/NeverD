import QtQuick
import QtQuick.Layouts
import NeverD.Harness

// Both pickers use the same wire values. In the form the value is a draft;
// in a composer it belongs to the saved model, shared by both conversations.
ChoiceField {
    id: choice
    property var backend: null
    property bool compact: false
    readonly property var profile: backend?.modelSettings || ({})
    property var capabilities: profile.capabilities || ({})
    property bool nativeDeepSeek: !!(backend?.modelConfigured &&
        backend.modelDefaults(profile.model, profile.url, 0, 0).deepSeekServer)
    property string selection: profile.reasoningEffort || ""
    signal picked(string key)

    readonly property var levels: {
        const supported = capabilities.effort?.supported_levels || ["low", "medium", "high", "max"]
        if (!nativeDeepSeek) return [""].concat(supported)
        return ["", "off"].concat(["low", "high", "max"].filter(key =>
            supported.includes(key) || (key === "high" && supported.includes("medium"))))
    }
    readonly property var labels: ({"": qsTranslate("ModelSettings", "Server default"),
        off: qsTranslate("ModelSettings", "Off"), low: qsTranslate("ModelSettings", "Low"),
        medium: qsTranslate("ModelSettings", "Medium"), high: qsTranslate("ModelSettings", "High"),
        max: qsTranslate("ModelSettings", "Maximum")})
    readonly property string defaultKey: nativeDeepSeek ? "high" : (capabilities.effort?.default_level || "")
    readonly property string title: qsTranslate("ModelSettings", "Reasoning effort")
    readonly property int selected: Math.max(0, levels.indexOf(nativeDeepSeek && selection === "medium" ? "high" : selection))
    model: levels.map(key => key === "" && defaultKey
        ? labels[""] + " · " + (labels[defaultKey] || defaultKey) : (labels[key] || key))
    currentIndex: selected
    quiet: !!backend
    popup.x: quiet && !mirrored ? width - popup.width : 0
    popup.y: quiet ? -popup.height - Theme.spaceTiny : height + Theme.spaceTiny
    visible: !backend || !!backend.modelConfigured
    enabled: !backend || !backend.credentialBusy
    font.pointSize: quiet ? Theme.smallPointSize : Theme.basePointSize
    readonly property string shortLabel: currentIndex > 0 ? currentText : qsTr("Auto")
    displayText: !quiet ? currentText : compact ? shortLabel : qsTr("Effort: %1").arg(shortLabel)
    TextMetrics { id: labelSize; font: choice.font; text: choice.displayText }
    implicitWidth: quiet ? Math.min(160, Math.ceil(labelSize.advanceWidth) + leftPadding + rightPadding + 6) : 160
    Accessible.name: title
    Accessible.description: currentText
    ThemedToolTip {
        visible: choice.quiet && choice.hovered && !choice.popup.visible
        text: choice.title + " · " + choice.currentText
    }
    onActivated: index => {
        const key = levels[index]
        if (backend && index !== selected) {
            const settings = Object.assign({}, profile, {reasoningEffort: key})
            if (!backend.updateModelSettings(settings, "", false, backend.mcpPath)) {
                currentIndex = Qt.binding(() => selected)
                return
            }
        }
        picked(key)
    }
}
