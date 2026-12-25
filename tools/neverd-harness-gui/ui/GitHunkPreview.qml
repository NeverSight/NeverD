pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A read-only peek at one reviewed hunk, never another Git request. The
// normal diff tab remains the only place to stage or unstage a block.
Popup {
    id: peek
    required property ProjectGit review
    property int row: 0
    property rect anchor
    readonly property int index: review?.hunkAt(row) ?? 0
    readonly property int headerRow: review?.nextHunk(row + 1, true) ?? 0
    readonly property bool multiple: review?.hunkCount > 1
    readonly property var paletteRoles: Theme.replySyntax
    signal dismiss()
    signal navigate(int row)
    signal expand(int row)
    focus: true
    padding: Theme.spaceTiny
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    background: Surface { glass: true; radius: Theme.controlRadius }
    x: Theme.spaceSmall
    width: Math.max(0, parent.width - 2 * x)
    readonly property real below: parent.height - anchor.y - anchor.height
    readonly property real above: anchor.y
    readonly property int lineHeight: Math.ceil(metrics.height)
    readonly property real chrome: tools.height + 2 * padding + 1 + 2 * Theme.spaceSmall
    readonly property real desired: chrome + Math.min(code.implicitHeight, 11 * lineHeight)
    readonly property bool after: desired <= below || below >= above
    readonly property real room: Math.max(0, below, above)
    height: Math.min(desired, room, chrome + Math.floor(Math.max(0, room - chrome) / lineHeight) * lineHeight)
    y: after ? parent.height - below : above - height

    function present(change) {
        row = change
        // Leave the raw header in the full diff. Keep all signs, indentation,
        // context and missing-newline markers in the selectable text.
        const patch = review.displayPatch(index)
        code.text = patch.slice(patch.indexOf("\n") + 1, patch.endsWith("\n") ? -1 : patch.length)
        if (!visible) open()
        code.forceActiveFocus(Qt.ShortcutFocusReason)
        view.scrollToStart()
        // An editor marker can be hundreds of lines into a large change.
        // In the peek the first line after the @@ header is line one.
        const hit = row === headerRow ? review.changeAt(review.workingLine(row)).x : row
        code.cursorPosition = Math.max(0, source.lineStart(hit - headerRow))
        Qt.callLater(code.reveal)
    }
    function step(backward) {
        navigate(review.nextHunk(headerRow, backward))
    }
    FontMetrics { id: metrics; font: code.font }
    onPaletteRolesChanged: source.style("diff", paletteRoles)
    Shortcut {
        enabled: peek.opened && peek.multiple
        sequence: "Alt+F5"
        onActivated: peek.step(false)
    }
    Shortcut {
        enabled: peek.opened && peek.multiple
        sequence: "Shift+Alt+F5"
        onActivated: peek.step(true)
    }
    contentItem: ColumnLayout {
        spacing: 0
        RowLayout {
            id: tools
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spaceSmall
            spacing: Theme.spaceTiny
            Icon { name: "diff"; color: Theme.secondary }
            Label {
                objectName: "gitPeekTitle"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                text: qsTranslate("GitPanel", "Changes")
                      + (peek.multiple ? "  " + peek.index + " / " + peek.review.hunkCount : "")
                textFormat: Text.PlainText
                font.pointSize: Theme.smallPointSize
                color: Theme.secondary
                elide: Text.ElideLeft
            }
            ActionButton {
                objectName: "gitPeekPrevious"
                visible: peek.multiple
                glyph: "parent_dir"
                hint: qsTranslate("CodeEditor", "Previous change") + " · Shift+Alt+F5"
                onClicked: peek.step(true)
            }
            ActionButton {
                objectName: "gitPeekNext"
                visible: peek.multiple
                glyph: "latest"
                hint: qsTranslate("CodeEditor", "Next change") + " · Alt+F5"
                onClicked: peek.step(false)
            }
            ActionButton {
                objectName: "gitPeekOpen"
                glyph: "float"
                hint: qsTr("Open full diff")
                onClicked: peek.expand(peek.row)
            }
            ActionButton {
                objectName: "gitPeekClose"
                glyph: "close_small"
                hint: qsTranslate("CodeEditor", "Close")
                onClicked: peek.dismiss()
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        ScrollPane {
            id: view
            Layout.topMargin: Theme.spaceSmall
            Layout.bottomMargin: Theme.spaceSmall
            implicitHeight: 0
            implicitWidth: 0
            Layout.fillHeight: true
            Layout.fillWidth: true
            LayoutMirroring.enabled: false
            LayoutMirroring.childrenInherit: true
            contentWidth: availableWidth
            TextArea {
                id: code
                objectName: "gitPeekText"
                readonly property int digits: Math.ceil(metrics.advanceWidth(
                    String(Math.max(99, peek.review?.lastLine ?? 0))))
                padding: 0
                leftPadding: digits + 3 * Theme.spaceSmall
                textFormat: TextEdit.PlainText
                horizontalAlignment: TextEdit.AlignLeft
                font.family: "JetBrains Mono NL"
                font.pointSize: Theme.codePointSize
                font.hintingPreference: Theme.baseFont.hintingPreference
                wrapMode: TextEdit.WrapAnywhere
                readOnly: true
                selectByMouse: true
                persistentSelection: true
                color: Theme.prose
                selectionColor: Theme.passageSelection
                selectedTextColor: Theme.passageSelectionText
                background: null
                Accessible.name: qsTranslate("GitPanel", "Changes")
                ContextMenu.menu: EditMenu { editor: code }
                Keys.onEscapePressed: peek.dismiss()
                Keys.onReturnPressed: peek.expand(peek.row)
                Keys.onEnterPressed: peek.expand(peek.row)
                ProjectDocument { id: source }

                // The margin and the tints aren't part of the selectable patch.
                property var rows: []
                readonly property Flickable pane: view.contentItem as Flickable
                function updateRows() {
                    const first = Math.max(0, positionAt(leftPadding, pane.contentY))
                    const last = positionAt(leftPadding, pane.contentY + pane.height)
                    rows = source.visibleLines(first, last < 0 ? length : last)
                }
                function reveal() {
                    const y = cursorRectangle.y - Math.floor(pane.height / (3 * peek.lineHeight)) * peek.lineHeight
                    pane.contentY = Math.max(0, Math.min(y, pane.contentHeight - pane.height))
                    updateRows()
                }
                Connections {
                    target: code.pane
                    function onContentYChanged() { Qt.callLater(code.updateRows) }
                    function onHeightChanged() { Qt.callLater(code.updateRows) }
                }
                onWidthChanged: Qt.callLater(updateRows)
                Repeater {
                    model: code.rows.length
                    delegate: Text {
                        required property int index
                        readonly property var entry: code.rows[index]
                        readonly property point pair: peek.review && entry
                            ? peek.review.lineNumbers(peek.headerRow + entry.number) : Qt.point(0, 0)
                        readonly property rect rect: code.positionToRectangle(entry?.position ?? 0)
                        x: Theme.spaceSmall
                        y: rect.y
                        width: code.digits
                        height: rect.height
                        font: code.font
                        textFormat: Text.PlainText
                        text: pair.y || pair.x || ""
                        color: Theme.lineNumber
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                        Rectangle {
                            visible: !Theme.highContrast && (parent.pair.x === 0) !== (parent.pair.y === 0)
                            z: -1
                            x: -parent.x
                            width: code.width
                            height: visible ? code.positionToRectangle(parent.entry.end).y - parent.y + parent.height : 0
                            color: Theme.tint(parent.pair.y ? Theme.replySyntax.added : Theme.replySyntax.removed,
                                              Theme.light ? 0.075 : 0.085)
                        }
                    }
                }
                Component.onCompleted: {
                    source.attach(textDocument)
                    source.style("diff", peek.paletteRoles)
                }
            }
        }
    }
}
