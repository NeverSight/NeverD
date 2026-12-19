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
    signal renameRequested(var entry)
    filterName: "chatSwitchQuery"
    listName: "chatSwitchRows"
    placeholder: qsTranslate("Main", "Search projects and conversations")
    emptyMessage: qsTranslate("Main", "No matching conversations")
    titleRole: "title"
    detailRole: "project"
    function browse(entries, initialQuery = "") {
        chats = entries
        showWithQuery(initialQuery)
    }
    matches: {
        if (!query) return chats
        const terms = query.split(/\s+/)
        return chats.filter(chat => {
            const text = (chat.project + " " + chat.title).toLowerCase()
            return terms.every(term => text.includes(term))
        })
    }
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
        enabled: picker.opened && picker.input.activeFocus && !picker.input.inputMethodComposing
                 && picker.results.currentIndex >= 0
        onActivated: picker.edit(picker.matches[picker.results.currentIndex])
    }

    // Two lines give the title the full column even in a narrow window.
    // The check marks the open chat, not the row the arrows are browsing.
    results.rowHeight: 2 * Math.ceil(Theme.baseMetrics.height) + 12
    maximumRows: Math.min(6, Math.max(1, Math.floor(((Overlay.overlay?.height || 0)
                 - parent.height - Theme.controlHeight - 2 * margins - 2 * padding
                 - 2 * Theme.spaceMedium) / results.rowHeight)))
    results.delegate: ItemDelegate {
        id: row
        required property var modelData
        required property int index
        readonly property bool current: index === picker.checkedIndex
        readonly property bool hot: hovered || pencil.hovered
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
        Accessible.description: detail.text
        onClicked: picker.choose(index)
        background: Rectangle {
            radius: Theme.toolRadius
            color: row.highlighted ? Theme.menuSelection : row.hot ? Theme.hover : "transparent"
            border.width: Theme.highContrast && (row.highlighted || row.hot) ? 1 : 0
            border.color: row.highlighted ? Theme.menuSelectionBorder : Theme.toolHoverBorder
        }
        contentItem: RowLayout {
            spacing: Theme.spaceSmall
            Icon {
                name: row.current ? "check" : "comment"
                color: row.current ? label.color : detail.color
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
                id: pencil
                objectName: "editChatName"
                glyph: "edit"
                hint: qsTranslate("Main", "Rename conversation") + " · F2"
                opacity: row.hot || row.highlighted ? 1 : 0
                focusPolicy: Qt.NoFocus
                onClicked: picker.edit(row.modelData)
            }
        }
        ThemedToolTip {
            visible: row.hovered && !pencil.hovered && !picker.results.scrolling && (label.truncated || detail.truncated)
            text: label.text + "\n" + detail.text
        }
    }
}
