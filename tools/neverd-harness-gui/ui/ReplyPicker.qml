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
    readonly property int visibleRows: {
        if (!parent || !parts.length) return 0
        const top = parent.parent?.mapToItem(null, parent.x, parent.y).y ?? parent.y
        const room = top - 2 * margins - chromeHeight
        return Math.max(1, Math.min(6, parts.length, Math.floor(room / Theme.rowHeight)))
    }
    height: chromeHeight + visibleRows * Theme.rowHeight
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
        spacing: Theme.spaceTiny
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
            Keys.onPressed: event => {
                if ((event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier) return
                if (navigate(event.key)) event.accepted = true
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
                readonly property color ink: highlighted ? Theme.rowSelectedText : Theme.menuText
                readonly property color secondary: highlighted && Theme.highContrast ? ink : Theme.secondary
                readonly property string title: modelData.kind === "copy" ? qsTr("Full reply")
                    : modelData.kind === "quote" ? qsTr("Quote") : modelData.language || qsTr("Code")
                Accessible.selected: highlighted
                Accessible.name: title + " · " + modelData.text
                onClicked: picker.choose(modelData)
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: row.highlighted ? Theme.pickerRow : row.down ? Theme.pressed
                         : row.hovered ? Theme.chip : "transparent"
                    border.width: Theme.highContrast && (row.highlighted || row.hovered) ? 1 : 0
                    border.color: row.highlighted ? Theme.focusBorder : Theme.toolHoverBorder
                }
                contentItem: RowLayout {
                    spacing: Theme.spaceSmall
                    Icon { name: row.modelData.kind; color: row.secondary }
                    Label {
                        Layout.preferredWidth: Math.min(100, rows.width / 4)
                        textFormat: Text.PlainText
                        text: row.title
                        elide: Text.ElideRight
                        color: row.ink
                    }
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        textFormat: Text.PlainText
                        text: row.modelData.text.trim().slice(0, 180).replace(/\s+/g, " ")
                        elide: Text.ElideRight
                        color: row.secondary
                        font.pointSize: Theme.smallPointSize
                    }
                    Icon { name: "enter"; color: row.secondary; opacity: row.highlighted ? 1 : 0 }
                }
            }
        }
    }
}
