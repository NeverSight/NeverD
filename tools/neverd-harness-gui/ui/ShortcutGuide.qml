pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Read-only, unlike command search. Searching for a binding must never
// execute it or substitute the search text for the active draft.
SheetDialog {
    id: guide
    required property var backend
    property bool editorMode: false
    parent: Overlay.overlay
    modal: true
    focus: true
    width: Math.min(Math.max(520, Theme.baseMetrics.height * 25), parent.width - 48)
    height: Math.min(Theme.navigationHeight * 14 + 96, parent.height - 48)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    bottomPadding: Theme.spaceMedium
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; color: Theme.background }
    onAboutToShow: {
        query.clear()
        rows.stopWheel()
        rows.positionViewAtBeginning()
    }
    onOpened: {
        query.forceActiveFocus(Qt.ShortcutFocusReason)
        if (!editorMode && backend.previewTitle) {
            rows.forceLayout()
            rows.positionViewAtIndex(bindings.findIndex(entry => entry.group === files), ListView.Beginning)
        }
    }

    readonly property string composer: qsTr("In the composer")
    readonly property string emptyComposer: qsTr("When the composer is empty")
    readonly property string reading: qsTr("Reading")
    readonly property string files: qsTranslate("Main", "Project files")
    readonly property string main: qsTranslate("ResearchView", "Main conversation")
    readonly property string workspace: qsTr("Workspace")
    // Qt's portable Ctrl is Command on macOS. Tab cycling and effort
    // intentionally use the physical Control key there.
    readonly property string physical: Qt.platform.os === "osx" ? "Meta+" : "Ctrl+"
    readonly property string backKey: Qt.platform.os === "osx" ? "Meta+-"
        : Qt.platform.os === "windows" ? "Alt+Left" : "Ctrl+Alt+-"
    readonly property string forwardKey: Qt.platform.os === "osx" ? "Meta+Shift+-"
        : Qt.platform.os === "windows" ? "Alt+Right" : "Ctrl+Shift+-"
    function binding(group, label, sequence, alternate = "") {
        const keys = [backend.shortcutText(sequence)]
        if (alternate) keys.push(backend.shortcutText(alternate))
        return {group, label, sequence, alternate, keys}
    }
    readonly property string editor: qsTranslate("EditorWorkspace", "Code editor")
    readonly property string lines: qsTr("Line editing")
    function groupIcon(group) {
        if (group === editor) return "code"
        if (group === lines) return "edit"
        if (group === "Git") return "git"
        if (group === files) return "folder"
        if (group === composer) return "edit"
        if (group === reading || group === emptyComposer) return "outline"
        if (group === main) return "comment"
        return "options"
    }
    readonly property var bindings: editorMode ? [
        binding(editor, qsTranslate("Main", "Search listed files"), "Ctrl+P"),
        binding(editor, qsTranslate("EditorWorkspace", "Open file"), "Ctrl+O"),
        binding(editor, qsTranslate("EditorWorkspace", "New file"), "Ctrl+N"),
        binding(editor, qsTranslate("PathDialog", "Save"), "Ctrl+S"),
        binding(editor, qsTranslate("EditorWorkspace", "Save all"), "Ctrl+Shift+S"),
        binding(editor, qsTranslate("SidebarTabs", "Close tab"), "Ctrl+W"),
        binding(editor, qsTranslate("EditorWorkspace", "Reopen closed file"), "Ctrl+Shift+T"),
        binding(editor, qsTranslate("EditorWorkspace", "Previous location"), backKey),
        binding(editor, qsTranslate("EditorWorkspace", "Next location"), forwardKey),
        binding(editor, qsTranslate("CodeEditor", "Find"), "Ctrl+F"),
        binding(editor, qsTranslate("PathDialog", "Replace"), "Ctrl+H"),
        binding(editor, qsTranslate("CodeEditor", "Match whole word"), Qt.platform.os === "osx" ? "Ctrl+Alt+W" : "Alt+W"),
        binding(editor, qsTranslate("CodeEditor", "Find in selection"), Qt.platform.os === "osx" ? "Ctrl+Alt+L" : "Alt+L"),
        binding(editor, qsTranslate("ChatFindBar", "Next match"), "F3"),
        binding(editor, qsTranslate("ChatFindBar", "Previous match"), "Shift+F3"),
        binding(editor, qsTranslate("SourceBar", "Go to line"), "Ctrl+L", physical + "G"),
        binding(editor, qsTranslate("SourceBar", "Copy file location"), "Ctrl+Shift+C"),
        binding(editor, qsTranslate("SourceBar", "Word wrap"), "Alt+Z"),
        binding(lines, qsTranslate("CodeEditor", "Insert line above"), "Ctrl+Shift+Return"),
        binding(lines, qsTranslate("CodeEditor", "Insert line below"), "Ctrl+Return"),
        binding(lines, qsTranslate("CodeEditor", "Delete line"), "Ctrl+Shift+K"),
        binding(lines, qsTr("Move line"), "Alt+Up", "Alt+Down"),
        binding(lines, qsTr("Duplicate line"), "Shift+Alt+Up", "Shift+Alt+Down"),
        binding(workspace, qsTr("Toggle sidebar"), "Ctrl+B"),
        binding(workspace, qsTranslate("SidePanel", "Files"), "Ctrl+Shift+E"),
        binding(workspace, qsTranslate("EditorWorkspace", "Source control"), "Ctrl+Shift+G"),
        binding(workspace, qsTr("Keyboard shortcuts"), "Ctrl+/"),
        binding("Git", qsTranslate("GitPanel", "Filter by path"), "Ctrl+F"),
        binding("Git", qsTranslate("GitPanel", "Filter by path") + " · " + qsTranslate("GitPanel", "View diff"), "Return"),
        binding("Git", qsTranslate("GitPanel", "Filter by path") + " · " + qsTranslate("EditorWorkspace", "Edit file"), "Shift+Return"),
        binding("Git", qsTr("Preview next change"), "Alt+F5"),
        binding("Git", qsTr("Preview previous change"), "Shift+Alt+F5"),
        binding("Git", qsTranslate("GitDiffNavigator", "Next changed file"), "Alt+PgDown"),
        binding("Git", qsTranslate("GitDiffNavigator", "Previous changed file"), "Alt+PgUp"),
        binding("Git", qsTranslate("CodeEditor", "Search changes in this file"), "Ctrl+Shift+J"),
        binding("Git", qsTranslate("CodeEditor", "Next change"), "F7"),
        binding("Git", qsTranslate("CodeEditor", "Previous change"), "Shift+F7"),
        binding("Git", qsTr("Stage or unstage selection or block"), "Ctrl+Return")
    ] : [
        binding(composer, qsTranslate("ChatComposer", "Search commands"), "Ctrl+Shift+P"),
        binding(composer, qsTranslate("PromptHistory", "Search prompts in this chat"), "Ctrl+R"),
        binding(composer, qsTranslate("PromptHistory", "Jump to question"), "Ctrl+Shift+O"),
        binding(composer, qsTr("Stash or restore draft"), "Ctrl+S"),
        binding(composer, qsTranslate("Conversation", "Queue for the next round"), "Ctrl+Shift+Return"),
        binding(composer, qsTranslate("ChatComposer", "Copy latest reply"), "Ctrl+Shift+C"),
        binding(composer, qsTranslate("ModelSettings", "Reasoning effort"), physical + "Shift+M"),
        binding(composer, qsTranslate("Main", "Rename conversation"), "Ctrl+Alt+R"),
        binding(composer, qsTranslate("ChatTranscript", "Reply outline"), "Ctrl+Shift+J"),
        binding(emptyComposer, qsTranslate("PromptHistory", "Search prompts in this chat"), "Up"),
        binding(emptyComposer, qsTranslate("ChatComposer", "Restore last prompt"), "Ctrl+Up"),
        binding(emptyComposer, qsTr("Scroll up half a page"), "PgUp"),
        binding(emptyComposer, qsTr("Scroll down half a page"), "PgDown"),
        binding(emptyComposer, qsTr("Start of chat"), "Home"),
        binding(emptyComposer, qsTr("End of chat"), "End"),
        binding(reading, qsTranslate("ChatFindBar", "Find in chat"), "Ctrl+F"),
        binding(reading, qsTranslate("ChatFindBar", "Next match"), "Ctrl+G"),
        binding(reading, qsTranslate("ChatFindBar", "Previous match"), "Ctrl+Shift+G"),
        binding(reading, qsTr("Larger text"), "Ctrl++"),
        binding(reading, qsTr("Smaller text"), "Ctrl+-"),
        binding(reading, qsTr("Reset text size"), "Ctrl+0"),
        binding(files, qsTranslate("Main", "Search listed files"), "Ctrl+P"),
        binding(files, qsTr("Toggle file tree"), "Ctrl+Shift+E"),
        binding(files, qsTranslate("EditorWorkspace", "Source control"), "Ctrl+Shift+G"),
        binding(files, qsTranslate("ChatFindBar", "Find in file"), "Ctrl+F"),
        binding(files, qsTranslate("SourceBar", "Go to line"), "Ctrl+L", physical + "G"),
        binding(files, qsTranslate("SourceBar", "Word wrap"), "Alt+Z"),
        binding(files, qsTranslate("SourceBar", "Copy file location"), "Ctrl+Shift+C"),
        binding(main, qsTranslate("Main", "Search projects and conversations"), "Ctrl+K"),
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
    readonly property string needle: query.text.trim().toLowerCase()
    readonly property string chord: {
        // Match both the physical keycap and Qt's portable Return spelling.
        let key = needle.replace(/\s/g, "").replace("enter", "return").replace("↩", "↵")
        if (Qt.platform.os === "osx")
            key = key.replace(/^(?:cmd|command)\+/, "ctrl+")
        return key
    }
    function keyMatches(row, index, exact) {
        if (!chord || !row.keys[index]) return false
        const portable = (index ? row.alternate : row.sequence).toLowerCase()
        const nativeKey = row.keys[index].toLowerCase()
        return exact ? portable === chord || nativeKey === chord
                     : portable.includes(chord) || nativeKey.includes(chord)
    }
    // Keep both meanings of the same chord, but not longer chords:
    // ⌘↵ also occurs inside ⇧⌘↵ and Ctrl+S is a prefix of Ctrl+Shift.
    readonly property var exactKeys: chord
        ? bindings.filter(row => keyMatches(row, 0, true) || keyMatches(row, 1, true)) : []
    readonly property var matches: {
        if (!needle) return bindings
        if (exactKeys.length) return exactKeys
        return bindings.filter(row => row.label.toLowerCase().includes(needle)
            || row.group.toLowerCase().includes(needle)
            || keyMatches(row, 0, false) || keyMatches(row, 1, false))
    }
    component Keycap: Label {
        id: cap
        required property bool matched
        Layout.minimumWidth: Theme.navigationHeight
        Layout.fillHeight: true
        Layout.alignment: Qt.AlignRight
        verticalAlignment: Text.AlignVCenter
        textFormat: Text.PlainText
        font.pointSize: Theme.smallPointSize
        color: matched ? Theme.filterMatch : Theme.text
        wrapMode: Text.Wrap
        horizontalAlignment: Text.AlignHCenter
        leftPadding: Theme.spaceSmall
        rightPadding: Theme.spaceSmall
        padding: 2
        background: Rectangle {
            radius: Theme.checkRadius
            color: Theme.highContrast ? Theme.content
                 : cap.matched ? Theme.tint(Theme.activityInk, 0.14) : Theme.hover
            border.width: !Theme.highContrast ? 0 : cap.matched ? 2 : 1
            border.color: cap.matched ? Theme.filterMatch : Theme.softLine
        }
    }
    header: SheetBar {
        glyph: "keyboard"
        text: qsTr("Keyboard shortcuts")
        closeName: "closeShortcutGuide"
        onDismissed: guide.close()
    }
    contentItem: ColumnLayout {
        spacing: Theme.spaceSmall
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
                width: rows.width - rows.bar.width
                transform: rows.rowInset
                RowLayout {
                    width: row.width
                    spacing: Theme.spaceSmall
                    visible: row.index === 0 || rows.model[row.index - 1]?.group !== row.modelData.group
                    Icon {
                        Layout.topMargin: row.index > 0 ? Theme.spaceMedium : Theme.spaceSmall
                        Layout.bottomMargin: Theme.spaceTiny
                        Layout.leftMargin: Theme.spaceSmall
                        name: guide.groupIcon(row.modelData.group)
                        layer.enabled: Theme.clipsGlyph(this, rows)
                        color: Theme.highContrast ? Theme.text
                             : name === "git" ? Theme.resultInk
                             : name === "code" ? Theme.activityInk : Theme.workspaceInk(name)
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        topPadding: row.index > 0 ? Theme.spaceMedium : Theme.spaceSmall
                        bottomPadding: Theme.spaceTiny
                        Layout.rightMargin: Theme.spaceSmall
                        text: row.modelData.group
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        font.pointSize: Theme.smallPointSize
                        font.weight: Font.DemiBold
                        color: Theme.secondary
                    }
                }
                Control {
                    id: line
                    objectName: "shortcut:" + row.modelData.sequence
                    width: row.width
                    height: Math.max(Theme.navigationHeight, implicitContentHeight + 2 * verticalPadding)
                    horizontalPadding: Theme.spaceSmall
                    verticalPadding: 2
                    hoverEnabled: true
                    // A reading aid across the gap, not a clickable command.
                    background: Rectangle {
                        objectName: "shortcutTrack"
                        color: Theme.highContrast ? "transparent" : Theme.hover
                        radius: Theme.iconFaceRadius
                        border.width: Theme.highContrast ? 1 : 0
                        border.color: Theme.toolHoverBorder
                        opacity: line.hovered && !rows.scrolling ? 1 : 0
                        Behavior on opacity {
                            enabled: Theme.motionAllowed && !rows.scrolling
                            NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
                        }
                    }
                    contentItem: RowLayout {
                        spacing: Theme.spaceMedium
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            textFormat: Text.PlainText
                            text: row.modelData.label
                            color: Theme.text
                            wrapMode: Text.Wrap
                        }
                        // Keep each binding together. Stack alternatives before
                        // wrapping a chord, e.g. a long localized Shift+Alt+Up.
                        GridLayout {
                            id: caps
                            Layout.fillWidth: false
                            Layout.fillHeight: false
                            Layout.maximumWidth: line.availableWidth * 0.58
                            columns: other.visible && first.implicitWidth + other.implicitWidth
                                     + slash.implicitWidth + 2 * columnSpacing > Layout.maximumWidth ? 1 : 3
                            columnSpacing: Theme.spaceTiny
                            rowSpacing: Theme.spaceTiny
                            Keycap {
                                id: first
                                objectName: "shortcutPrimary"
                                text: row.modelData.keys[0]
                                matched: guide.keyMatches(row.modelData, 0, guide.exactKeys.length > 0)
                            }
                            Label {
                                id: slash
                                visible: other.visible && caps.columns > 1
                                textFormat: Text.PlainText
                                text: "/"
                                color: Theme.secondary
                            }
                            Keycap {
                                id: other
                                objectName: "shortcutAlternate"
                                text: row.modelData.keys[1] ?? ""
                                matched: guide.keyMatches(row.modelData, 1, guide.exactKeys.length > 0)
                                visible: text.length > 0
                            }
                        }
                    }
                }
            }
        }
    }
}
