import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A row of the side list. The whole row answers the pointer and carries the
// quiet fill of the one that is open; its menu button shows while the pointer
// or the keyboard is on it. Keep the disclosure and project icon separate
// so the fold state remains visible while the pointer is elsewhere.
Item {
    id: row
    required property Flickable viewport
    readonly property bool clipped: Theme.clipsGlyph(row, viewport)
    property string text: ""
    property string glyph: "file"
    property color glyphColor: Theme.secondary
    property string hint: text
    property string foldHint: ""
    property string menuHint: ""
    property bool selected: false
    property bool foldable: false
    property bool expanded: true
    // A clock for an approval that waits for the person.
    property bool marked: false
    property bool running: false
    // Quieter text, for something listed that cannot be opened now.
    property bool dimmed: false
    property int indent: 0
    property int elideMode: Text.ElideRight
    property int weight: Font.Normal
    property real labelPointSize: foldable ? Theme.basePointSize : Theme.smallPointSize
    signal clicked()
    signal foldRequested()
    signal menuRequested(var origin)
    implicitHeight: Theme.navigationHeight
    // The pointer on the row, or the keyboard: a click leaves the row as it
    // was, so its glyph comes back when the pointer goes.
    readonly property bool engaged: pointer.hovered || nameButton.visualFocus
                                    || foldButton.visualFocus || menuButton.visualFocus
    // A click or a menu answers the hint: it stays away until the pointer
    // comes back, so it never lies over the menu the row opened.
    property bool hintAnswered: false
    HoverHandler { id: pointer; onHoveredChanged: if (!hovered) row.hintAnswered = false }
    Rectangle {
        anchors.fill: parent
        objectName: "sidebarRowFace"
        // Inset only the highlight so leaf rows read as a group.
        anchors.leftMargin: row.indent
        radius: Theme.spaceSmall
        color: row.selected ? Theme.rowSelected : pointer.hovered ? Theme.chip : "transparent"
        border.width: nameButton.visualFocus || (Theme.highContrast && (row.selected || pointer.hovered)) ? 1 : 0
        border.color: nameButton.visualFocus ? Theme.quietFocus : Theme.toolHoverBorder
    }
    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 5 + row.indent
        anchors.rightMargin: 4
        spacing: 0
        ActionButton {
            id: foldButton
            clipGlyph: row.clipped
            visible: row.foldable
            glyph: row.expanded ? "chevron_down" : "chevron_right"
            hint: row.foldHint
            focusPolicy: Qt.TabFocus
            implicitWidth: 22
            implicitHeight: 24
            leftPadding: 4
            rightPadding: 4
            onClicked: row.foldRequested()
        }
        AbstractButton {
            id: nameButton
            Layout.fillWidth: true
            Layout.fillHeight: true
            focusPolicy: Qt.StrongFocus
            // The glyph and the title are one hit target, including the
            // context menu. Only the disclosure folds the project.
            leftPadding: mirrored ? 4 : 30
            rightPadding: mirrored ? 30 : 4
            Icon {
                anchors.left: parent.left
                anchors.leftMargin: (24 - width) / 2
                anchors.verticalCenter: parent.verticalCenter
                width: row.foldable ? Theme.iconSize : Theme.iconSize - 2
                height: width
                name: row.glyph
                layer.enabled: row.clipped
                color: row.selected && Theme.highContrast ? Theme.rowSelectedText
                     : row.glyphColor
            }
            Accessible.name: row.text
            // What the tool tip says, for a reader that cannot hover: where
            // the row's thing is kept, and why it did not open.
            Accessible.description: row.hint !== row.text ? row.hint : ""
            contentItem: Text {
                text: row.text
                textFormat: Text.PlainText
                color: row.selected ? Theme.rowSelectedText : row.dimmed ? Theme.quiet
                     : row.foldable || row.engaged ? Theme.text : Theme.navigationText
                font.family: nameButton.font.family
                font.pointSize: row.labelPointSize
                font.weight: row.selected ? Font.Medium : row.weight
                elide: row.elideMode
                horizontalAlignment: Text.AlignLeft
                verticalAlignment: Text.AlignVCenter
            }
            onClicked: { row.hintAnswered = true; row.clicked() }
            Keys.onMenuPressed: row.menuRequested(nameButton)
            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: { row.hintAnswered = true; row.menuRequested(nameButton) }
            }
            ThemedToolTip {
                visible: nameButton.hovered && !row.hintAnswered && row.hint.length > 0
                         && (row.hint !== row.text || nameButton.contentItem.truncated)
                text: row.hint
            }
        }
        Item {
            visible: row.running || row.marked
            Layout.preferredWidth: 26
            Layout.preferredHeight: 26
            Icon {
                id: activity
                layer.enabled: row.clipped && visible
                objectName: "sessionSpinner"
                anchors.centerIn: parent
                width: Theme.iconSize
                height: width
                visible: row.running && !row.marked
                color: Theme.highContrast ? Theme.text : Theme.activityInk
                name: Theme.motionAllowed ? "spinner" : "sync"
                NumberAnimation on rotation {
                    running: activity.visible && Theme.motionAllowed
                    onRunningChanged: if (!running) activity.rotation = 0
                    from: 0
                    to: 360
                    duration: 940
                    loops: Animation.Infinite
                }
            }
            Icon {
                anchors.centerIn: parent
                width: Theme.iconSize
                height: width
                visible: row.marked
                layer.enabled: row.clipped && visible
                color: Theme.attention
                name: "clock"
            }
        }
        ActionButton {
            id: menuButton
            clipGlyph: row.clipped
            visible: row.menuHint.length > 0 && !row.running && (!row.marked || row.foldable)
            glyph: "more"
            hint: row.menuHint
            focusPolicy: Qt.TabFocus
            opacity: row.engaged ? 1 : 0
            Behavior on opacity {
                enabled: Theme.motionAllowed && !menuButton.visualFocus
                NumberAnimation { duration: 90; easing.type: Easing.OutCubic }
            }
            implicitWidth: 26
            implicitHeight: 26
            leftPadding: 5
            rightPadding: 5
            onClicked: row.menuRequested(menuButton)
        }
    }
}
