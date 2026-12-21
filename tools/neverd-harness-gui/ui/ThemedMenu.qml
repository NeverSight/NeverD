import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// A menu: the menu surface inside a hairline, a card's corners, inset 4.
Menu {
    id: menu
    popupType: Popup.Item
    padding: 4
    margins: 8
    width: 200
    // As wide as its longest command, in any language, within reason.
    function fit() {
        let widest = 0
        for (let i = 0; i < count; ++i) {
            const item = itemAt(i)
            if (item && item.visible)
                widest = Math.max(widest, item.implicitWidth)
        }
        // Keep the usual compact ceiling, but let translated commands
        // grow with the interface font instead of cutting them at 440 px.
        const limit = Math.max(440, Math.ceil(Theme.baseMetrics.height * 19))
        width = Math.min(Math.max(180, Math.ceil(widest) + leftPadding + rightPadding), limit,
                         (parent?.Window.window?.width ?? limit + 2 * margins) - 2 * margins)
    }
    onAboutToShow: fit()
    // The view owns its pointer handler. Reparenting a WheelHandler from
    // a not-yet-open Popup can enter popup hit testing before it has a window.
    contentItem: ScrollList {
        model: menu.contentModel
        currentIndex: menu.currentIndex
        implicitHeight: contentHeight
        interactive: contentHeight > height
        clip: true
    }
    delegate: ThemedMenuItem {}
    background: Rectangle {
        implicitWidth: menu.width
        radius: Theme.radius
        color: Theme.pickerPaper
        border.width: 1
        border.color: Theme.pickerEdge
    }
}
