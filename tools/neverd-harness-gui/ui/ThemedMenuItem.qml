import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

MenuItem {
    id: item
    // Hidden items collapse instead of leaving an empty row.
    implicitHeight: visible ? Math.max(Theme.rowHeight - 2, contentItem.implicitHeight + 8) : 0
    leftPadding: appearance.rightToLeft ? 24 : 10
    rightPadding: appearance.rightToLeft ? 10 : 24
    topPadding: 4
    bottomPadding: 4
    readonly property bool lit: item.highlighted && item.enabled
    property bool wrapLabel: false
    property string keyHint: ""
    property string glyph: ""
    property color ink: Theme.isFolderGlyph(glyph) ? Theme.folderInk
                      : lit ? Theme.menuSelectionText : Theme.secondary
    property color highlightedInk: Theme.highContrast ? Theme.menuSelectionText
                                 : checkable ? Theme.activityInk : ink
    Accessible.description: keyHint
    contentItem: RowLayout {
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: item.checkable || item.glyph ? Theme.spaceSmall : Theme.spaceMedium
        Icon {
            visible: item.checkable || !!item.glyph
            opacity: !item.checkable || item.checked ? 1 : 0
            name: item.checkable ? "check" : item.glyph
            color: !item.enabled ? Theme.disabledText : item.lit ? item.highlightedInk
                 : item.checkable ? Theme.activityInk : item.ink
        }
        Text {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            textFormat: Text.PlainText
            text: item.text
            font: item.font
            color: !item.enabled ? Theme.disabledText : item.lit ? Theme.menuSelectionText : Theme.menuText
            wrapMode: item.wrapLabel ? Text.Wrap : Text.NoWrap
            elide: item.wrapLabel ? Text.ElideNone : Text.ElideRight
            ThemedToolTip { visible: item.hovered && parent.truncated; text: item.text }
        }
        Text {
            visible: item.keyHint.length > 0
            textFormat: Text.PlainText
            text: item.keyHint
            font.pointSize: Theme.smallPointSize
            color: !item.enabled ? Theme.disabledText : item.lit ? Theme.menuSelectionText : Theme.quiet
        }
    }
    indicator: null
    arrow: null
    background: Rectangle {
        radius: Theme.toolRadius
        color: item.lit || item.down ? Theme.menuSelection : "transparent"
        border.width: Theme.highContrast && (item.lit || item.down) ? 1 : 0
        border.color: Theme.menuSelectionBorder
    }
}
