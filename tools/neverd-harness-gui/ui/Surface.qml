import QtQuick
import NeverD.Harness

// Keep floating surfaces opaque. Use the same low-contrast edge as a
// picker, preserving the platform outline in high contrast.
Rectangle {
    property bool glass: false
    radius: Theme.radius
    color: glass ? Theme.pickerPaper : Theme.surface
    border.width: glass ? 1 : 0
    border.color: !glass ? Theme.border : Theme.highContrast ? Theme.borderStrong : Theme.pickerEdge
    antialiasing: true
}
