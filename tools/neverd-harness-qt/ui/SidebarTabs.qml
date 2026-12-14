import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Only a user action selects a page. Replacing a model can change the
// ListView's own currentIndex several times while it rebuilds the delegates.
RowLayout {
    id: tabs
    required property var views
    required property int currentView
    required property var labelFor
    required property var titleFor
    required property string addHint
    required property string hideHint
    signal selected(int index)
    signal dismissed(int index)
    signal newViewRequested(var origin)
    signal closeRequested()
    spacing: 2

    ListView {
        id: list
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.preferredHeight: Theme.rowHeight
        orientation: ListView.Horizontal
        spacing: 2
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        model: tabs.views
        currentIndex: tabs.currentView
        highlightMoveDuration: 0
        function reveal() {
            if (visible && tabs.currentView >= 0 && tabs.currentView < count)
                positionViewAtIndex(tabs.currentView, ListView.Contain)
        }
        onCountChanged: Qt.callLater(reveal)
        onCurrentIndexChanged: Qt.callLater(reveal)
        onWidthChanged: Qt.callLater(reveal)
        onVisibleChanged: if (visible) Qt.callLater(reveal)
        delegate: Rectangle {
            id: tab
            required property int index
            required property var modelData
            readonly property bool current: index === tabs.currentView
            height: Theme.rowHeight
            width: Math.min(list.width, tabName.implicitWidth + (remove.visible ? remove.width : 0))
            radius: Theme.toolRadius
            color: current ? Theme.rowSelected : "transparent"
            ActionButton {
                id: tabName
                objectName: "sidebarTab" + tab.index
                quiet: true
                checked: tab.current
                width: Math.max(0, parent.width - (remove.visible ? remove.width : 0))
                text: tabs.labelFor(tab.modelData, tab.index)
                hint: tabs.titleFor(tab.modelData)
                font.pointSize: Theme.smallPointSize
                onClicked: tabs.selected(tab.index)
            }
            ActionButton {
                id: remove
                objectName: "closeSidebarTab"
                visible: tab.current && list.count > 1
                x: tabName.width
                width: Theme.rowHeight - 6
                glyph: "close_small"
                hint: qsTr("Close tab")
                onClicked: tabs.dismissed(tab.index)
            }
        }
    }
    ActionButton {
        glyph: "plus"
        hint: tabs.addHint
        onClicked: tabs.newViewRequested(this)
    }
    ActionButton {
        objectName: "hideSidebar"
        glyph: "close_small"
        hint: tabs.hideHint
        onClicked: tabs.closeRequested()
    }
}
