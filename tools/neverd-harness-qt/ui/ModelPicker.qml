import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Popup {
    id: picker
    required property bool fetching
    required property string currentId
    property var models: []
    readonly property var matches: {
        const query = filter.text.trim().toLowerCase()
        return query ? models.filter(model => model.id.toLowerCase().includes(query)
                                      || model.displayName?.toLowerCase().includes(query)) : models
    }
    signal selected(string modelId, int contextTokens, var capabilities)

    function show() {
        filter.clear()
        highlightCurrent()
        open()
    }
    function highlightCurrent() {
        const index = filter.text.trim() ? 0 : matches.findIndex(model => model.id === currentId)
        list.currentIndex = Math.max(0, index)
        if (opened) list.positionViewAtIndex(list.currentIndex, ListView.Contain)
    }
    function choose(index) {
        if (index < 0 || index >= matches.length) return
        const item = matches[index]
        close()
        selected(item.id, item.contextTokens || 0, item.capabilities || {})
    }

    width: parent.width
    y: parent.height + Theme.spaceTiny
    padding: Theme.spaceSmall
    margins: Theme.spaceSmall
    focus: true
    background: Surface { glass: true }
    onOpened: {
        filter.forceActiveFocus()
        list.positionViewAtIndex(list.currentIndex, ListView.Contain)
    }
    contentItem: ColumnLayout {
        spacing: Theme.spaceTiny
        Field {
            id: filter
            objectName: "modelFilter"
            Layout.fillWidth: true
            placeholderText: qsTr("Search models")
            Accessible.name: placeholderText
            Keys.onDownPressed: list.incrementCurrentIndex()
            Keys.onUpPressed: list.decrementCurrentIndex()
            onAccepted: picker.choose(list.currentIndex)
        }
        ListView {
            id: list
            objectName: "modelChoices"
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.rowHeight * Math.min(7, Math.max(1, count))
            clip: true
            model: picker.matches
            // ListView resets its index when it takes the new rows. Select
            // here, not when the asynchronous result first reaches the popup.
            onModelChanged: if (picker.visible) picker.highlightCurrent()
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ThemedScrollBar {}
            delegate: ItemDelegate {
                id: row
                required property var modelData
                required property int index
                width: list.width
                height: Theme.rowHeight
                text: modelData.id
                highlighted: ListView.isCurrentItem
                Accessible.selected: text === picker.currentId
                onClicked: picker.choose(index)
                Accessible.description: family.text
                contentItem: RowLayout {
                    spacing: Theme.spaceSmall
                    Text {
                        id: name
                        Layout.fillWidth: true
                        Layout.preferredWidth: 0
                        text: row.text
                        textFormat: Text.PlainText
                        color: row.highlighted || row.hovered ? Theme.menuSelectionText : Theme.menuText
                        elide: Text.ElideMiddle
                    }
                    Text {
                        id: family
                        Layout.maximumWidth: row.availableWidth * 0.4
                        visible: !!text
                        text: row.modelData.displayName || ""
                        textFormat: Text.PlainText
                        font.pointSize: Theme.smallPointSize
                        color: row.highlighted || row.hovered ? Theme.menuSelectionText : Theme.secondary
                        elide: Text.ElideRight
                    }
                    Icon {
                        name: "check"
                        Layout.preferredWidth: Theme.iconSize
                        Layout.preferredHeight: Theme.iconSize
                        opacity: row.text === picker.currentId ? 1 : 0
                        layer.enabled: opacity > 0 && GraphicsInfo.api === GraphicsInfo.Software
                        color: row.highlighted || row.hovered ? Theme.menuSelectionText : Theme.menuText
                    }
                }
                ThemedToolTip {
                    visible: row.hovered && (name.truncated || family.truncated)
                    text: family.text ? name.text + "\n" + family.text : name.text
                }
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: parent.highlighted || parent.hovered ? Theme.menuSelection : "transparent"
                    border.width: Theme.highContrast && (row.highlighted || row.hovered) ? 1 : 0
                    border.color: Theme.menuSelectionBorder
                }
            }
            Label {
                anchors.centerIn: parent
                visible: !list.count
                textFormat: Text.PlainText
                text: picker.fetching ? qsTranslate("ModelSettings", "Fetching…") : qsTr("No matching models")
                color: Theme.secondary
            }
        }
    }
}
