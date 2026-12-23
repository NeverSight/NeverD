import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Freeze the choices until dismissal. A new stream must not change what
// Enter copies while the user is reading a code or quotation preview.
Popup {
    id: picker
    objectName: "replyPicker"
    required property var editor
    parent: editor.commandAnchor
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    margins: Theme.spaceSmall
    padding: Theme.spaceSmall
    width: Math.min(520, parent?.width ?? 0)
    x: editor.LayoutMirroring.enabled && parent ? parent.width - width : 0
    y: -height - Theme.spaceSmall
    property var parts: []
    property string ordinal: ""
    readonly property int chromeHeight: 2 * padding + header.implicitHeight + 2 * Theme.spaceTiny + 1
    readonly property real room: (parent?.parent?.mapToItem(null, parent.x, parent.y).y ?? parent?.y ?? 0)
                                 - 2 * margins - chromeHeight
    readonly property int visibleRows: Math.min(6, parts.length, Math.max(1, Math.floor(room / Theme.rowHeight)))
    readonly property int spare: Math.floor(room - visibleRows * Theme.rowHeight) - 2 * Theme.spaceTiny - 1
    height: chromeHeight + visibleRows * Theme.rowHeight
            + (peek.visible ? peek.implicitHeight + 2 * Theme.spaceTiny + 1 : 0)
    function show(choices, number) {
        ordinal = number
        parts = choices
        open()
    }
    function choose(part) {
        const text = part.text
        close()
        editor.forceActiveFocus()
        editor.copyText(text)
    }
    onOpened: {
        rows.currentIndex = 0
        rows.positionViewAtBeginning()
        rows.forceActiveFocus()
    }
    onClosed: parts = []
    background: Rectangle {
        radius: Theme.radius
        color: Theme.pickerPaper
        border.color: Theme.pickerEdge
    }
    contentItem: ColumnLayout {
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: Theme.spaceTiny
        // Like prompt history, grow upwards. The list under the pointer
        // does not move, and the preview is never the clipboard source.
        Label {
            id: peek
            objectName: "replyCodePreview"
            visible: maximumLineCount >= 2 && text.length > 0
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceSmall
            LayoutMirroring.enabled: false
            horizontalAlignment: Text.AlignLeft
            textFormat: Text.PlainText
            font.family: "JetBrains Mono NL"
            font.pointSize: Theme.smallPointSize
            lineHeightMode: Text.FixedHeight
            lineHeight: Math.ceil(Theme.baseMetrics.height * 1.25)
            maximumLineCount: Math.max(1, Math.min(3, Math.floor(picker.spare / lineHeight)))
            text: rows.currentItem?.needsPreview ? rows.currentItem.modelData.text.slice(0, 512) : ""
            wrapMode: Text.Wrap
            elide: Text.ElideRight
            color: Theme.menuText
        }
        Rectangle { visible: peek.visible; Layout.fillWidth: true; implicitHeight: 1; color: Theme.softLine }
        RowLayout {
            id: header
            spacing: Theme.spaceSmall
            Layout.leftMargin: Theme.spaceSmall
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: picker.ordinal === "1" ? qsTranslate("ChatComposer", "Copy latest reply") : qsTr("Copy reply · %1 back").arg(picker.ordinal)
                color: Theme.menuText
                elide: Text.ElideRight
            }
            Label {
                textFormat: Text.PlainText
                text: (rows.currentIndex + 1) + " / " + rows.count
                font.pointSize: Theme.smallPointSize
                color: Theme.quiet
            }
            ActionButton {
                glyph: "close_small"
                hint: qsTranslate("WindowControl", "Close")
                onClicked: picker.close()
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.softLine }
        PickerList {
            id: rows
            objectName: "replyChoices"
            Layout.fillWidth: true
            Layout.fillHeight: true
            model: picker.parts
            // Move only the paper on a single, adjacent key step. The
            // current row, Enter and the clipboard always change immediately.
            property bool step: false
            highlightFollowsCurrentItem: false
            highlight: Rectangle {
                id: selection
                width: rows.currentItem?.width ?? 0
                height: rows.rowHeight
                y: rows.currentItem?.y ?? 0
                radius: Theme.toolRadius
                color: Theme.pickerRow
                Behavior on y {
                    id: slide
                    enabled: picker.opened && rows.step && !Theme.highContrast
                             && Application.styleHints.accessibility.motionPreference !== Qt.MotionPreference.ReducedMotion
                             && Math.abs(slide.targetValue - selection.y) <= rows.rowHeight
                    NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
                }
            }
            Keys.onPressed: event => {
                if ((event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier) return
                step = !event.isAutoRepeat && !scrolling && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)
                if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                    stopWheel()
                    currentIndex = event.key === Qt.Key_Home ? 0 : count - 1
                    positionViewAtIndex(currentIndex, ListView.Contain)
                    event.accepted = true
                } else if (navigate(event.key)) event.accepted = true
                else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    event.accepted = true
                    if (!event.isAutoRepeat && currentIndex >= 0) picker.choose(picker.parts[currentIndex])
                }
            }
            delegate: ItemDelegate {
                id: row
                required property var modelData
                width: rows.width - (rows.contentHeight > rows.height ? Theme.spaceSmall : 0)
                height: Theme.rowHeight
                padding: 0
                horizontalPadding: Theme.spaceSmall
                focusPolicy: Qt.NoFocus
                hoverEnabled: true
                highlighted: ListView.isCurrentItem
                readonly property color ink: highlighted ? Theme.pickerTitle : Theme.menuText
                readonly property color secondary: highlighted && Theme.highContrast ? ink : Theme.secondary
                readonly property string title: modelData.kind === "copy" ? qsTr("Full reply")
                    : modelData.kind === "quote" ? qsTr("Quote") : modelData.language || qsTr("Code")
                readonly property bool needsPreview: modelData.kind === "code"
                    && (sample.truncated || modelData.text.includes("\n"))
                Accessible.selected: highlighted
                Accessible.name: title + " · " + modelData.text
                onClicked: picker.choose(modelData)
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: row.highlighted ? "transparent" : row.down ? Theme.pressed
                         : row.hovered ? Theme.chip : "transparent"
                    border.width: Theme.highContrast && (row.highlighted || row.hovered) ? 1 : 0
                    border.color: row.highlighted ? Theme.focusBorder : Theme.toolHoverBorder
                }
                contentItem: RowLayout {
                    spacing: Theme.spaceSmall
                    Icon {
                        objectName: "replyMark:" + row.modelData.kind
                        name: row.modelData.kind === "code" ? Theme.codeGlyph(row.modelData.language) : row.modelData.kind
                        color: Theme.highContrast ? row.ink
                             : name === "quote" ? Theme.activityInk : row.secondary
                        layer.enabled: Theme.clipsGlyph(this, rows)
                    }
                    Label {
                        objectName: "replyTitle"
                        Layout.preferredWidth: Math.min(100, rows.width / 4)
                        Layout.minimumWidth: 0
                        horizontalAlignment: Text.AlignLeft
                        textFormat: Text.PlainText
                        text: row.title
                        elide: Text.ElideRight
                        color: row.ink
                    }
                    Label {
                        id: sample
                        objectName: "replyPreview"
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.PlainText
                        text: row.modelData.text.trim().slice(0, 180).replace(/\s+/g, " ")
                        elide: Text.ElideRight
                        color: row.secondary
                        font.pointSize: Theme.smallPointSize
                    }
                    Icon {
                        objectName: "replyEnter"
                        name: "enter"
                        implicitWidth: Theme.iconSize - 2
                        implicitHeight: implicitWidth
                        color: row.secondary
                        opacity: row.highlighted ? 1 : 0
                        layer.enabled: Theme.clipsGlyph(this, rows)
                    }
                }
            }
        }
    }
}
