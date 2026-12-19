import QtQuick
import NeverD.Harness

SearchPicker {
    required property bool fetching
    required property string currentId
    property var models: []
    signal selected(string modelId, int contextTokens, var capabilities)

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
