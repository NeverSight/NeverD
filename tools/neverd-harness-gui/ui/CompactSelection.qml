import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: picker
    property var snapshot: ({})
    property var pins: ({})
    property var transcript: null
    property WheelScroll outerWheel: null
    readonly property var sources: (snapshot.sources || []).filter(s => s.role === "user")
    readonly property var current: sources[choice.currentIndex] || null
    readonly property string key: current?.pinKey || ""
    readonly property string protectedText: current?.protectedText || ""
    readonly property string original: !key && !protectedText ? "" : (transcript?.messages || []).find(m => m.id === current.id)?.text || ""
    readonly property bool customized: !!focusField.text.trim() || Object.keys(pins).length > 0
    visible: !!snapshot.revision
    spacing: Theme.spaceSmall

    function reset(view) {
        pins = {}
        protectionError.visible = false
        focusField.clear()
        snapshot = view || {}
        choice.currentIndex = sources.length - 1
        // Reopening the same source need not change the index. Keep must
        // never pick up a selection from a dismissed preview.
        resetPassage()
    }
    function resetPassage() {
        passage.deselect()
        passage.cursorPosition = 0
        scroller.scrollToStart()
    }
    function focusSummary() { focusField.forceActiveFocus(Qt.ShortcutFocusReason) }
    function options(confirm) {
        return {revision: snapshot.revision, session: snapshot.session, confirm: confirm,
                focus: focusField.text.trim(), pins: pins}
    }
    function describe(source) {
        const kind = ({full: qsTranslate("ContextMeter", "Retained text"),
                       request: qsTranslate("ContextMeter", "Retained text"),
                       excerpt: qsTranslate("ContextMeter", "Partial request"),
                       range: qsTranslate("ContextMeter", "In summary range"),
                       unknown: qsTranslate("ContextMeter", "Source unknown")})[source.kind]
        return (source.protectedText ? qsTr("Protected") + " · " : pins[source.pinKey] ? "✓ " : "")
            + "#" + source.number + " · "
            + (kind || qsTranslate("ContextMeter", "Transcript only")) + " · " + source.excerpt.replace(/\s+/g, " ")
    }
    function toggle() {
        const updated = Object.assign({}, pins)
        if (updated[key]) delete updated[key]
        else updated[key] = passage.selectedText || original
        pins = updated
    }
    function toggleProtection() {
        const backend = transcript.backend
        const side = transcript.sideContext
        const id = current.id
        const selection = {session: snapshot.session, revision: snapshot.revision,
                           id: id, text: protectedText ? "" : passage.selectedText || original}
        if (!backend.setContextProtection(side, selection)) {
            protectionError.visible = true
            return
        }
        protectionError.visible = false
        snapshot = backend.previewNextContext(side)
        choice.currentIndex = sources.findIndex(s => s.id === id)
        passage.deselect()
    }
    function estimate() {
        // Only the selected text, not the future summary or request envelope.
        let bytes = 0
        for (const id of Object.keys(pins)) {
            const json = JSON.stringify(pins[id])
            bytes += encodeURIComponent(json).replace(/%../g, "x").length
        }
        return Math.ceil(bytes / (snapshot.bytesPerToken || 1))
    }

    Field {
        id: focusField
        objectName: "compactFocus"
        Layout.fillWidth: true
        maximumLength: picker.snapshot.focusLimit || 0
        placeholderText: qsTr("Summary focus (optional)")
        Accessible.name: placeholderText
    }
    ChoiceField {
        id: choice
        objectName: "compactSource"
        Layout.fillWidth: true
        visible: picker.sources.length > 0
        model: picker.sources.map(s => picker.describe(s))
        onCurrentIndexChanged: picker.resetPassage()
    }
    ScrollPane {
        id: scroller
        objectName: "compactPassageView"
        Layout.fillWidth: true
        // Fit whole lines of the actual passage: a fallback font can be
        // taller than the interface font. Leave room to select two lines.
        Layout.preferredHeight: {
            const inset = passage.topPadding + passage.bottomPadding
            const line = Math.max(1, passage.contentHeight / Math.max(1, passage.lineCount))
            const rows = Math.max(2, Math.floor((116 - inset) / line))
            return Math.min(Math.ceil(inset + rows * line), Math.max(56, passage.implicitHeight))
        }
        visible: !!picker.original
        wheelInput.outerWheel: picker.outerWheel
        contentWidth: availableWidth
        NoteField {
            id: passage
            objectName: "compactPassage"
            Accessible.name: choice.displayText
            text: picker.protectedText || picker.pins[picker.key] || picker.original
            readOnly: true
            persistentSelection: true
            background: InputSurface {
                focused: passage.activeFocus
                paper: Theme.toolPaper
                outline: Theme.highContrast ? Theme.borderStrong : paper
            }
        }
    }
    GridLayout {
        Layout.fillWidth: true
        columnSpacing: Theme.spaceSmall
        rowSpacing: Theme.spaceTiny
        columns: keep.visible && keep.implicitWidth + estimateLabel.implicitWidth + columnSpacing > picker.width ? 1 : 2
        ActionButton {
            id: keep
            objectName: "keepPassage"
            Layout.maximumWidth: picker.width
            wrapLabel: true
            visible: !!picker.original && !picker.protectedText
            enabled: !!picker.pins[picker.key] || !!(passage.selectedText || picker.original).trim()
            text: picker.pins[picker.key] ? qsTranslate("EditMenu", "Undo")
                : passage.selectedText ? qsTr("Keep selection") : qsTr("Keep message")
            onClicked: picker.toggle()
        }
        Label {
            id: estimateLabel
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: qsTr("Selected for this summary: %1 · ≈%2 tokens").arg(Object.keys(picker.pins).length).arg(picker.estimate())
            wrapMode: Text.Wrap
            color: Theme.secondary
            font.pointSize: Theme.smallPointSize
        }
    }
    ActionButton {
        objectName: "protectPassage"
        Layout.maximumWidth: picker.width
        wrapLabel: true
        visible: !!picker.original && !picker.pins[picker.key]
            && typeof picker.transcript?.backend?.setContextProtection === "function"
        enabled: !!picker.protectedText || !!(passage.selectedText || picker.original).trim()
        text: picker.protectedText ? qsTr("Remove protection")
            : passage.selectedText ? qsTr("Protect selection in this chat")
                                   : qsTr("Protect message in this chat")
        onClicked: picker.toggleProtection()
    }
    Label {
        id: protectionError
        Layout.fillWidth: true
        visible: false
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Theme.error
        text: qsTranslate("neverd::harness::HarnessController", "Check the selection and reopen the compaction preview.")
    }
}
