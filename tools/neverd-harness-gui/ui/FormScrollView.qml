import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Templates as T
import NeverD.Harness

// The dialog gives the form its full width. Keep the same inset as the
// header and footer, with a separate hit area inside the trailing margin.
ScrollPane {
    id: form
    // Side panels supply their own margins. Only the scrollbar needs
    // space there, on the trailing side in either reading direction.
    property real horizontalInset: Theme.dialogPadding
    leftPadding: mirrored ? Math.max(horizontalInset, bar.width) : horizontalInset
    rightPadding: mirrored ? horizontalInset : Math.max(horizontalInset, bar.width)
    contentWidth: availableWidth
    implicitHeight: contentHeight
    // Clip the form directly. A software layer over the whole viewport
    // can shift the painted controls away from their hit boxes at high DPI.
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    bar.objectName: "formScrollBar"
    bar.width: Theme.spaceMedium
    readonly property real inset: Math.max(0, (horizontalInset - bar.width) / 2)
    bar.x: mirrored ? inset : width - bar.width - inset
    bar.horizontalPadding: bar.hovered || bar.pressed ? 4 : 5
    bar.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff

    // Drop the nested focus scope before Qt tears down the popup. Otherwise
    // Qt 6.12 can try to clear focus on an already destroyed dialog field.
    Component.onDestruction: focus = false

    // A resize can reach the popup a frame after the initial focus change.
    onHeightChanged: if (activeFocus) Qt.callLater(revealFocus)
    Connections {
        target: form.visible ? form.Window.window : null
        function onActiveFocusItemChanged() { form.revealFocus() }
    }

    // Leave the pointer where the user clicked or scrolled.
    function revealFocus() {
        const field = form.Window.window?.activeFocusItem
        if (!form.activeFocus || !field || field === form) return
        // TextField and TextArea have focusReason but are not Controls:
        // visualFocus alone skips the single- and multi-line editors.
        const area = field as T.TextArea
        const reason = area?.focusReason ?? (field as T.TextField)?.focusReason
        if (!(field as T.Control)?.visualFocus && !Theme.keyboardFocus(reason)
                && reason !== Qt.OtherFocusReason) return

        // Reveal the nested viewport, not the potentially very tall document.
        let row = field
        if (area) {
            for (let host = area.parent; host && host !== form; host = host.parent) {
                if (host instanceof ScrollPane) {
                    row = host
                    break
                }
            }
        }
        revealItem(row)
    }

    function revealItem(row) {
        const y = row.mapToItem(form, 0, 0).y
        const bottom = y + row.height
        if (y >= 0 && bottom <= form.height) return
        const view = form.contentItem
        const delta = row.height >= form.height ? y
                    : y < 0 ? y - Theme.controlHeight : bottom - form.height + Theme.spaceSmall
        form.stopWheel()
        view.cancelFlick()
        view.contentY = view.originY + Math.max(0, Math.min(view.contentHeight - view.height,
                                                           view.contentY - view.originY + delta))
    }
}
