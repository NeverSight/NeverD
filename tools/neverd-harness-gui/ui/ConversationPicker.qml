import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Search a snapshot: incoming titles or progress cannot replace the row
// under the pointer or change the identity selected by Enter or F2.
SearchPicker {
    id: picker
    required property var backend
    property var chats: []
    readonly property alias pinSequence: pinShortcut.sequence
    property string scope: "all"
    readonly property bool searching: opened && input.activeFocus && !input.inputMethodComposing
    readonly property bool hasTarget: searching && results.currentIndex >= 0
    signal renameRequested(var entry)
    filterName: "chatSwitchQuery"
    listName: "chatSwitchRows"
    placeholder: qsTranslate("Main", "Search projects and conversations")
    emptyMessage: qsTranslate("Main", "No matching conversations")
    titleRole: "title"
    detailRole: "project"
    function browse(entries, initialQuery = "", initialScope = "all") {
        // Group pins across projects once. Don't move a row under the pointer
        // when pinning it or while a different chat changes status.
        scope = initialScope
        chats = entries.filter(chat => chat.pinned).concat(entries.filter(chat => !chat.pinned))
        showWithQuery(initialQuery)
    }
    function togglePin(index) {
        const entry = matches[index]
        const selected = matches[results.currentIndex]
        const offset = results.contentY - results.originY
        if (!entry || !backend.setSessionPinned(entry.projectId, entry.sessionId, !entry.pinned)) return
        const updated = Object.assign({}, entry, {pinned: !entry.pinned})
        chats = chats.map(chat => chat === entry ? updated : chat)
        // If a pinned result just disappeared, require an explicit new
        // choice instead of letting Enter open the next conversation.
        results.currentIndex = matches.indexOf(selected === entry ? updated : selected)
        // A pointer can pin a result far from the keyboard highlight.
        // Replacing the snapshot must not jump back to that highlight.
        results.contentY = results.originY + Math.min(offset, Math.max(0, results.contentHeight - results.height))
    }
    // Keep the filter strip in place when the first pin is added or the
    // last one is removed. Searching changes counts, not the controls.
    readonly property var found: {
        if (!query) return chats
        const terms = query.split(/\s+/)
        return chats.filter(chat => {
            const text = (chat.project + " " + chat.title).toLowerCase()
            return terms.every(term => text.includes(term))
        })
    }
    readonly property var scopes: [
        {id: "all", label: qsTr("All"), icon: "comment"},
        {id: "pinned", label: qsTr("Pinned"), icon: "pin"},
        {id: "drafts", label: qsTr("Drafts"), icon: "edit"},
        {id: "running", label: qsTr("Running"), icon: "sync"},
        {id: "waiting", label: qsTr("Needs approval"), icon: "clock"}
    ].filter(item => item.id === "all" || (item.id === "pinned" ? chats.length > 1
                                    : chats.some(chat => belongs(chat, item.id))))
    function belongs(chat, id) {
        return id === "pinned" ? chat.pinned : id === "drafts" ? chat.hasDraft : chat.status === id
    }
    function inScope(id) {
        if (id === "all") return found
        return found.filter(chat => belongs(chat, id))
    }
    function stepScope(delta) {
        const i = scopes.findIndex(item => item.id === scope)
        scope = scopes[(i + delta + scopes.length) % scopes.length].id
    }
    Shortcut {
        id: pinShortcut
        sequence: "Ctrl+Alt+P"
        autoRepeat: false
        enabled: picker.hasTarget
        onActivated: picker.togglePin(picker.results.currentIndex)
    }
    Shortcut {
        sequence: "Tab"
        enabled: picker.searching && picker.scopes.length > 1
        onActivated: picker.stepScope(1)
    }
    Shortcut {
        sequence: "Shift+Tab"
        enabled: picker.searching && picker.scopes.length > 1
        onActivated: picker.stepScope(-1)
    }
    filters: scopes.length > 1 ? scopeBar : null
    Component {
        id: scopeBar
        RowLayout {
            id: strip
            spacing: Theme.spaceTiny
            readonly property bool compact: picker.scopes.reduce((width, item) =>
                width + Theme.baseMetrics.advanceWidth(item.label + "  " + picker.chats.length) + 22, 0) > picker.availableWidth
            Repeater {
                model: picker.scopes
                delegate: ActionButton {
                    required property var modelData
                    readonly property int count: picker.inScope(modelData.id).length
                    objectName: "chatFilter:" + modelData.id
                    implicitHeight: Theme.navigationHeight
                    font.pointSize: Theme.smallPointSize
                    quiet: true
                    focusPolicy: Qt.NoFocus
                    glyph: strip.compact ? modelData.icon : ""
                    text: (strip.compact ? "" : modelData.label + "  ") + count
                    hint: modelData.label + " · " + count + " · Tab"
                    checked: picker.scope === modelData.id
                    Accessible.selected: checked
                    onClicked: picker.scope = modelData.id
                }
            }
            Item { Layout.fillWidth: true }
        }
    }
    matches: inScope(scope)
    checkedIndex: matches.findIndex(chat => chat.projectId === backend.activeId
                                           && chat.sessionId === backend.activeProject.sessionId)
    onClosed: chats = []
    function edit(entry) {
        close()
        renameRequested(entry)
    }
    Shortcut {
        sequence: "F2"
        autoRepeat: false
        enabled: picker.hasTarget
        onActivated: picker.edit(picker.matches[picker.results.currentIndex])
    }

    // Two lines give the title the full column even in a narrow window.
    // The check marks the open chat, not the row the arrows are browsing.
    results.rowHeight: 2 * Math.ceil(Theme.baseMetrics.height) + 12
    maximumRows: Math.min(6, Math.max(1, Math.floor(((Overlay.overlay?.height || 0)
                 - parent.height - Theme.controlHeight - 2 * margins - 2 * padding
                 - (filters ? Theme.navigationHeight + Theme.spaceTiny : 0)
                 - 2 * Theme.spaceMedium) / results.rowHeight)))
    results.delegate: ItemDelegate {
        id: row
        required property var modelData
        required property int index
        readonly property bool current: index === picker.checkedIndex
        readonly property bool hot: hovered || pencil.hovered || pinButton.hovered
        readonly property string overflow: label.truncated
            ? (detail.truncated ? label.text + "\n" + detail.text : label.text)
            : detail.truncated ? detail.text : ""
        // Software Shapes can paint through an empty clip. Keep the slots
        // but cull offscreen icons together: changing layers on delegates
        // awaiting deletion can outlive the popup window.
        readonly property bool showIcons: {
            if (GraphicsInfo.api !== GraphicsInfo.Software) return true
            const center = y + height / 2 - picker.results.contentY
            return center > -Theme.iconSize / 2 && center < picker.results.height + Theme.iconSize / 2
        }
        readonly property string status: modelData.status === "waiting" ? qsTr("Needs approval")
                                         : modelData.status === "running" ? qsTr("Running") : ""
        width: picker.results.width
        height: picker.results.rowHeight
        // The row already includes room around both lines. Basic's default
        // delegate padding would push CJK subtitles through the bottom edge.
        verticalPadding: 0
        leftPadding: mirrored && picker.results.count > picker.maximumRows ? Theme.spaceMedium : Theme.spaceSmall
        rightPadding: !mirrored && picker.results.count > picker.maximumRows ? Theme.spaceMedium : Theme.spaceSmall
        text: modelData.title
        highlighted: ListView.isCurrentItem
        Accessible.selected: current
        Accessible.description: detail.text + (modelData.pinned ? " · " + qsTr("Pinned") : "")
        onClicked: picker.choose(index)
        background: Rectangle {
            radius: Theme.toolRadius
            color: row.hot && !row.highlighted ? Theme.hover : "transparent"
            border.width: Theme.highContrast && (row.highlighted || row.hot) ? 1 : 0
            border.color: row.highlighted ? Theme.menuSelectionBorder : Theme.toolHoverBorder
        }
        contentItem: RowLayout {
            spacing: Theme.spaceSmall
            Icon {
                opacity: row.showIcons ? 1 : 0
                name: row.current ? "check" : row.modelData.hasDraft ? "edit" : "comment"
                color: row.highlighted && Theme.highContrast ? Theme.menuSelectionText
                     : row.current ? Theme.activityInk : row.modelData.hasDraft ? Theme.draftInk : Theme.chatRowInk
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 1
                Text {
                    id: label
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: row.text
                    font.weight: row.current ? Font.Medium : Font.Normal
                    elide: Text.ElideMiddle
                    horizontalAlignment: Text.AlignLeft
                    color: row.highlighted ? Theme.menuSelectionText : Theme.menuText
                }
                Text {
                    id: detail
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: row.modelData.project + (row.modelData.qualifier || "")
                          + (row.modelData.hasDraft ? "  ·  " + qsTr("Draft") : "") + (row.status ? "  ·  " + row.status : "")
                    elide: Text.ElideMiddle
                    horizontalAlignment: Text.AlignLeft
                    font.pointSize: Theme.smallPointSize
                    color: row.highlighted && Theme.highContrast ? Theme.menuSelectionText : Theme.secondary
                }
            }
            Text {
                visible: !!text && row.availableWidth > Theme.baseMetrics.height * 17
                Layout.maximumWidth: row.availableWidth * 0.28
                textFormat: Text.PlainText
                text: {
                    if (!row.modelData.lastMessageAt) return ""
                    const date = new Date(row.modelData.lastMessageAt)
                    if (isNaN(date.getTime())) return ""
                    return date.toDateString() === new Date().toDateString()
                        ? date.toLocaleTimeString(Qt.locale(), Locale.ShortFormat)
                        : date.toLocaleDateString(Qt.locale(), Locale.ShortFormat)
                }
                elide: Text.ElideRight
                font.pointSize: Theme.smallPointSize
                color: detail.color
            }
            ActionButton {
                id: pinButton
                objectName: "pinChatRow"
                implicitWidth: Theme.navigationHeight
                implicitHeight: Theme.navigationHeight
                glyph: "pin"
                glyphColor: Theme.activityInk
                checked: !!row.modelData.pinned
                opacity: row.showIcons && (checked || row.hot || row.highlighted) ? 1 : 0
                hint: (checked ? qsTranslate("Main", "Unpin conversation") : qsTranslate("Main", "Pin conversation"))
                      + " · " + pinShortcut.nativeText
                focusPolicy: Qt.NoFocus
                onClicked: picker.togglePin(row.index)
            }
            ActionButton {
                id: pencil
                implicitWidth: Theme.navigationHeight
                implicitHeight: Theme.navigationHeight
                objectName: "editChatName"
                glyph: "edit"
                glyphColor: Theme.chrome("IconEdit")
                hint: qsTranslate("Main", "Rename conversation") + " · F2"
                opacity: row.showIcons && (row.hot || row.highlighted) ? 1 : 0
                focusPolicy: Qt.NoFocus
                onClicked: picker.edit(row.modelData)
            }
        }
        ThemedToolTip {
            visible: row.hovered && !pencil.hovered && !pinButton.hovered && !picker.results.scrolling
                     && row.overflow !== "" && !(row.highlighted && picker.showingPreview)
            text: label.text + "\n" + detail.text
        }
    }
}
