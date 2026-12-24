pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// One part of the editor title. A single choice is text, not a disabled
// combo box. Keep the hit area around the name as well as the chevron.
ToolButton {
    id: target
    required property Item viewport
    required property var choices
    required property string selectedId
    required property string fallback
    required property string placeholder
    required property string scopeName
    property bool contextual: false
    readonly property bool selectable: choices.length > 1
    readonly property bool picking: picker.visible
    readonly property var selected: choices.find(entry => entry.id === selectedId)
    signal picked(string key)

    text: selected?.title ?? fallback
    implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
    implicitHeight: Theme.navigationHeight
    horizontalPadding: selectable ? Theme.spaceSmall : 0
    verticalPadding: 0
    hoverEnabled: true
    focusPolicy: selectable ? Qt.StrongFocus : Qt.NoFocus
    Accessible.role: selectable ? Accessible.ComboBox : Accessible.StaticText
    Accessible.name: scopeName + " · " + text
    Accessible.description: selected?.detail ?? ""
    onClicked: {
        if (picking) picker.close()
        else if (selectable) browse()
        else picked(selectedId)
    }
    Keys.onPressed: event => {
        if (selectable && (event.key === Qt.Key_Down || event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
            event.accepted = true
            browse()
        }
    }
    onVisibleChanged: if (!visible) picker.close()

    function browse() {
        // Snapshot the rows. An incoming title or status update must not
        // change which ID will be selected by a click or Return.
        picker.entries = choices
        // Keep the results between the title bar and the fixed Save row.
        const inset = viewport.mapToItem(Overlay.overlay, 0, 0).y
        picker.topMargin = inset + picker.margins
        picker.bottomMargin = Overlay.overlay.height - inset - viewport.height + picker.margins
        const top = mapToItem(viewport, 0, 0).y
        const below = viewport.height - top - height
        const chrome = picker.margins + 2 * picker.padding + Theme.controlHeight + 3 * Theme.spaceTiny + 1
        const rows = Math.floor((Math.max(top, below) - chrome) / picker.results.rowHeight)
        picker.maximumRows = Math.max(1, Math.min(7, rows))
        // Filtering must not move the menu to the other side of the title.
        picker.placeAbove = top > below && below < chrome + Math.min(choices.length, picker.maximumRows) * picker.results.rowHeight
        picker.show()
    }

    contentItem: RowLayout {
        spacing: Theme.spaceTiny
        Text {
            id: caption
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: target.text
            textFormat: Text.PlainText
            font.weight: target.contextual ? Font.Medium : Font.DemiBold
            color: target.contextual && !(target.selectable && target.hovered) && !target.picking
                   ? Theme.secondary : Theme.emphasis
            elide: Text.ElideMiddle
        }
        Icon {
            visible: target.selectable
            Layout.preferredWidth: Theme.iconSize - 2
            Layout.preferredHeight: Theme.iconSize - 2
            name: "chevron_down"
            rotation: target.picking ? 180 : 0
            color: Theme.secondary
        }
    }
    background: Rectangle {
        radius: Theme.toolRadius
        readonly property bool highlighted: target.picking || (target.selectable && target.hovered)
        color: highlighted ? Theme.hover : "transparent"
        border.width: target.visualFocus || (Theme.highContrast && highlighted) ? 1 : 0
        border.color: target.visualFocus ? Theme.quietFocus : Theme.toolHoverBorder
    }
    ThemedToolTip {
        visible: !target.picking && caption.truncated && (target.hovered || target.visualFocus)
        text: target.text
    }
    SearchPicker {
        id: picker
        parent: target
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
        property var entries: []
        filterName: "promptTargetQuery"
        listName: "promptTargetRows"
        placeholder: target.placeholder
        emptyMessage: qsTranslate("WorkspaceSettings", "No matches")
        titleRole: "title"
        detailRole: "detail"
        width: Math.min(Math.max(336, Theme.baseMetrics.averageCharacterWidth * 42),
                        (Overlay.overlay?.width ?? 800) - 2 * margins)
        x: target.mirrored ? target.width - width : 0
        results.rowHeight: Theme.navigationHeight
        matches: query ? entries.filter(entry => entry.title.toLowerCase().includes(query)
                                                   || entry.detail.toLowerCase().includes(query)) : entries
        checkedIndex: matches.findIndex(entry => entry.id === target.selectedId)
        onChosen: entry => target.picked(entry.id)
    }
}
