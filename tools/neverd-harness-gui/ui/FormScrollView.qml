import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// The dialog gives the form its full width. Keep the same inset as the
// header and footer, with a separate hit area inside the trailing margin.
ScrollView {
    id: form
    property real wheelStep: 0
    WheelScroll {
        id: wheel
        // Attach to the actual Flickable: it consumes the event before
        // a handler on the surrounding ScrollView can see a mouse detent.
        parent: form.contentItem
        viewport: form.contentItem
        enabled: form.wheelStep > 0 && form.contentHeight > form.availableHeight
        step: Math.min(form.wheelStep, form.availableHeight * 0.75)
    }
    onVisibleChanged: if (!visible) wheel.stop()
    onContentHeightChanged: wheel.stop()
    horizontalPadding: Theme.dialogPadding
    contentWidth: availableWidth
    implicitHeight: contentHeight
    clip: true
    // Software-rendered vector glyphs can escape the viewport clip.
    layer.enabled: contentHeight > availableHeight && GraphicsInfo.api === GraphicsInfo.Software
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
    ScrollBar.vertical: ThemedScrollBar {
        objectName: "formScrollBar"
        onPressedChanged: if (pressed) wheel.stop()
        parent: form
        width: Theme.spaceMedium
        height: form.availableHeight
        readonly property real inset: (Theme.dialogPadding - width) / 2
        x: form.mirrored ? inset : form.width - width - inset
        horizontalPadding: hovered || pressed ? 4 : 5
        thumbRadius: width / 2
        policy: form.contentHeight > form.availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
    }

    // Drop the nested focus scope before Qt tears down the popup. Otherwise
    // Qt 6.12 can try to clear focus on an already destroyed dialog field.
    Component.onDestruction: focus = false

    function scrollToStart() {
        wheel.stop()
        contentItem.cancelFlick()
        contentItem.contentY = contentItem.originY
    }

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
            wheel.stop()
            view.cancelFlick()
            view.contentY = view.originY + Math.max(0, Math.min(view.contentHeight - view.height,
                                                               view.contentY - view.originY + delta))
        }
    }
}
