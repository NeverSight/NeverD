import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Three button faces. A command with a glyph is a tool button: flat until
// hovered, a quiet fill while it is on, and with a label also a row of a list.
// Text commands use a soft fill unless quiet. Only the primary action
// reverses ink and paper, independent of its shape or location.
ToolButton {
    id: control
    property string glyph: ""
    // Ordinary commands brighten on interaction. File types and status
    // marks can keep their own ink until the state clears.
    readonly property color commandInk: checked ? foreground
                                       : hovered || down || visualFocus ? Theme.text : Theme.secondary
    property color glyphColor: commandInk
    // Adjacent tools share a strip with no layout gap. A 24 px hover
    // face leaves 4 px between faces without any dead space for clicks.
    property bool groupedTool: false
    property int glyphSize: groupedTool ? Theme.iconSize - 2 : Theme.iconSize
    // Software Shapes may paint through an empty viewport clip. In
    // scrolling rows isolate just the glyph, never the full-width button.
    property bool clipGlyph: false
    property string hint: text
    // Only file captions disclose a clipped name on keyboard focus.
    property bool pathHint: false
    // A command can name a file without being its basename.
    property string hintLeaf: text
    property bool primary: false
    property bool quiet: false
    // A glyph in a disc, for Send and Jump to latest.
    property bool round: false
    property bool chip: false
    property int elideMode: Text.ElideRight
    // Standalone actions in a narrow rail may need a second line.
    property bool wrapLabel: false
    readonly property bool push: primary || (!quiet && glyph.length === 0 && text.length > 0)
    readonly property color foreground: primary ? (enabled ? Theme.primaryText : Theme.primaryDisabledText)
                                      : !enabled ? Theme.disabledText
                                      : checked && compactFace && !labelled && !Theme.highContrast ? Theme.emphasis
                                      : checked ? Theme.rowSelectedText
                                      : push ? Theme.buttonText
                                      : chip && !hovered && !down ? Theme.secondary : Theme.text
    readonly property bool labelled: text.length > 0
    // Inset the background, not the hit target. A captioned tool such as
    // Goal can opt in without cutting into its translated label.
    property bool compactFace: glyph.length > 0 && !labelled && !primary && !round && !chip
    // A text pair keeps the full control height for clicks, not for paint.
    readonly property bool compactPush: compactFace && push && labelled
    leftInset: compactFace && !labelled ? Math.max(0, (width - Theme.iconFaceSize) / 2) : 0
    rightInset: leftInset
    topInset: compactPush ? Theme.spaceTiny
            : compactFace ? Math.max(0, (height - Math.max(Theme.iconFaceSize,
                                                           implicitContentHeight + 2)) / 2) : 0
    bottomInset: topInset
    // A translated caption can use a taller fallback font even on one
    // line. The compact face already sits inside the vertical padding.
    implicitHeight: push && !round
        ? Math.max(Theme.controlHeight, implicitContentHeight + topPadding + bottomPadding)
        : wrapLabel ? Math.max(Theme.rowHeight, implicitContentHeight + topPadding + bottomPadding)
        : Theme.rowHeight
    // Standalone tools stay square. A push button is never narrower than
    // a short word and its padding.
    implicitWidth: groupedTool ? Theme.iconFaceSize + Theme.spaceTiny
                 : Math.max(compactPush ? Theme.compactPushMinimum
                          : push && labelled ? 76 : wrapLabel ? Theme.rowHeight : implicitHeight,
                            contentItem.implicitWidth + leftPadding + rightPadding)
    leftPadding: compactPush ? Theme.compactPushPadding : push && labelled ? 14 : labelled ? 8 : 7
    rightPadding: push && labelled ? leftPadding : labelled ? 10 : 7
    topPadding: 4
    bottomPadding: 4
    focusPolicy: Qt.StrongFocus
    Accessible.name: hint
    // A click answers the hint: it stays away until the pointer comes back,
    // so it never covers a menu the button opened.
    property bool hintAnswered: false
    onHoveredChanged: if (!hovered) hintAnswered = false
    onVisualFocusChanged: if (visualFocus && pathHint) hintAnswered = false
    onPressed: hintAnswered = true
    ThemedToolTip {
        objectName: control.pathHint ? "filePathHint" : ""
        visible: !control.hintAnswered && !!control.hint
                 && ((control.hovered && (control.hint !== control.text || caption.truncated))
                     || (control.pathHint && control.visualFocus && caption.truncated))
        text: control.hint
        pathLeaf: control.pathHint && (control.hovered || control.visualFocus) ? control.hintLeaf : ""
    }
    contentItem: RowLayout {
        spacing: 8
        Icon {
            visible: control.glyph.length > 0
            layer.enabled: control.clipGlyph && visible && control.opacity > 0
                           && GraphicsInfo.api === GraphicsInfo.Software
            name: control.glyph
            color: control.primary || !control.enabled ? control.foreground : control.glyphColor
            Layout.preferredWidth: control.glyphSize
            Layout.preferredHeight: control.glyphSize
            Layout.alignment: Qt.AlignCenter
        }
        Text {
            id: caption
            visible: control.text.length > 0
            text: control.text
            textFormat: Text.PlainText
            color: control.foreground
            font: control.font
            Layout.fillWidth: true
            wrapMode: control.wrapLabel ? Text.Wrap : Text.NoWrap
            elide: control.wrapLabel ? Text.ElideNone : control.elideMode
            horizontalAlignment: control.glyph.length > 0 ? Text.AlignLeft : Text.AlignHCenter
        }
    }
    background: Rectangle {
        radius: control.round || control.chip ? height / 2 : control.push ? Theme.controlRadius
              : control.compactFace ? Theme.iconFaceRadius : Theme.toolRadius
        color: control.primary ? (!control.enabled ? Theme.primaryDisabled
                                  : control.down ? Theme.primaryPressed
                                  : control.hovered ? Theme.primaryHover : Theme.primary)
             : !control.enabled ? (control.push ? Theme.controlDisabled : "transparent")
             : control.push ? (control.down ? Theme.pressed
                               : control.hovered ? Theme.buttonHover : Theme.button)
             : control.checked ? Theme.rowSelected
             : control.down && (!control.labelled || control.chip) ? Theme.pressed
             : control.hovered ? (control.compactFace ? Theme.iconHover : Theme.hover) : "transparent"
        // Rows keep their hover fill until selection. Interpolating a
        // translucent hover into the opaque selection flashes mid-transition.
        Behavior on color {
            enabled: control.push && !control.primary && !control.down && Theme.motionAllowed
            ColorAnimation { duration: 90 }
        }
        // Mouse feedback lives in the fill, not a second outline.
        border.width: control.visualFocus || (Theme.highContrast
                      && (control.push || control.checked || control.hovered || control.down)) ? 1 : 0
        // Composite the keyboard ring against the page, not the reversed
        // primary face. The two compact actions need the same visible edge.
        border.color: control.visualFocus && control.push && control.labelled ? Theme.buttonFocus
                    : control.visualFocus ? Theme.quietFocus
                    : !control.enabled ? Theme.disabledEdge
                    : Theme.highContrast && control.hovered ? Theme.toolHoverBorder
                    : control.primary ? Theme.primaryBorder
                    : control.push ? Theme.buttonEdge : Theme.toolHoverBorder
    }
}
