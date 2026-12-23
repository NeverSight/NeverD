pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

ComboBox {
    id: control
    // `quiet` shows the choice as a tool button does: no field around it
    // until the pointer is on it, for a picker inside another surface.
    property bool quiet: false
    // Optional menu-only mark. The field stays aligned with plain values.
    property Component optionMark: null
    readonly property int markSpace: optionMark ? Theme.iconSize + Theme.spaceSmall : 0
    property alias elide: captionLabel.elide
    readonly property string clippedHint: captionLabel.truncated ? displayText : ""
    property string hint: clippedHint
    readonly property int optionGutter: options.contentHeight > options.height ? options.bar.width : 0
    // Scrolling a delegate under a parked cursor generates hover events.
    // An arrow key takes over immediately; only fresh pointer input can
    // take the highlight back. Clicking an option always works.
    property bool keyboardBrowsing: false
    function browseWithKeys() {
        keyboardBrowsing = true
        options.stopWheel()
        options.cancelFlick()
    }
    Keys.onPressed: if (control.popup.visible) control.browseWithKeys()
    HoverHandler {
        parent: control.Overlay.overlay
        enabled: control.keyboardBrowsing
        property point origin
        onHoveredChanged: if (hovered) origin = point.scenePosition
        onPointChanged: if (hovered && point.scenePosition !== origin) control.keyboardBrowsing = false
    }
    wheelEnabled: false
    hoverEnabled: true
    // The width that shows the longest choice whole, for a picker beside
    // its label: a fixed width cut a longer language's choices.
    readonly property int fittingWidth: labelWidth + leftPadding + rightPadding
    readonly property int labelWidth: {
        let widest = 0
        for (let i = 0; i < count; ++i)
            widest = Math.max(widest, choiceMetrics.advanceWidth(textAt(i)))
        // Leave a glyph before the chevron. The live metric also tracks
        // font changes; advanceWidth() alone does not notify QML.
        return Math.ceil(widest + choiceMetrics.averageCharacterWidth)
    }
    FontMetrics { id: choiceMetrics; font: control.font }
    implicitHeight: quiet ? Theme.rowHeight : Theme.controlHeight
    implicitWidth: 160
    // Match adjacent text tools without reducing the clickable area.
    topInset: quiet ? Theme.spaceTiny : 0
    bottomInset: topInset
    leftPadding: mirrored ? 28 : 10
    rightPadding: mirrored ? 10 : 28
    contentItem: Text {
        id: captionLabel
        text: control.displayText
        textFormat: Text.PlainText
        color: !control.enabled ? Theme.disabledText
             : control.activeFocus || control.popup.visible ? Theme.emphasis
             : control.quiet && !control.hovered ? Theme.secondary : Theme.text
        font: control.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    ThemedToolTip {
        visible: control.hovered && !control.popup.visible && control.hint.length > 0
        text: control.hint
    }
    background: InputSurface {
        radius: control.quiet ? Theme.toolRadius : Theme.controlRadius
        paper: control.quiet ? (control.hovered || control.popup.visible ? Theme.hover : "transparent")
                             : Theme.fieldPaper
        activePaper: control.quiet ? Theme.rowSelected : Theme.fieldActive
        focused: control.quiet ? control.visualFocus : control.activeFocus || control.popup.visible
        hovered: !control.quiet && control.enabled && control.hovered
        outline: !control.quiet ? Theme.fieldLine
               : Theme.highContrast && (control.hovered || control.popup.visible) ? Theme.toolHoverBorder : "transparent"
    }
    indicator: Icon {
        name: "chevron_down"
        x: control.mirrored ? 8 : control.width - width - 8
        y: Math.round((control.height - height) / 2)
        width: 16
        height: 16
        rotation: control.popup.visible ? 180 : 0
        color: !control.enabled ? Theme.disabledText
             : control.popup.visible || control.visualFocus ? Theme.emphasis
             : control.hovered ? Theme.text : Theme.quiet
    }
    delegate: ItemDelegate {
        id: option
        required property var modelData
        required property int index
        width: options.width
        implicitHeight: Math.max(Theme.navigationHeight, label.implicitHeight + Theme.spaceSmall)
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        hoverEnabled: !control.keyboardBrowsing
        // Basic's default vertical padding would leave only a few pixels
        // for the line of text in these compact rows.
        padding: 0
        readonly property int gutter: control.optionGutter
        readonly property int trailing: gutter + Theme.iconSize + Theme.spaceSmall
        leftPadding: Theme.spaceSmall + (mirrored ? trailing : control.markSpace)
        rightPadding: Theme.spaceSmall + (mirrored ? control.markSpace : trailing)
        Loader {
            readonly property var optionValue: control.optionMark ? option.modelData[control.valueRole] : null
            sourceComponent: control.optionMark
            width: Theme.iconSize
            height: width
            x: option.mirrored ? option.width - Theme.spaceSmall - width : Theme.spaceSmall
            y: Math.round((option.height - height) / 2)
        }
        text: control.textRole ? modelData[control.textRole] : modelData
        highlighted: control.highlightedIndex === index
        // The check stays on the saved value while arrows preview another.
        readonly property bool current: control.currentIndex === index
        Accessible.selected: current
        contentItem: Text {
            id: label
            text: option.text
            textFormat: Text.PlainText
            color: option.highlighted ? Theme.menuSelectionText : Theme.menuText
            font: control.font
            horizontalAlignment: Text.AlignLeft
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
        Icon {
            objectName: "choiceCheck"
            name: "check"
            visible: option.current
            color: label.color
            x: option.mirrored ? Theme.spaceSmall + option.gutter
                               : option.width - Theme.spaceSmall - option.gutter - width
            y: Math.round((option.height - height) / 2)
        }
        ThemedToolTip {
            visible: option.hovered && label.truncated && !options.scrolling
            text: option.text
        }
        background: Rectangle {
            radius: Theme.controlRadius - control.popup.padding
            color: option.highlighted ? Theme.menuSelection : "transparent"
            border.width: Theme.highContrast && option.highlighted ? 1 : 0
            border.color: Theme.menuSelectionBorder
        }
    }
    popup: Popup {
        onClosed: control.keyboardBrowsing = false
        margins: Theme.spaceTiny
        y: control.height + 4
        // The field reserves a chevron. The list instead needs two insets,
        // a gap and a check. Reserve the scroll track before laying out text
        // so a wrapped row cannot make the popup repeatedly change width.
        readonly property int rowWidth: control.labelWidth + control.markSpace + 3 * Theme.spaceSmall
            + Theme.iconSize + options.bar.width + leftPadding + rightPadding
        readonly property real preferred: Math.max(control.width, control.quiet ? 220 : 0,
                                                    Math.min(rowWidth, Theme.menuWidthLimit))
        width: Math.min(preferred, (control.Window.window?.width ?? preferred + 2 * margins) - 2 * margins)
        padding: Theme.spaceTiny
        implicitHeight: contentItem.implicitHeight + 8
        background: Surface {
            glass: true
            color: Theme.pickerPaper
            radius: Theme.controlRadius
            border.color: Theme.pickerEdge
        }
        contentItem: ScrollList {
            id: options
            clip: true
            // Repeated keys can cross several screens in one frame. Contain
            // the whole row now, including wrapped titles, without fighting
            // an ongoing pointer scroll.
            highlightMoveDuration: 0
            onScrollingChanged: if (scrolling) control.keyboardBrowsing = false
            onCurrentIndexChanged: {
                // Repositioning a short list before its first layout can
                // recycle the checked delegate even though it still fits.
                if (currentIndex >= 0 && contentHeight > height && (!scrolling || control.keyboardBrowsing))
                    positionViewAtIndex(currentIndex, ListView.Contain)
            }
            implicitHeight: Math.min(contentHeight, 280)
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
        }
    }
}
