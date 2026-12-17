import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Reserve the rest of the pane for the transcript and the draft, even
// when many excerpts wrap onto separate rows in a narrow side chat.
Flickable {
    id: chips
    property var references: []
    signal removeRequested(int index)
    readonly property int rowHeight: Theme.navigationHeight
    visible: references.length > 0
    implicitHeight: Math.min(contentHeight, 2 * rowHeight + strip.spacing)
    contentWidth: width
    contentHeight: strip.implicitHeight
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    ScrollBar.vertical: ThemedScrollBar {}
    function reveal(chip) {
        if (chip.y < contentY) contentY = chip.y
        else if (chip.y + chip.height > contentY + height) contentY = chip.y + chip.height - height
    }
    Flow {
        id: strip
        width: Math.max(0, chips.width - 12)
        spacing: 6
        property int previousCount: 0
        onPositioningComplete: {
            if (entries.count > previousCount) chips.reveal(entries.itemAt(entries.count - 1))
            previousCount = entries.count
        }
        Repeater {
            id: entries
            model: chips.references
            delegate: Rectangle {
                id: chip
                required property var modelData
                required property int index
                readonly property bool excerpt: modelData.kind === "selection"
                readonly property string caption: excerpt && modelData.text.trim()
                    ? modelData.text.trim().replace(/\s+/g, " ") : modelData.title
                height: chips.rowHeight
                width: Math.min(strip.width, 264, preview.implicitWidth + remove.width + 2)
                radius: Theme.controlRadius
                color: Theme.chip
                border.color: Theme.highContrast ? Theme.borderStrong : Theme.softLine
                ActionButton {
                    id: preview
                    objectName: "reference:" + chip.index
                    anchors.left: parent.left
                    anchors.right: remove.left
                    height: parent.height
                    glyph: chip.excerpt ? "quote" : chip.modelData.kind === "file" ? "file" : "link"
                    clipGlyph: true
                    font.pointSize: Theme.smallPointSize
                    text: chip.caption
                    rightPadding: Theme.spaceTiny
                    hint: qsTr("View the reference to be sent")
                    Accessible.description: text
                    onActiveFocusChanged: if (activeFocus) chips.reveal(chip)
                    onClicked: {
                        details.reference = chip.modelData
                        details.open()
                    }
                }
                ActionButton {
                    id: remove
                    objectName: "removeReference:" + chip.index
                    anchors.right: parent.right
                    anchors.rightMargin: 2
                    width: height
                    height: parent.height
                    glyph: "close_small"
                    clipGlyph: true
                    hint: qsTr("Remove reference")
                    Accessible.description: chip.caption
                    onActiveFocusChanged: if (activeFocus) chips.reveal(chip)
                    onClicked: chips.removeRequested(chip.index)
                }
            }
        }
    }
    Popup {
        id: details
        property var reference: null
        readonly property bool readable: reference?.kind === "selection" || reference?.kind === "file"
        readonly property bool plain: readable && !raw.checked
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: parent ? Math.min(600, parent.width - 40) : 0
        padding: Theme.spaceMedium
        modal: true
        focus: true
        onClosed: { reference = null; raw.checked = false }
        Overlay.modal: ModalDim {}
        background: Surface { glass: true }
        contentItem: ColumnLayout {
            objectName: "referencePreviewPanel"
            spacing: Theme.spaceSmall
            RowLayout {
                spacing: Theme.spaceSmall
                Icon { name: details.reference?.kind === "selection" ? "quote" : details.readable ? "file" : "link" }
                Label {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    textFormat: Text.PlainText
                    text: details.reference?.title || ""
                    color: Theme.text
                    elide: Text.ElideMiddle
                    font.weight: Font.Medium
                }
                ActionButton {
                    id: raw
                    objectName: "referenceJson"
                    visible: details.readable
                    text: "JSON"
                    font.pointSize: Theme.smallPointSize
                    checkable: true
                    quiet: true
                    implicitHeight: Theme.navigationHeight
                }
                ActionButton {
                    glyph: "close_small"
                    hint: qsTranslate("ContextPicker", "Close")
                    onClicked: details.close()
                }
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(Math.ceil(referenceText.implicitHeight), (details.parent?.height || 0) * 0.6)
                contentWidth: availableWidth
                clip: true
                ScrollBar.vertical: ThemedScrollBar {}
                TextArea {
                    id: referenceText
                    objectName: "referenceText"
                    text: !details.reference ? "" : details.plain ? details.reference.text : JSON.stringify(details.reference, null, 2)
                    textFormat: TextEdit.PlainText
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    color: Theme.prose
                    selectionColor: Theme.passageSelection
                    selectedTextColor: Theme.passageSelectionText
                    font.family: details.plain ? Theme.baseFont.family : "JetBrains Mono NL"
                    font.pointSize: details.plain ? Theme.bodyPointSize : Theme.codePointSize
                    padding: 12
                    background: Rectangle {
                        radius: Theme.controlRadius
                        color: Theme.content
                        border.color: Theme.highContrast ? Theme.borderStrong : Theme.softLine
                    }
                    ContextMenu.menu: EditMenu { editor: referenceText }
                }
            }
        }
    }
}
