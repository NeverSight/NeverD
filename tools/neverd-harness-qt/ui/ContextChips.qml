import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Flow {
    id: chips
    property var references: []
    signal removeRequested(int index)
    spacing: 6
    visible: references.length > 0
    Repeater {
        model: chips.references
        Row {
            required property var modelData
            required property int index
            spacing: 2
            ActionButton {
                text: modelData.title; implicitHeight: 27
                width: Math.min(230, implicitWidth)
                hint: qsTr("View the reference to be sent")
                onClicked: referenceDetails.open()
                Popup {
                    id: referenceDetails
                    parent: Overlay.overlay
                    anchors.centerIn: parent
                    width: Math.min(600, parent.width - 40); height: Math.min(400, parent.height - 40)
                    padding: Theme.dialogPadding; modal: true
                    Overlay.modal: ModalDim {}
                    background: Surface { glass: true }
                    contentItem: ScrollView {
                        clip: true
                        TextArea { id: referenceText; text: JSON.stringify(modelData, null, 2); readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap; color: Theme.text; background: null; ContextMenu.menu: EditMenu { editor: referenceText } }
                    }
                }
            }
            ActionButton { glyph: "close_small"; implicitHeight: 27; hint: qsTr("Remove reference"); onClicked: chips.removeRequested(index) }
        }
    }
}
