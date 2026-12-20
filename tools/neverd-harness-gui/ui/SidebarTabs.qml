import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Only an explicit key or click selects a page. When the whole strip no
// longer fits, keep the current title intact and offer all pages by name.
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

    FontMetrics {
        id: metrics
        font.family: Theme.baseFont.family
        font.pointSize: Theme.smallPointSize
    }
    readonly property int closeWidth: views.length > 1 ? Theme.rowHeight - 6 : 0
    readonly property var labels: views.map((view, i) => labelFor(view, i))
    readonly property var widths: labels.map(label =>
        Math.max(Theme.rowHeight, Math.ceil(metrics.advanceWidth(label)) + 2 * Theme.spaceSmall))
    // Measure against the width without the picker. Otherwise making the
    // picker visible can stop the strip expanding again when resized.
    readonly property bool compact: views.length > 1 && closeWidth
        + widths.reduce((sum, w) => sum + w + spacing, 0) + spacing + add.width + hide.width > width
    onViewsChanged: picker.close()
    onVisibleChanged: if (!visible) picker.close()

    Item {
        id: strip
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.preferredHeight: Theme.rowHeight
        Row {
            anchors.fill: parent
            spacing: tabs.spacing
            Repeater {
                id: buttons
                model: tabs.compact ? 1 : tabs.views.length
                delegate: Row {
                    id: tab
                    required property int index
                    readonly property int viewIndex: tabs.compact ? tabs.currentView : index
                    readonly property bool current: viewIndex === tabs.currentView
                    property alias button: tabName
                    ActionButton {
                        id: tabName
                        objectName: "sidebarTab" + tab.viewIndex
                        quiet: true
                        checked: tab.current
                        Accessible.selected: tab.current
                        font: metrics.font
                        leftPadding: Theme.spaceSmall
                        rightPadding: Theme.spaceSmall
                        // Paint one neutral face behind the name and its close
                        // button. Leave the two hit targets independent.
                        readonly property int extension: tab.current ? tabs.closeWidth : 0
                        leftInset: mirrored ? -extension : 0
                        rightInset: mirrored ? 0 : -extension
                        topInset: 2
                        bottomInset: 2
                        width: Math.max(0, Math.min(tabs.widths[tab.viewIndex] || 0, strip.width - extension))
                        text: tabs.labels[tab.viewIndex] || ""
                        hint: tab.viewIndex < tabs.views.length ? tabs.titleFor(tabs.views[tab.viewIndex]) : ""
                        onClicked: {
                            if (tabs.compact) picker.show()
                            else tabs.selected(tab.viewIndex)
                        }
                        Keys.onPressed: event => {
                            if (event.modifiers || tabs.views.length < 2 ||
                                (event.key !== Qt.Key_Left && event.key !== Qt.Key_Right)) return
                            event.accepted = true
                            const delta = (event.key === Qt.Key_Right) !== mirrored ? 1 : -1
                            const next = (tab.viewIndex + delta + tabs.views.length) % tabs.views.length
                            tabs.selected(next)
                            buttons.itemAt(tabs.compact ? 0 : next).button.forceActiveFocus(Qt.TabFocusReason)
                        }
                    }
                    ActionButton {
                        objectName: "closeSidebarTab"
                        visible: tab.current && tabs.closeWidth > 0
                        width: tabs.closeWidth
                        glyph: "close_small"
                        hint: qsTr("Close tab")
                        onClicked: tabs.dismissed(tab.viewIndex)
                    }
                }
            }
        }
    }
    ActionButton {
        objectName: "openSidebarTabs"
        visible: tabs.compact
        glyph: "chevron_down"
        hint: picker.placeholder
        checked: picker.visible
        onClicked: picker.show()
    }
    ActionButton {
        id: add
        glyph: "plus"
        hint: tabs.addHint
        onClicked: tabs.newViewRequested(this)
    }
    ActionButton {
        id: hide
        objectName: "hideSidebar"
        glyph: "close_small"
        hint: tabs.hideHint
        onClicked: tabs.closeRequested()
    }
    SearchPicker {
        id: picker
        width: tabs.width
        filterName: "sidebarTabQuery"
        listName: "sidebarTabRows"
        titleRole: "title"
        detailRole: "detail"
        placeholder: qsTr("Search open tabs")
        emptyMessage: qsTranslate("WorkspaceSettings", "No matches")
        results.rowHeight: Theme.navigationHeight
        maximumRows: Math.max(1, Math.min(8, Math.floor(((Overlay.overlay?.height || 0)
                     - Theme.topBarHeight - tabs.height - Theme.controlHeight - 2 * Theme.spaceLarge) / results.rowHeight)))
        matches: {
            const entries = []
            for (let i = 0; i < tabs.views.length; ++i) {
                const view = tabs.views[i]
                const title = tabs.titleFor(view)
                const label = tabs.labels[i]
                // Search short labels without repeating “Project files / Files”.
                // A named document still needs its numbered tab for context.
                if (!query || (title + " " + label).toLowerCase().includes(query))
                    entries.push({index: i, title: title, detail: view.title && title !== label ? label : ""})
            }
            return entries
        }
        checkedIndex: matches.findIndex(entry => entry.index === tabs.currentView)
        onChosen: entry => tabs.selected(entry.index)
    }
}
