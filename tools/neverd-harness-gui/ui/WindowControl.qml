import QtQuick

CaptionButton {
    required property var frame
    required property var appWindow
    maximized: frame.maximized
    activeWindow: appWindow.active
    shadowMargin: frame.shadowMargin
    onClicked: {
        if (kind === "close") appWindow.close()
        else if (kind === "minimize") frame.minimize()
        else frame.toggleMaximized()
    }
}
