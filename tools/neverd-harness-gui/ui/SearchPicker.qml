pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Keep the chosen value (check) distinct from the row Enter will accept.
Popup {
    id: picker
    required property string placeholder
    required property string emptyMessage
    required property string titleRole
    required property string detailRole
    property var glyphFor: null
    property var inkFor: glyph => Theme.fileInk(glyph)
    required property var matches
    required property int checkedIndex
    property alias input: filter
    property Component filters
    property alias results: list
    property int maximumRows: 7
    property bool placeAbove: false
    readonly property bool showingPreview: preview.visible && !preview.truncated
    property alias filterName: filter.objectName
    property alias listName: list.objectName
    readonly property string query: filter.text.trim().toLowerCase()
    readonly property var words: query ? query.split(/\s+/) : []
    signal chosen(var entry)

    function show() { showWithQuery("") }
    function showWithQuery(initialQuery) {
        filter.text = initialQuery
        filter.cursorPosition = filter.length
        highlightCurrent()
        open()
    }
    function highlightCurrent() {
        list.singleStep = false
        list.currentIndex = list.count ? (query ? 0 : Math.max(0, checkedIndex)) : -1
        if (!opened || list.currentIndex < 0) return
        if (list.currentIndex < list.visibleRows) list.positionViewAtBeginning()
        else list.positionViewAtIndex(list.currentIndex, ListView.Center)
    }
    function choose(index) {
        if (index < 0 || index >= matches.length) return
        const entry = matches[index]
        close()
        chosen(entry)
    }

    width: parent.width
    y: placeAbove ? -height - Theme.spaceTiny : parent.height + Theme.spaceTiny
    padding: Theme.spaceSmall
    margins: Theme.spaceSmall
    focus: true
    background: Rectangle {
        radius: Theme.radius
        color: Theme.pickerPaper
        border.color: Theme.pickerEdge
    }
    onOpened: {
        filter.forceActiveFocus()
        highlightCurrent()
    }
    contentItem: ColumnLayout {
        // The overlay is outside the anchor's layout tree. Align even
        // left-to-right model IDs to the leading edge of a mirrored row.
        LayoutMirroring.enabled: appearance.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: Theme.spaceTiny
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceSmall
            spacing: Theme.spaceSmall
            QueryField {
                id: filter
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                inset: 0
                background: null
                horizontalAlignment: TextInput.AlignLeft
                placeholderText: picker.placeholder
                Keys.onPressed: event => {
                    if (!inputMethodComposing && !(event.modifiers & ~Qt.KeypadModifier))
                        event.accepted = list.navigate(event.key, event.isAutoRepeat)
                }
                onAccepted: picker.choose(list.currentIndex)
            }
            Label {
                visible: list.count > 1 && list.currentIndex >= 0 && picker.availableWidth >= Math.max(360,
                    Theme.baseMetrics.advanceWidth(picker.placeholder) + implicitWidth + Theme.iconSize + 4 * Theme.spaceSmall)
                textFormat: Text.PlainText
                text: (list.currentIndex + 1) + " / " + list.count
                color: Theme.quiet
                font.pointSize: Theme.smallPointSize
            }
        }
        Loader {
            Layout.fillWidth: true
            visible: !!sourceComponent
            sourceComponent: picker.filters
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        PickerList {
            id: list
            selectionFill: Theme.menuSelection
            readonly property int visibleRows: Math.min(picker.maximumRows, Math.max(1, count))
            Layout.fillWidth: true
            Layout.preferredHeight: count ? rowHeight * visibleRows
                                         : Math.max(rowHeight, empty.implicitHeight + Theme.spaceSmall)
            model: picker.matches
            // A cold fetch resets the index. Highlight only after the view
            // has taken the result, not when the request first finishes.
            onModelChanged: if (picker.visible) picker.highlightCurrent()
            delegate: ItemDelegate {
                id: row
                required property var modelData
                required property int index
                width: list.width
                height: list.rowHeight
                // Basic's default 12 px vertical padding leaves the contents
                // too little height to center text and the check in a 30 px row.
                topPadding: 0; bottomPadding: 0
                leftPadding: mirrored && list.count > list.visibleRows ? Theme.spaceMedium : Theme.spaceSmall
                rightPadding: !mirrored && list.count > list.visibleRows ? Theme.spaceMedium : Theme.spaceSmall
                text: modelData[picker.titleRole]
                highlighted: ListView.isCurrentItem
                readonly property bool showIcons: list.showRowIcons(row)
                readonly property string overflow: titleLabel.clipped
                    ? (detail.clipped ? row.text + "\n" + detail.fullText : row.text)
                    : detail.clipped ? detail.fullText : ""
                Accessible.selected: index === picker.checkedIndex
                Accessible.description: detail.fullText
                onClicked: picker.choose(index)
                contentItem: RowLayout {
                    spacing: Theme.spaceSmall
                    Loader {
                        active: !!picker.glyphFor
                        visible: active
                        opacity: row.showIcons ? 1 : 0
                        Layout.preferredWidth: Theme.iconSize
                        Layout.preferredHeight: Theme.iconSize
                        sourceComponent: Icon {
                            name: picker.glyphFor(row.modelData)
                            color: Theme.highContrast ? titleLabel.color : picker.inkFor(name)
                        }
                    }
                    PickerLabel {
                        id: titleLabel
                        highlighted: row.highlighted
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        fullText: row.text
                        words: picker.words
                    }
                    PickerLabel {
                        id: detail
                        highlighted: row.highlighted
                        secondary: true
                        // Let a short basename lend room to the folder. Size
                        // the columns from originals, not their display copies.
                        readonly property int marks: (picker.glyphFor ? 1 : 0) + (picker.checkedIndex >= 0 ? 1 : 0)
                        readonly property real spare: row.availableWidth - marks * (Theme.iconSize + Theme.spaceSmall)
                                                     - Theme.spaceSmall - Math.ceil(Theme.baseMetrics.advanceWidth(row.text))
                        Layout.maximumWidth: Math.max(row.availableWidth * 0.4, spare)
                        Layout.preferredWidth: Math.ceil(metrics.advanceWidth(fullText))
                        FontMetrics { id: metrics; font: detail.font }
                        visible: !!fullText
                        fullText: row.modelData[picker.detailRole] === row.text ? "" : row.modelData[picker.detailRole] || ""
                        words: picker.words
                        horizontalAlignment: Text.AlignRight
                        detailMatch: highlighted && words.some(word =>
                            !row.text.toLowerCase().includes(word) && fullText.toLowerCase().includes(word))
                    }
                    Icon {
                        name: "check"
                        visible: picker.checkedIndex >= 0
                        Layout.preferredWidth: Theme.iconSize
                        Layout.preferredHeight: Theme.iconSize
                        opacity: row.showIcons && row.index === picker.checkedIndex ? 1 : 0
                        color: Theme.highContrast ? titleLabel.color : Theme.activityInk
                    }
                }
                ThemedToolTip {
                    visible: row.hovered && !list.scrolling && row.overflow !== ""
                             && !(row.highlighted && picker.showingPreview)
                    text: detail.fullText ? row.text + "\n" + detail.fullText : row.text
                }
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: row.hovered && !row.highlighted ? Theme.hover : "transparent"
                    border.width: Theme.highContrast && (row.highlighted || row.hovered) ? 1 : 0
                    border.color: row.highlighted ? Theme.menuSelectionBorder : Theme.toolHoverBorder
                }
            }
            Label {
                id: empty
                anchors.centerIn: parent
                visible: !list.count
                width: parent.width - Theme.spaceMedium
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: picker.emptyMessage
                color: Theme.secondary
            }
        }
        // Reveal a clipped keyboard target without a floating tooltip
        // over its neighbours. Grow down only if the list can stay put.
        Rectangle { visible: preview.visible; Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
        Label {
            id: preview
            objectName: "pickerPreview"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.leftMargin: Theme.spaceSmall
            Layout.rightMargin: Theme.spaceSmall
            readonly property real room: picker.placeAbove
                    ? (picker.parent?.mapToItem(null, 0, 0).y ?? 0) - Theme.spaceTiny
                    : (Overlay.overlay?.height ?? 0) - (picker.parent?.mapToItem(null, 0, picker.y).y ?? 0)
            readonly property real space: room - (picker.placeAbove ? picker.topMargin : picker.bottomMargin)
                    - picker.padding * 2 - list.y - list.height - 2 * Theme.spaceTiny - 1
            visible: !!text && implicitHeight <= space && !list.scrolling && !!list.currentItem
                     && list.currentItem.y >= list.contentY
                     && list.currentItem.y + list.rowHeight <= list.contentY + list.height
            text: list.currentItem?.overflow ?? ""
            textFormat: Text.PlainText
            font.pointSize: Theme.smallPointSize
            horizontalAlignment: Text.AlignLeft
            wrapMode: Text.Wrap
            maximumLineCount: 3
            elide: Text.ElideRight
            color: Theme.secondary
        }
    }
}
