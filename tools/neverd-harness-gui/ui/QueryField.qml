import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Query-only affordances: never put the clear action on an editor, draft
// or credential field. Popups supply their own background and outer inset.
Field {
    id: field
    // Width comes from the host row, not the conditional clear button's
    // padding. Long queries scroll inside the available space.
    implicitWidth: 160
    // A button reset commits a clear even in a search submitted with Enter.
    // Deleting the last character while drafting a query is not a submission.
    signal resetClicked()
    property string glyph: "search"
    property int inset: 10
    readonly property int leading: inset + (mark.visible ? mark.width + Theme.spaceSmall : 0)
    readonly property int trailing: reset.visible ? reset.width + Theme.spaceTiny : inset
    // Use the same mirror as the anchored icons, even with a Latin query
    // in an RTL window. TextField is a TextInput, not a Control.
    leftPadding: LayoutMirroring.enabled ? trailing : leading
    rightPadding: LayoutMirroring.enabled ? leading : trailing
    Accessible.name: placeholderText
    Icon {
        id: mark
        visible: !!name
        name: field.glyph
        anchors.left: parent.left
        anchors.leftMargin: field.inset
        anchors.verticalCenter: parent.verticalCenter
        color: field.activeFocus || field.length ? Theme.activityInk : Theme.secondary
    }
    ActionButton {
        id: reset
        objectName: "clearSearch"
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        width: Theme.iconFaceSize + Theme.spaceTiny
        height: Math.min(width, field.height)
        focusPolicy: Qt.NoFocus
        visible: field.length > 0 && !field.inputMethodComposing && field.width >= field.leading + 3 * width
        glyph: "clear"
        hint: qsTr("Clear search")
        onClicked: {
            field.clear()
            field.resetClicked()
            field.forceActiveFocus(Qt.MouseFocusReason)
        }
    }
}
