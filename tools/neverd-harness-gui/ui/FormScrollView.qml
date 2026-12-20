import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// The dialog gives the form its full width. Keep the same inset as the
// header and footer, with a separate hit area inside the trailing margin.
ScrollPane {
    id: form
    leftPadding: Theme.dialogPadding
    rightPadding: Theme.dialogPadding
    contentWidth: availableWidth
    implicitHeight: contentHeight
    // Software-rendered vector glyphs can escape the viewport clip.
    // A detached popup must not retain its window through the layer.
    layer.enabled: visible && contentHeight > availableHeight && GraphicsInfo.api === GraphicsInfo.Software
    // An opaque high-contrast thumb can cause the software layer to
    // replace the dialog fill with transparent pixels. Paint the same
    // surface inside the layer, clipping off its top and bottom strokes.
    background: Surface {
        visible: form.layer.enabled
        glass: true
        radius: 0
        color: Theme.background
        y: -border.width
        height: form.height + 2 * border.width
    }
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    bar.objectName: "formScrollBar"
    bar.width: Theme.spaceMedium
    readonly property real inset: (Theme.dialogPadding - bar.width) / 2
    bar.x: mirrored ? inset : width - bar.width - inset
    bar.horizontalPadding: bar.hovered || bar.pressed ? 4 : 5
    bar.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff

    // Drop the nested focus scope before Qt tears down the popup. Otherwise
    // Qt 6.12 can try to clear focus on an already destroyed dialog field.
    Component.onDestruction: focus = false

    // Move only when keyboard focus goes off screen. Pointer focus must
    // not fight a wheel gesture or a drag on the thumb.
    Connections {
        target: form.visible ? form.Window.window : null
        function onActiveFocusItemChanged() {
            const field = target.activeFocusItem
            if (!form.activeFocus || !field?.visualFocus || field === form) return
            const y = field.mapToItem(form, 0, 0).y
            const bottom = y + field.height
            if (y >= 0 && bottom <= form.height) return
            const view = form.contentItem
            const delta = y < 0 ? y - Theme.controlHeight : bottom - form.height + Theme.spaceSmall
            form.stopWheel()
            view.cancelFlick()
            view.contentY = view.originY + Math.max(0, Math.min(view.contentHeight - view.height,
                                                               view.contentY - view.originY + delta))
        }
    }
}
