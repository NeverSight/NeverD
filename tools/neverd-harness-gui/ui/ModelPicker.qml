import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

SearchPicker {
    id: picker
    required property bool fetching
    required property string currentId
    property var models: []
    property int rowLimit: 7
    signal selected(string modelId, int contextTokens, var capabilities)

    // Leave the current ID visible. Measure the filter and rule before a
    // cold fetch, then keep the same side as the search narrows the list.
    function fitRows() {
        if (!visible) return
        const overlay = Overlay.overlay
        const top = parent.mapToItem(overlay, 0, 0).y
        const inset = margins + Theme.spaceTiny + topPadding + results.y + bottomPadding
        const rows = room => Math.floor((room - inset) / results.rowHeight)
        const above = rows(top)
        const below = rows(overlay.height - top - parent.height)
        placeAbove = below < rowLimit && above > below
        maximumRows = Math.min(rowLimit, Math.max(1, above, below))
    }
    onAboutToShow: fitRows()
    Connections {
        target: picker.visible ? picker.Overlay.overlay : null
        function onWidthChanged() { Qt.callLater(picker.fitRows) }
        function onHeightChanged() { Qt.callLater(picker.fitRows) }
    }

    // A shrinking popup above the field would pull the query away
    // from the pointer on every keystroke.
    results.Layout.minimumHeight: placeAbove
        ? Math.min(maximumRows, models.length) * results.rowHeight : 0
    results.wheelRows: 5
    filterName: "modelFilter"
    listName: "modelChoices"
    placeholder: qsTr("Search models")
    emptyMessage: fetching ? qsTranslate("ModelSettings", "Fetching…") : qsTr("No matching models")
    titleRole: "id"
    detailRole: "displayName"
    matches: query ? models.filter(model => model.id.toLowerCase().includes(query)
                                    || model.displayName?.toLowerCase().includes(query)) : models
    checkedIndex: matches.findIndex(model => model.id === currentId)
    onChosen: entry => selected(entry.id, entry.contextTokens || 0, entry.capabilities || {})
}
