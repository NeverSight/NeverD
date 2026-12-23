import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// The ARM or Thumb mode of functions a 32-bit ARM image does not record it
// for. NeverD keeps what is entered beside the file and decodes as told, so
// after saving the editor shows what each function now begins with.
ColumnLayout {
    id: editor
    // What the Harness holds about the object's function modes:
    // {name, state, text, error, decoded, more}.
    property var modes: ({})
    // Whether that is about the object the editor was opened for.
    property bool current: true
    readonly property string phase: current ? (modes.state || "reading") : "reading"
    // A rejected save carries the submitted text (even if empty). A failed
    // read has no field to edit and must never offer to save a blank value.
    readonly property bool editable: phase === "ready" || phase === "saved"
                                     || (phase === "failed" && modes.text !== undefined)
    readonly property bool showForm: editable || phase === "saving"
    readonly property var decoded: phase === "saved" ? (modes.decoded || []) : []
    property alias text: modesField.text
    signal saveRequested(string text)
    signal closeRequested()
    spacing: 12
    // What NeverD holds replaces the field once it is read or saved. A
    // refusal leaves what was typed. The state is read from what is held:
    // the phase follows it only after this runs.
    function take() {
        const state = current ? modes.state : ""
        if (state === "ready" || state === "saved") modesField.text = modes.text || ""
    }
    onModesChanged: take()
    onCurrentChanged: take()
    function save() {
        if (editable) saveRequested(modesField.text)
    }
    // Keep the title and actions reachable even when the result is much
    // taller than the host. A new visit starts at the object, not the end
    // of the last result.
    FormScrollView {
        id: form
        objectName: "functionModesScroll"
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumHeight: 0
        onVisibleChanged: if (visible) scrollToStart()
        ColumnLayout {
            width: parent.width
            spacing: 12
            RowLayout {
                visible: objectNameLabel.text.length > 0
                spacing: Theme.spaceSmall
                Icon {
                    name: Theme.fileGlyph(objectNameLabel.text)
                    color: Theme.fileInk(name)
                }
                Label {
                    id: objectNameLabel
                    objectName: "functionModesName"
                    textFormat: Text.PlainText
                    text: editor.current ? (editor.modes.name || "") : ""
                    color: Theme.prose
                    Layout.fillWidth: true
                    elide: Text.ElideMiddle
                    HoverHandler { id: nameHover }
                    ThemedToolTip {
                        y: parent.height + Theme.spaceTiny
                        visible: objectNameLabel.truncated && nameHover.hovered
                        text: objectNameLabel.text
                        pathLeaf: objectNameLabel.text
                    }
                }
            }
            Label {
                textFormat: Text.PlainText
                visible: editor.showForm
                text: qsTr("A 32-bit ARM image may not record whether a function is ARM or Thumb code, and NeverD does not decode such a function. Enter the mode of each one. NeverD decodes as told, so check what the functions begin with after saving. The modes are kept beside the file and apply in the workbench too.")
                color: Theme.secondary
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            Field {
                id: modesField
                objectName: "functionModesField"
                // The form of an entry, the same in every language.
                placeholderText: "0x1000:arm, 0x1010:thumb"
                visible: editor.showForm
                enabled: editor.editable
                Layout.fillWidth: true
                Accessible.name: qsTr("Function modes")
                onAccepted: editor.save()
            }
            RowLayout {
                visible: status.text.length > 0
                spacing: Theme.spaceSmall
                Icon {
                    visible: editor.phase !== "unsupported"
                    name: editor.phase === "saved" ? "check"
                        : editor.phase === "failed" ? "folder_alert" : "clock"
                    color: Theme.highContrast ? Theme.text
                        : editor.phase === "failed" ? Theme.error : Theme.workspaceInk(name)
                    Layout.alignment: Qt.AlignTop
                    Layout.topMargin: Math.max(0, Math.round((Theme.baseMetrics.height - height) / 2))
                }
                Label {
                    id: status
                    objectName: "functionModesStatus"
                    textFormat: Text.PlainText
                    text: editor.phase === "reading" ? qsTr("Reading how NeverD loads the object…")
                        : editor.phase === "saving" ? qsTr("Saving…")
                        : editor.phase === "saved"
                          ? (editor.decoded.length ? qsTr("Saved. The functions now begin with:") : qsTr("Saved. No function mode is asserted."))
                        : (editor.modes.error || "")
                    color: Theme.text
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
            }
            Repeater {
                model: editor.decoded
                delegate: Label {
                    required property var modelData
                    objectName: "functionModesDecoded"
                    textFormat: Text.PlainText
                    text: modelData.address + "  " + modelData.mode + "  " + (modelData.code || modelData.issue || "")
                    // Code reads left to right in every language.
                    LayoutMirroring.enabled: false
                    horizontalAlignment: Text.AlignLeft
                    color: modelData.code ? Theme.text : Theme.error
                    font.family: "JetBrains Mono NL"
                    font.pointSize: Theme.smallPointSize
                    Layout.topMargin: -Theme.spaceTiny
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                }
            }
            Label {
                textFormat: Text.PlainText
                visible: editor.phase === "saved" && (editor.modes.more || 0) > 0
                text: qsTr("Functions not shown: %1").arg(editor.modes.more || 0)
                color: Theme.secondary
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
        }
    }
    RowLayout {
        Layout.topMargin: Theme.spaceSmall
        Layout.leftMargin: Theme.dialogPadding
        Layout.rightMargin: Theme.dialogPadding
        spacing: Theme.spaceSmall
        Item { Layout.fillWidth: true }
        ActionButton { compactFace: true; text: qsTr("Close"); onClicked: editor.closeRequested() }
        ActionButton {
            objectName: "functionModesSave"
            visible: editor.showForm
            compactFace: true
            text: qsTr("Save")
            primary: true
            enabled: editor.editable
            onClicked: editor.save()
        }
    }
}
