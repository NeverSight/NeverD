import QtQuick
import NeverD.Harness

// Pointer, keyboard and programmatic focus share a fill, never an underline.
// Only high contrast needs an extra outline. Geometry stays fixed.
Rectangle {
    required property bool focused
    property bool hovered: false
    property color paper: Theme.fieldPaper
    property color activePaper: Theme.fieldActive
    property color outline: Theme.fieldLine
    radius: Theme.controlRadius
    color: !enabled ? Theme.controlDisabled : focused ? activePaper
         : hovered && !Theme.highContrast ? Qt.tint(paper, Theme.tint(activePaper, 0.48)) : paper
    border.width: focused && Theme.highContrast ? 2 : 1
    border.color: focused && Theme.highContrast ? Theme.emphasis
                : hovered && Theme.highContrast ? Theme.toolHoverBorder : outline
}
