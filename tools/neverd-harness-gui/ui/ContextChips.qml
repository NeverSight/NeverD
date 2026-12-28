pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Reserve the rest of the pane for the transcript and the draft, even
// when many excerpts wrap onto separate rows in a narrow side chat.
Flickable {
    id: chips
    property var references: []
    readonly property var chipsOnly: references.map((ref, i) => ({ref, i}))
        .filter(item => item.ref.kind !== "image")
    property var transcript: null
    property bool removable: true
    function referenceInk(glyph) {
        if (glyph === "quote" || glyph === "link") return Theme.chrome("RowIconLibrary")
        return Theme.fileInk(glyph)
    }
    function previewReference(reference, stale = false) {
        details.reference = reference
        details.stale = stale
        details.open()
    }
    signal removeRequested(int index)
    readonly property int rowHeight: Theme.navigationHeight
    visible: chipsOnly.length > 0
    implicitHeight: Math.min(contentHeight, 2 * rowHeight + strip.spacing)
    contentWidth: width
    contentHeight: strip.implicitHeight
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    WheelScroll {
        id: wheel
        viewport: chips
        step: chips.rowHeight + strip.spacing
    }
    ScrollBar.vertical: ThemedScrollBar {
        active: pressed || hovered || chips.moving || wheel.scrolling
        onPressedChanged: if (pressed) wheel.stop()
    }
    function reveal(chip) {
        wheel.stop()
        if (chip.y < contentY) contentY = chip.y
        else if (chip.y + chip.height > contentY + height) contentY = chip.y + chip.height - height
    }
    Flow {
        id: strip
        width: Math.max(0, chips.width - (chips.removable || chips.contentHeight > chips.height ? chips.ScrollBar.vertical.width : 0))
        layoutDirection: chips.removable ? Qt.LeftToRight : Qt.RightToLeft
        spacing: 6
        property int previousCount: 0
        onPositioningComplete: {
            if (entries.count > previousCount) chips.reveal(entries.itemAt(entries.count - 1))
            previousCount = entries.count
        }
        Repeater {
            id: entries
            model: chips.chipsOnly.map(item => item.ref)
            delegate: Rectangle {
                id: referenceRow
                required property var modelData
                required property int index
                readonly property bool clipped: Theme.clipsGlyph(referenceRow, chips)
                                                 || (!chips.removable && Theme.clipsGlyph(chips, chips.transcript))
                readonly property bool excerpt: modelData.kind === "selection"
                readonly property bool anchored: excerpt && !!modelData.passage && !!chips.transcript
                readonly property string caption: excerpt && modelData.text.trim()
                    ? modelData.text.trim().replace(/\s+/g, " ") : modelData.title
                height: chips.rowHeight
                width: Math.min(strip.width, 264, preview.implicitWidth + remove.width + 2)
                radius: Theme.controlRadius
                color: Theme.chip
                border.color: Theme.highContrast ? Theme.borderStrong : Theme.softLine
                ActionButton {
                    id: preview
                    objectName: (chips.removable ? "reference:" : "quotedPassage:") + referenceRow.index
                    anchors.left: parent.left
                    anchors.right: remove.left
                    height: parent.height
                    glyph: referenceRow.excerpt ? "quote" : referenceRow.modelData.kind === "file"
                           ? Theme.fileGlyph(referenceRow.modelData.path || referenceRow.modelData.title) : "link"
                    glyphColor: chips.referenceInk(glyph)
                    glyphSize: Theme.iconSize - 2
                    clipGlyph: referenceRow.clipped
                    font.pointSize: Theme.smallPointSize
                    text: referenceRow.caption
                    rightPadding: chips.removable ? Theme.spaceTiny : Theme.spaceSmall
                    hint: referenceRow.anchored ? qsTr("Go to source · Right-click to preview") : qsTr("View the reference to be sent")
                    Accessible.description: text
                    onActiveFocusChanged: if (activeFocus) chips.reveal(referenceRow)
                    onClicked: {
                        if (!referenceRow.anchored || !chips.transcript.goToPassage(referenceRow.modelData))
                            chips.previewReference(referenceRow.modelData, referenceRow.anchored)
                    }
                    TapHandler {
                        enabled: referenceRow.anchored
                        acceptedButtons: Qt.RightButton
                        onTapped: chips.previewReference(referenceRow.modelData)
                    }
                    Keys.onPressed: event => {
                        if (referenceRow.anchored && (event.key === Qt.Key_Menu ||
                                (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))) {
                            chips.previewReference(referenceRow.modelData)
                            event.accepted = true
                        }
                    }
                }
                ActionButton {
                    id: remove
                    objectName: "removeReference:" + referenceRow.index
                    anchors.right: parent.right
                    anchors.rightMargin: 2
                    visible: chips.removable
                    groupedTool: true
                    width: visible ? implicitWidth : 0
                    height: parent.height
                    glyph: "close_small"
                    clipGlyph: referenceRow.clipped
                    hint: qsTr("Remove reference")
                    Accessible.description: referenceRow.caption
                    onActiveFocusChanged: if (activeFocus) chips.reveal(referenceRow)
                    onClicked: chips.removeRequested(chips.chipsOnly[referenceRow.index].i)
                }
            }
        }
    }
    Popup {
        id: details
        property var reference: null
        property bool stale: false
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
        background: Surface { glass: true; color: Theme.background }
        contentItem: ColumnLayout {
            objectName: "referencePreviewPanel"
            spacing: Theme.spaceSmall
            RowLayout {
                spacing: Theme.spaceSmall
                Icon {
                    name: details.reference?.kind === "selection" ? "quote" : details.readable
                          ? Theme.fileGlyph(details.reference.path || details.reference.title) : "link"
                    color: chips.referenceInk(name)
                }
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
                    groupedTool: true
                    hint: qsTranslate("ContextPicker", "Close")
                    onClicked: details.close()
                }
            }
            Label {
                Layout.fillWidth: true
                visible: details.stale
                textFormat: Text.PlainText
                text: qsTr("The original passage has changed or is unavailable. Showing the saved quote.")
                wrapMode: Text.Wrap
                color: Theme.secondary
                font.pointSize: Theme.smallPointSize
            }
            ScrollPane {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(Math.ceil(referenceText.implicitHeight), (details.parent?.height || 0) * 0.6)
                contentWidth: availableWidth
                clip: true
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
                        color: Theme.replyHeader
                        border.width: Theme.highContrast ? 1 : 0
                        border.color: Theme.borderStrong
                    }
                    ContextMenu.menu: EditMenu { editor: referenceText }
                }
            }
        }
    }
}
