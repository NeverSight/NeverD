import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness
import "SourceLocation.js" as SourceLocation

// Navigation acts on the open document only. Keep the original selection
// live during a tentative jump, and never take shortcuts from either draft.
FocusScope {
    id: bar
    required property FilePreview preview
    required property ChatFindBar findBar
    visible: preview.numbered
    implicitHeight: Theme.controlHeight
    readonly property bool reading: visible && (preview.activeFocus || activeFocus || findBar.activeFocus)
                                    && !Window.activeFocusItem?.inputMethodComposing
    property var departure: null
    readonly property bool jumping: !!departure
    readonly property var target: SourceLocation.parse(input.text, preview.sourceLineCount,
                                                      preview.length, preview.documentModel)

    function reset() {
        departure = null
        copied.stop()
        preview.destination = null
    }
    function begin(value = "") {
        if (findBar.opened) findBar.dismiss()
        if (!jumping) {
            // Opening the field must not recenter the line before typing.
            input.text = value || preview.range
            departure = {mark: preview.bookmark(), destination: preview.destination}
        }
        input.forceActiveFocus(Qt.ShortcutFocusReason)
        input.selectAll()
    }
    function showLocation(value) {
        begin(value)
        if (target) accept()
    }
    function accept() {
        if (!target) return
        preview.jump(target, true)
        departure = null
        preview.forceActiveFocus()
    }
    function cancel() {
        if (!jumping) return
        restorePosition()
        departure = null
    }
    function restorePosition() {
        preview.restore(departure.mark)
        preview.destination = departure.destination
    }
    function toggleWrap() {
        const mark = preview.bookmark()
        preview.wordWrap = !preview.wordWrap
        if (findBar.opened && findBar.matchCount) findBar.reveal()
        else preview.restore(mark)
        if (!findBar.opened) preview.forceActiveFocus()
    }
    onTargetChanged: {
        if (!jumping) return
        if (target) preview.jump(target, false)
        else restorePosition()
    }
    onActiveFocusChanged: if (!activeFocus) cancel()
    Keys.onEscapePressed: event => {
        event.accepted = jumping && !input.inputMethodComposing
        if (event.accepted) {
            cancel()
            preview.forceActiveFocus()
        }
    }
    Shortcut {
        id: goToLine
        sequence: "Ctrl+L"
        autoRepeat: false
        enabled: bar.reading
        onActivated: bar.begin()
    }
    Shortcut {
        // Physical Control+G, except while Find owns next match.
        sequence: Qt.platform.os === "osx" ? "Meta+G" : "Ctrl+G"
        autoRepeat: false
        enabled: bar.reading && !findBar.opened
        onActivated: bar.begin()
    }
    Shortcut {
        id: wrapKey
        sequence: "Alt+Z"
        autoRepeat: false
        enabled: bar.reading && !bar.jumping
        onActivated: bar.toggleWrap()
    }
    Shortcut {
        id: copyKey
        sequence: "Ctrl+Shift+C"
        autoRepeat: false
        enabled: bar.reading && !bar.jumping
        onActivated: copyLocation.click()
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        height: 1
        color: Theme.sectionLine
    }
    RowLayout {
        visible: !bar.jumping
        anchors.fill: parent
        spacing: Theme.spaceTiny
        ActionButton {
            id: lineButton
            objectName: "sourceLineButton"
            quiet: true
            font.pointSize: Theme.smallPointSize
            // Keep the logical range in source order under RTL. Clipboard
            // values remain literal and free of directional controls.
            readonly property string lines: appearance.rightToLeft ? "\u2066" + preview.range + "\u2069" : preview.range
            readonly property string label: qsTr("Line %1 / %2").arg(lines).arg(preview.sourceLineCount)
            text: metrics.advanceWidth(label) + 2 * Theme.spaceMedium <= bar.width - 3 * Theme.rowHeight
                ? label : lines
            FontMetrics { id: metrics; font: lineButton.font }
            hint: qsTr("Go to line") + " · " + goToLine.nativeText + "\n" + label
            Layout.minimumWidth: 0
            focusPolicy: Qt.TabFocus
            onClicked: bar.begin()
        }
        ActionButton {
            id: copyLocation
            objectName: "copySourceLocation"
            glyph: copied.running ? "check" : "copy"
            glyphColor: copied.running ? Theme.resultInk : Theme.secondary
            hint: copied.running ? qsTranslate("ChatTranscript", "Copied")
                                 : qsTr("Copy file location") + " · " + copyKey.nativeText + "\n" + preview.location
            focusPolicy: Qt.TabFocus
            onClicked: {
                preview.documentModel.copyText(preview.location)
                copied.restart()
            }
            Timer { id: copied; interval: 1500 }
        }
        ActionButton {
            objectName: "attachSourceSelection"
            visible: preview.hasSelection
            glyph: "quote"
            glyphColor: Theme.resultInk
            hint: qsTranslate("MarkdownView", "Attach as reference")
            text: metrics.advanceWidth(hint) + lineButton.implicitWidth + 2 * Theme.rowHeight
                  + Theme.iconSize + 3 * Theme.spaceMedium < bar.width ? hint : ""
            font.pointSize: Theme.smallPointSize
            focusPolicy: Qt.TabFocus
            onClicked: preview.attachSelection()
        }
        Item { Layout.fillWidth: true }
        ActionButton {
            objectName: "wrapSource"
            glyph: "wrap"
            hint: qsTr("Word wrap") + " · " + wrapKey.nativeText
            checked: preview.wordWrap
            focusPolicy: Qt.TabFocus
            onClicked: bar.toggleWrap()
        }
    }
    RowLayout {
        visible: bar.jumping
        anchors.fill: parent
        spacing: Theme.spaceTiny
        QueryField {
            id: input
            objectName: "sourceLineInput"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            glyph: "go_to"
            Accessible.description: limits.text
            placeholderText: qsTr("Line, line:column or range, e.g. 12, 12:4 or 12-18")
            onAccepted: bar.accept()
        }
        Label {
            id: limits
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceSmall
            textFormat: Text.PlainText
            readonly property string bounds: "1 – " + preview.sourceLineCount
            text: appearance.rightToLeft ? "\u2066" + bounds + "\u2069" : bounds
            font.pointSize: Theme.smallPointSize
            color: input.text && !bar.target ? Theme.attention : Theme.secondary
        }
        ActionButton {
            glyph: "enter"
            enabled: !!bar.target
            hint: qsTr("Go to line")
            onClicked: bar.accept()
        }
        ActionButton {
            glyph: "close_small"
            hint: qsTranslate("WorkspaceSettings", "Cancel")
            onClicked: {
                bar.cancel()
                preview.forceActiveFocus()
            }
        }
    }
}
