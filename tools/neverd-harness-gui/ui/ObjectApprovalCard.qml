import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Surface {
    id: card
    objectName: "analysisObjectApprovalCard"
    required property var request
    signal decision(string requestId, bool allow)
    readonly property bool narrow: width < decline.implicitWidth + approve.implicitWidth
                                    + Theme.spaceSmall + 2 * content.anchors.margins
    implicitHeight: content.implicitHeight + 2 * content.anchors.margins
    implicitWidth: 300
    // Yield space to the composer on short screens, never the decision row.
    Layout.fillHeight: true
    Layout.maximumHeight: implicitHeight
    color: Theme.detailPaper
    border.width: Theme.highContrast ? 1 : 0
    border.color: Theme.borderStrong
    radius: Theme.radius
    Accessible.name: title.text

    function choose(allow) {
        if (request && request.id)
            decision(request.id, allow)
    }
    Keys.onEscapePressed: event => { choose(false); event.accepted = true }

    ColumnLayout {
        id: content
        anchors.fill: parent
        anchors.margins: 12
        spacing: Theme.spaceSmall

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Icon {
                name: "file_load"
                color: Theme.highContrast ? Theme.text : Theme.workspaceInk(name)
            }
            Label {
                textFormat: Text.PlainText
                id: title
                text: qsTr("Allow adding this analysis object?")
                color: Theme.text; font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                Layout.fillWidth: true
                Layout.minimumWidth: 0
            }
        }

        // One viewport for the path and its explanation, not two adjacent
        // scrollbars competing for the wheel on a short sidebar.
        ScrollPane {
            id: body
            objectName: "approvalDetails"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: Math.min(details.implicitHeight, 164)
            // The reason can continue below a long file name. Signal this
            // before the user moves the mouse, especially in a narrow rail.
            bar.policy: contentHeight > availableHeight ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            contentWidth: availableWidth; contentHeight: details.implicitHeight
            ColumnLayout {
                id: details
                width: parent.width
                spacing: 3
                TextArea {
                    id: pathPreview
                    objectName: "approvalPath"
                    ContextMenu.menu: EditMenu { editor: pathPreview }
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.bottomMargin: Theme.spaceTiny
                    padding: 6; leftPadding: 8; rightPadding: 8
                    text: card.request ? card.request.path : ""
                    textFormat: TextEdit.PlainText; readOnly: true; selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    color: Theme.text; font.family: "JetBrains Mono NL"; font.pointSize: Theme.smallPointSize
                    background: Rectangle { radius: Theme.controlRadius; color: Theme.toolPaper }
                    Accessible.name: qsTr("Path of the file to add")
                    onTextChanged: body.scrollToStart()
                }
                Label {
                    Layout.fillWidth: true
                    text: card.request ? (card.request.source
                        ? qsTr("%1 · From %2").arg(card.request.project).arg(card.request.source)
                        : card.request.project) : ""
                    textFormat: Text.PlainText; wrapMode: Text.Wrap
                    color: Theme.secondary; font.pointSize: Theme.smallPointSize
                    ThemedToolTip { visible: projectHover.hovered; text: card.request ? card.request.projectPath : "" }
                    HoverHandler { id: projectHover }
                }
                Label {
                    Layout.fillWidth: true
                    text: card.request ? card.request.reason : ""
                    textFormat: Text.PlainText; wrapMode: Text.Wrap
                    color: Theme.secondary; font.pointSize: Theme.smallPointSize
                }
            }
        }

        GridLayout {
            Layout.fillWidth: true
            columns: card.narrow ? 1 : 3
            columnSpacing: Theme.spaceSmall; rowSpacing: 4
            Item { visible: !card.narrow; Layout.fillWidth: true }
            ApprovalButton {
                id: decline
                text: qsTr("Decline")
                objectName: "denyAnalysisObject"
                allow: false
                Layout.fillWidth: card.narrow
                onDecision: allow => card.choose(allow)
            }
            ApprovalButton {
                id: approve
                text: qsTr("Allow once")
                objectName: "approveAnalysisObject"
                allow: true
                Layout.fillWidth: card.narrow
                onDecision: allow => card.choose(allow)
            }
        }
    }

    component ApprovalButton: ActionButton {
        required property bool allow
        signal decision(bool allow)
        primary: allow
        compactFace: true
        onClicked: decision(allow)
        Keys.onReturnPressed: event => { decision(allow); event.accepted = true }
        Keys.onEnterPressed: event => { decision(allow); event.accepted = true }
    }
}
