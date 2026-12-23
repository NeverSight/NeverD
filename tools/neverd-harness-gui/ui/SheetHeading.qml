import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Align the glyph to the form gutter. Names supplied by the user remain
// plain text, even when they occupy both lines of the title.
Label {
    id: heading
    required property string glyph
    property color ink: Theme.activityInk
    padding: Theme.dialogPadding
    topPadding: padding ? Theme.spaceMedium : 0
    bottomPadding: padding ? Theme.spaceSmall : 0
    readonly property bool rtl: LayoutMirroring.enabled
    readonly property int indent: glyph ? Theme.iconSize + Theme.spaceSmall : 0
    leftPadding: padding + (rtl ? 0 : indent)
    rightPadding: padding + (rtl ? indent : 0)
    font.pointSize: Theme.titlePointSize
    font.weight: Font.DemiBold
    color: Theme.emphasis
    textFormat: Text.PlainText
    wrapMode: Text.Wrap
    maximumLineCount: 2
    elide: Text.ElideRight
    Icon {
        visible: !!heading.glyph
        name: heading.glyph
        color: Theme.highContrast ? Theme.text : heading.ink
        x: heading.rtl ? heading.width - heading.padding - width : heading.padding
        y: Math.round(heading.baselineOffset - metrics.ascent + (metrics.height - height) / 2)
        FontMetrics { id: metrics; font: heading.font }
    }
    HoverHandler { id: hover }
    ThemedToolTip { visible: heading.truncated && hover.hovered; text: heading.text }
}
