import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Read-only, unlike command search. Searching for a binding must never
// execute it or substitute the search text for the active draft.
Dialog {
    id: guide
    required property var backend
    parent: Overlay.overlay
    anchors.centerIn: parent
    modal: true
    focus: true
    width: Math.min(Math.max(520, Theme.baseMetrics.height * 25), parent.width - 48)
    height: Math.min(Theme.navigationHeight * 14 + 96, parent.height - 48)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceMedium
    bottomPadding: Theme.spaceMedium
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; color: Theme.background }
    onAboutToShow: {
        query.clear()
        rows.stopWheel()
        rows.positionViewAtBeginning()
    }
    onOpened: query.forceActiveFocus(Qt.ShortcutFocusReason)

    readonly property string composer: qsTr("In the composer")
    readonly property string reading: qsTr("Reading")
    readonly property string main: qsTranslate("ResearchView", "Main conversation")
    readonly property string workspace: qsTr("Workspace")
    // Qt's portable Ctrl is Command on macOS. Tab cycling and effort
    // intentionally use the physical Control key there.
    readonly property string physical: Qt.platform.os === "osx" ? "Meta+" : "Ctrl+"
    function binding(group, label, sequence) {
        return {group, label, sequence, keys: backend.shortcutText(sequence)}
    }
    readonly property var bindings: [
        binding(composer, qsTranslate("ChatComposer", "Search commands"), "Ctrl+Shift+P"),
        binding(composer, qsTranslate("PromptHistory", "Search prompts in this chat"), "Ctrl+R"),
        binding(composer, qsTranslate("PromptHistory", "Jump to question"), "Ctrl+Shift+O"),
        binding(composer, qsTr("Stash or restore draft"), "Ctrl+S"),
        binding(composer, qsTranslate("ChatComposer", "Copy latest reply"), "Ctrl+Shift+C"),
        binding(composer, qsTranslate("ModelSettings", "Reasoning effort"), physical + "Shift+M"),
        binding(composer, qsTranslate("Main", "Rename conversation"), "Ctrl+Alt+R"),
        binding(composer, qsTranslate("ChatTranscript", "Reply outline"), "Ctrl+Shift+J"),
        binding(reading, qsTranslate("ChatFindBar", "Find in chat"), "Ctrl+F"),
        binding(reading, qsTranslate("ChatFindBar", "Next match"), "Ctrl+G"),
        binding(reading, qsTranslate("ChatFindBar", "Previous match"), "Ctrl+Shift+G"),
        binding(reading, qsTr("Larger text"), "Ctrl++"),
        binding(reading, qsTr("Smaller text"), "Ctrl+-"),
        binding(reading, qsTr("Reset text size"), "Ctrl+0"),
        binding(main, qsTranslate("Main", "Search projects and conversations"), "Ctrl+K"),
        binding(main, qsTranslate("Main", "Search listed files"), "Ctrl+P"),
        binding(main, qsTranslate("ConversationPicker", "Needs approval"), "Ctrl+Alt+A"),
        binding(main, qsTranslate("Main", "Pin conversation"), "Ctrl+Alt+P"),
        binding(main, qsTr("Next conversation"), physical + "Tab"),
        binding(main, qsTr("Previous conversation"), physical + "Shift+Tab"),
        binding(workspace, qsTranslate("Main", "Open side chat"), "Ctrl+Alt+S"),
        binding(workspace, qsTr("Toggle projects"), "Ctrl+Shift+B"),
        binding(workspace, qsTr("Toggle sidebar"), "Ctrl+B"),
        binding(workspace, qsTranslate("ProjectSidebar", "New project"), "Ctrl+N"),
        binding(workspace, qsTranslate("ProjectSidebar", "Open project…"), "Ctrl+O"),
        binding(workspace, qsTranslate("WorkspaceSettings", "Workspace settings"), "Ctrl+,"),
        binding(workspace, qsTr("Keyboard shortcuts"), "Ctrl+/")
    ]
    readonly property var matches: {
        const needle = query.text.trim().toLowerCase()
        if (!needle) return bindings
        const chord = needle.replace(/\s/g, "")
        return bindings.filter(row => row.label.toLowerCase().includes(needle)
            || row.group.toLowerCase().includes(needle)
            || row.sequence.toLowerCase().includes(chord)
            || row.keys.toLowerCase().includes(chord))
    }
    contentItem: ColumnLayout {
        spacing: Theme.spaceSmall
        RowLayout {
            Layout.fillWidth: true
            SheetHeading {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                padding: 0
                glyph: "keyboard"
                text: qsTr("Keyboard shortcuts")
            }
            ActionButton {
                glyph: "close"
                hint: qsTranslate("WindowControl", "Close") + " · Esc"
                onClicked: guide.close()
            }
        }
        QueryField {
            id: query
            objectName: "shortcutSearch"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            placeholderText: qsTr("Search actions or keys")
            Keys.onPressed: event => {
                if (inputMethodComposing || event.modifiers !== Qt.NoModifier) return
                const step = event.key === Qt.Key_Up ? -Theme.navigationHeight
                           : event.key === Qt.Key_Down ? Theme.navigationHeight
                           : event.key === Qt.Key_PageUp ? -rows.height
                           : event.key === Qt.Key_PageDown ? rows.height : 0
                if (!step) return
                event.accepted = true
                rows.stopWheel()
                rows.contentY = rows.originY + Math.max(0, Math.min(rows.contentHeight - rows.height,
                    rows.contentY - rows.originY + step))
            }
        }
        ScrollList {
            id: rows
            objectName: "shortcutList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: guide.matches
            onModelChanged: positionViewAtBeginning()
            PaneHint {
                objectName: "shortcutEmpty"
                anchors.centerIn: parent
                width: parent.width
                glyph: "search"
                text: qsTranslate("WorkspaceSettings", "No matches")
                visible: !rows.count
            }
            delegate: Column {
                id: row
                required property var modelData
                required property int index
                width: rows.width - Theme.spaceSmall
                Label {
                    visible: row.index === 0 || rows.model[row.index - 1]?.group !== row.modelData.group
                    topPadding: Theme.spaceSmall
                    bottomPadding: Theme.spaceTiny
                    text: row.modelData.group
                    textFormat: Text.PlainText
                    font.pointSize: Theme.smallPointSize
                    font.weight: Font.Medium
                    color: Theme.secondary
                }
                RowLayout {
                    objectName: "shortcut:" + row.modelData.sequence
                    width: parent.width
                    height: Math.max(Theme.navigationHeight, implicitHeight + Theme.spaceTiny)
                    spacing: Theme.spaceMedium
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.PlainText
                        text: row.modelData.label
                        color: Theme.text
                        wrapMode: Text.Wrap
                    }
                    Label {
                        textFormat: Text.PlainText
                        text: row.modelData.keys
                        font.pointSize: Theme.smallPointSize
                        color: Theme.secondary
                        horizontalAlignment: Text.AlignHCenter
                        leftPadding: Theme.spaceSmall
                        rightPadding: Theme.spaceSmall
                        padding: 2
                        background: Rectangle {
                            radius: Theme.checkRadius
                            color: Theme.raised
                            border.color: Theme.inputLine
                        }
                    }
                }
            }
        }
    }
}
