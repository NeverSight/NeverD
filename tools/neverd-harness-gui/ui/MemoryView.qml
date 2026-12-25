import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: view
    required property var backend
    signal addRequested(string objectId)
    signal editRequested(string objectId, string id, string text)

    component Caption: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Theme.secondary
        font.pointSize: Theme.smallPointSize
    }

    component Heading: Caption {
        color: Theme.emphasis
        font.pointSize: Theme.basePointSize
        font.weight: Font.DemiBold
    }

    component Passage: TextEdit {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: TextEdit.PlainText
        readOnly: true
        selectByMouse: true
        wrapMode: TextEdit.Wrap
        color: Theme.text
        selectionColor: Theme.passageSelection
        selectedTextColor: Theme.passageSelectionText
    }

    component Entry: ColumnLayout {
        id: entry
        required property var record
        required property string scopeId
        property bool expanded: false
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        spacing: Theme.spaceSmall

        Heading {
            objectName: "memoryTitle"
            // The footer already identifies a manual note. Only give an
            // untitled note a heading when it has a status to communicate.
            readonly property string statusTitle: entry.record.title || qsTr("Manual memory")
            text: entry.record.state === "needs_review" ? qsTr("%1 · Conflict needs confirmation").arg(statusTitle) :
                  entry.record.state === "superseded" ? qsTr("%1 · Superseded").arg(statusTitle) :
                  (entry.record.title || "")
            visible: text.length > 0
            color: entry.record.state === "needs_review" ? Theme.attention : Theme.emphasis
        }
        Passage {
            text: entry.record.text
            color: entry.record.state === "superseded" ? Theme.secondary : Theme.text
        }
        ColumnLayout {
            id: sourceBlock
            Layout.fillWidth: true
            spacing: Theme.spaceTiny

            // A long reference can wrap a layout pass after the quote
            // appears. Keep the toggle with its source, but don't follow
            // scrolling or disturb another entry that has taken focus.
            onHeightChanged: if (entry.expanded && disclosure.activeFocus) Qt.callLater(reveal)
            function reveal() {
                if (visible && entry.expanded && disclosure.activeFocus)
                    page.revealItem(sourceBlock)
            }

            // Keep the category readable, even when a translation of
            // "Hide source" takes most of the row on its own.
            GridLayout {
                id: footer
                Layout.fillWidth: true
                columnSpacing: Theme.spaceTiny
                rowSpacing: Theme.spaceTiny
                readonly property bool stacked: disclosure.visible &&
                    category.implicitWidth + disclosure.labelWidth + tools.implicitWidth + 2 * columnSpacing > width
                columns: stacked ? 2 : 3
                Caption {
                    id: category
                    Layout.columnSpan: footer.stacked ? 2 : 1
                    text: entry.record.automatic ?
                        ({preference: qsTr("User preference"), procedure: qsTr("Research method"), finding: qsTr("Past finding · Needs verification"), hypothesis: qsTr("Hypothesis")}[entry.record.category] || qsTr("Extracted automatically")) : qsTr("Added manually")
                }
                ActionButton {
                    id: disclosure
                    objectName: "memorySource"
                    readonly property string openLabel: qsTr("Show source")
                    readonly property string closeLabel: qsTr("Hide source")
                    readonly property real labelWidth: leftPadding + glyphSize + contentItem.spacing + rightPadding +
                        Math.ceil(Math.max(metrics.advanceWidth(openLabel), metrics.advanceWidth(closeLabel)))
                    FontMetrics { id: metrics; font: disclosure.font }
                    Layout.fillWidth: footer.stacked
                    Layout.preferredWidth: labelWidth
                    Layout.minimumWidth: 0
                    visible: !!entry.record.source
                    Accessible.expandable: true
                    Accessible.expanded: entry.expanded
                    text: entry.expanded ? closeLabel : openLabel
                    glyph: entry.expanded ? "chevron_down" : "chevron_right"
                    glyphSize: Theme.iconSize - 2
                    font.pointSize: Theme.smallPointSize
                    wrapLabel: true
                    onClicked: entry.expanded = !entry.expanded
                }
                RowLayout {
                    id: tools
                    spacing: 0
                    ActionButton {
                        objectName: "memoryEdit"
                        groupedTool: true
                        glyph: "edit"
                        glyphColor: Theme.chrome("RowIconEdit")
                        hint: qsTr("Edit or confirm this version…")
                        onClicked: view.editRequested(entry.scopeId, entry.record.id, entry.record.text)
                    }
                    ActionButton {
                        objectName: "memoryForget"
                        groupedTool: true
                        glyph: "trash"
                        glyphColor: Theme.workspaceInk(glyph)
                        hint: qsTr("Forget, and stop automatic organizing from adding it back")
                        onClicked: view.backend.forgetMemory(entry.scopeId, entry.record.id)
                    }
                }
            }

            // Only an open quote gets its own surface. A long identifier
            // must wrap inside it, never set the width of the whole rail.
            Item {
                Layout.fillWidth: true
                visible: entry.expanded && !!entry.record.source
                implicitHeight: details.implicitHeight + 2 * Theme.spaceSmall
                // The quote and hit targets appear immediately. Only its
                // backing paper softens in; folding needs no exit frame.
                Rectangle {
                    anchors.fill: parent
                    radius: Theme.toolRadius
                    color: Theme.detailPaper
                    border.color: Theme.border
                    border.width: Theme.highContrast ? 1 : 0
                    opacity: entry.expanded ? 1 : 0
                    Behavior on opacity {
                        enabled: entry.expanded && Theme.motionAllowed
                        NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
                    }
                }
                ColumnLayout {
                    id: details
                    x: Theme.spaceSmall
                    y: Theme.spaceSmall
                    width: Math.max(0, parent.width - 2 * x)
                    spacing: Theme.spaceSmall
                    Caption {
                        text: entry.record.source ? qsTr("Original quote · %1").arg(entry.record.source.createdAt) : ""
                    }
                    Passage {
                        objectName: "memoryQuote"
                        text: entry.record.source ? entry.record.source.quote : ""
                    }
                    Passage {
                        text: entry.record.source ? qsTr("Source task: %1").arg(entry.record.source.runId) : ""
                        color: Theme.secondary
                        font.pointSize: Theme.smallPointSize
                    }
                    Repeater {
                        model: entry.record.source ? entry.record.source.evidence : []
                        delegate: ActionButton {
                            required property var modelData
                            objectName: "memoryReference"
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            text: modelData.tool + (modelData.address ? " · " + modelData.address : "")
                            glyph: "link"
                            glyphSize: Theme.iconSize - 2
                            glyphColor: Theme.workspaceInk(glyph)
                            wrapLabel: true
                            font.pointSize: Theme.smallPointSize
                            enabled: entry.record.originProjectId === view.backend.activeId
                            hint: enabled ? qsTr("Open the original evidence snapshot") : qsTr("The evidence is stored in its source project; this entry keeps the reference and original quote.")
                            Accessible.name: text
                            Accessible.description: hint
                            onClicked: view.backend.openEvidence(modelData.id)
                        }
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
    }

    // The introduction scrolls too. With a large font in a short panel
    // it must not displace the notes or their controls.
    FormScrollView {
        id: page
        horizontalInset: 0
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumHeight: 0
        ColumnLayout {
            width: page.availableWidth
            spacing: Theme.spaceSmall
            Caption {
                text: view.backend.memoryStatus || qsTr("After a task ends, memory is organized while idle and recalled for related questions later.")
            }
            RowLayout {
                Layout.fillWidth: true
                Caption {
                    text: (view.backend.useMemory ? qsTr("Recall on") : qsTr("Recall off")) + " · " +
                        (view.backend.generateMemory ? qsTr("Auto-organize on") : qsTr("Auto-organize off"))
                }
                ActionButton {
                    groupedTool: true
                    glyph: "refresh"
                    hint: qsTr("Organize pending records now and retry failed ones")
                    enabled: view.backend.generateMemory && !view.backend.memoryWorking
                    onClicked: view.backend.organizeMemory()
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Icon {
                    name: "bookmark"
                    color: Theme.draftInk
                    Layout.preferredWidth: Theme.iconSize
                    Layout.preferredHeight: Theme.iconSize
                }
                Heading { text: qsTr("Project memory") }
                ActionButton {
                    objectName: "memoryAddProject"
                    groupedTool: true
                    glyph: "plus"
                    glyphColor: Theme.workspaceInk(glyph)
                    hint: qsTr("Add project memory…")
                    onClicked: view.addRequested("")
                }
            }
            Caption {
                visible: view.backend.projectMemory.length === 0
                text: qsTr("Project preferences, research methods and leads across objects are kept here.")
            }
            Repeater {
                model: view.backend.projectMemory
                delegate: Entry { required property var modelData; record: modelData; scopeId: "" }
            }
            Heading {
                visible: !!view.backend.selectedObjectId
                text: qsTr("%1 · Object memory").arg(view.backend.selectedObject.name || "")
            }
            Caption {
                visible: !!view.backend.selectedObjectId && view.backend.memory.length === 0
                text: qsTr("No object memory yet. Extracted findings are always tied to this file's SHA-256.")
            }
            Repeater {
                model: view.backend.memory
                delegate: Entry { required property var modelData; record: modelData; scopeId: view.backend.selectedObjectId }
            }
            Caption {
                text: view.backend.sharing ? qsTr("From other projects · Read-only") : qsTr("Object memory sharing across projects is off.")
            }
            Repeater {
                model: view.backend.sharedMemory
                delegate: ColumnLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: Theme.spaceTiny
                    Caption { text: modelData.sourceProject }
                    Passage { text: modelData.text }
                }
            }
        }
    }
}
