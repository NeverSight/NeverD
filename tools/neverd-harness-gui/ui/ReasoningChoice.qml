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
    readonly property var labels: ({"": qsTr("Auto"),
        off: qsTranslate("ModelSettings", "Off"), low: qsTranslate("ModelSettings", "Low"),
        medium: qsTranslate("ModelSettings", "Medium"), high: qsTranslate("ModelSettings", "High"),
        xhigh: qsTranslate("ModelSettings", "Extra high"), max: qsTranslate("ModelSettings", "Maximum")})
    readonly property string defaultKey: nativeDeepSeek ? "high" : (capabilities.effort?.default_level || "")
    readonly property string title: qsTranslate("ModelSettings", "Reasoning effort")
    readonly property int selected: Math.max(0, levels.indexOf(nativeDeepSeek && (selection === "medium" || selection === "xhigh") ? "high" : selection))
    model: levels.map(key => labels[key] || key)
    readonly property string defaultHint: qsTr("Local rules first. Unclear tasks may add one request to the current model or an enabled advisor. Start with ultrathink for the highest confirmed level.")
        + (defaultKey ? " " + qsTranslate("ModelSettings", "Default") + " · " + (labels[defaultKey] || defaultKey) : "")
    currentIndex: selected
    quiet: !!backend
    // The composer needs room for one translated label and a trailing check,
    // even when the trigger is showing only the current level.
    popup.width: Math.max(width, quiet ? 136 : 0, Math.min(360, fittingWidth + Theme.spaceLarge))
    popup.x: quiet && !mirrored ? width - popup.width : 0
    popup.y: quiet ? -popup.height - Theme.spaceTiny : height + Theme.spaceTiny
    visible: !backend || !!backend.modelConfigured
    enabled: !backend || !backend.credentialBusy
    font.pointSize: quiet ? Theme.smallPointSize : Theme.basePointSize
    TextMetrics {
        id: caption
        font: choice.font
        renderType: Text.NativeRendering
        text: qsTr("Effort: %1").arg(choice.currentText)
    }
    readonly property real captionWidth: Math.ceil(caption.advanceWidth) + leftPadding + rightPadding + 6
    displayText: !quiet || compact ? currentText : caption.text
    property real triggerLimit: 160
    implicitWidth: quiet ? Math.min(triggerLimit, Math.ceil(implicitContentWidth) + leftPadding + rightPadding + Theme.spaceTiny) : 160
    Accessible.name: title
    Accessible.description: currentIndex === 0 ? defaultHint : currentText
    // Preview with the pointer or keyboard; only the check means selected.
    delegate: ItemDelegate {
        id: row
        required property var modelData
        required property int index
        readonly property int gap: index === 0 && choice.count > 1 ? Theme.spaceSmall : 0
        readonly property int gutter: ListView.view?.contentHeight > ListView.view?.height ? ListView.view.bar.width : 0
        width: ListView.view ? ListView.view.width : choice.width - 2 * choice.popup.padding
        implicitHeight: Theme.navigationHeight + gap
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        padding: 0
        bottomPadding: gap
        bottomInset: gap
        leftPadding: Theme.spaceSmall + (mirrored ? gutter : 0)
        rightPadding: Theme.spaceSmall + (mirrored ? 0 : gutter)
        text: modelData
        hoverEnabled: !parkedPointer.enabled
        highlighted: choice.highlightedIndex === index
        Accessible.selected: index === choice.selected
        ThemedToolTip {
            visible: row.hovered && row.index === 0
            text: choice.defaultHint
        }
        contentItem: RowLayout {
            spacing: Theme.spaceSmall
            Label {
                text: row.text
                textFormat: Text.PlainText
                font: choice.font
                color: row.highlighted ? Theme.menuSelectionText : Theme.menuText
                horizontalAlignment: Text.AlignLeft
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                Layout.minimumWidth: 0
                Layout.fillWidth: true
                Layout.fillHeight: true
            }
            Icon {
                name: "check"
                opacity: row.index === choice.selected ? 1 : 0
                color: row.highlighted ? Theme.menuSelectionText : Theme.menuText
            }
        }
        background: Rectangle {
            radius: Theme.controlRadius - choice.popup.padding
            color: row.highlighted ? Theme.menuSelection : "transparent"
            border.width: Theme.highContrast && row.highlighted ? 1 : 0
            border.color: Theme.menuSelectionBorder
            Rectangle {
                visible: row.gap > 0
                x: row.leftPadding
                y: parent.height + row.gap / 2
                width: row.availableWidth
                height: 1
                color: Theme.softLine
            }
        }
    }
    // Opening under a stationary cursor can send hover events before the
    // first arrow key. Leave clicks enabled, but wait for actual movement
    // before letting Qt move the highlight away from the saved level.
    HoverHandler {
        id: parkedPointer
        parent: choice.Overlay.overlay
        enabled: false
        property point origin
        onHoveredChanged: if (hovered) origin = point.scenePosition
        onPointChanged: if (hovered && point.scenePosition !== origin) enabled = false
    }
    Shortcut {
        id: shortcut
        sequence: Qt.platform.os === "osx" ? "Meta+Shift+M" : "Ctrl+Shift+M"
        enabled: choice.visible && choice.enabled && !!choice.editor?.activeFocus && !choice.editor.inputMethodComposing
        autoRepeat: false
        onActivated: {
            parkedPointer.enabled = true
            choice.popup.open()
            choice.forceActiveFocus(Qt.ShortcutFocusReason)
        }
    }
    Connections {
        target: choice.popup
        function onClosed() {
            parkedPointer.enabled = false
            if (choice.editor && choice.activeFocus) choice.editor.forceActiveFocus()
        }
    }
    ThemedToolTip {
        visible: choice.hovered && !choice.popup.visible &&
                 (choice.quiet || choice.currentIndex === 0)
        text: choice.title + " · " + choice.Accessible.description + (choice.quiet ? " · " + shortcut.nativeText : "")
    }

    function command(openSettings) {
        return {key: "effort", icon: "options", label: title, acceptsText: true, run: openSettings,
            options: !visible || !enabled ? [] : levels.map((key, index) => ({
                key: "effort " + (key || "auto"), token: key || "auto", label: model[index],
                aliases: key ? [] : ["default", qsTranslate("ModelSettings", "Default")],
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
