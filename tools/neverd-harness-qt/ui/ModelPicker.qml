import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Popup {
    id: picker
    property var models: []
    readonly property var matches: {
        const query = filter.text.trim().toLowerCase()
        return query ? models.filter(model => model.id.toLowerCase().includes(query)
                                      || model.displayName?.toLowerCase().includes(query)) : models
    }
    signal selected(string modelId, int contextTokens, var capabilities)

    function show(current) {
        filter.clear()
        const index = models.findIndex(model => model.id === current)
        list.currentIndex = Math.max(0, index)
        open()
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
            onTextChanged: list.currentIndex = 0
            Keys.onDownPressed: list.incrementCurrentIndex()
            Keys.onUpPressed: list.decrementCurrentIndex()
            onAccepted: picker.choose(list.currentIndex)
        }
        ListView {
            id: list
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.rowHeight * Math.min(7, Math.max(1, count))
            clip: true
            model: picker.matches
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
                }
                ThemedToolTip {
                    visible: row.hovered && (name.truncated || family.truncated)
                    text: family.text ? name.text + "\n" + family.text : name.text
                }
                background: Rectangle {
                    radius: Theme.toolRadius
                    color: parent.highlighted || parent.hovered ? Theme.menuSelection : "transparent"
                }
            }
            Label {
                anchors.centerIn: parent
                visible: !list.count
                textFormat: Text.PlainText
                text: qsTr("No matching models")
                color: Theme.secondary
            }
        }
    }
}
