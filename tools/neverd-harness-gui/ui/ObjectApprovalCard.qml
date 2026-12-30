pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

Surface {
    id: card
    objectName: "analysisObjectApprovalCard"
    required property var request
    signal decision(string requestId, bool allow, bool remember)
    readonly property string requestId: request?.id || ""
    readonly property bool narrow: content.width < decline.implicitWidth + approve.implicitWidth
                                                 + options.implicitWidth + Theme.spaceSmall
    onRequestIdChanged: if (choices?.visible) choices.close()
    onVisibleChanged: if (!visible && choices?.visible) choices.close()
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

    function choose(allow, remember) {
        if (visible && requestId)
            decision(requestId, allow, remember)
    }
    // Escape inside the menu backs out. On the card it declines only once.
    Keys.onEscapePressed: event => {
        event.accepted = true
        if (event.isAutoRepeat) return
        if (choices.visible) choices.close()
        else choose(false, false)
    }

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
                    // Keep the drive and the first component together even
                    // when a Windows path has no spaces.
                    wrapMode: TextEdit.WrapAnywhere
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
            columnSpacing: Theme.spaceSmall; rowSpacing: Theme.spaceTiny
            Item { visible: !card.narrow; Layout.fillWidth: true }
            ApprovalButton {
                id: decline
                objectName: "denyAnalysisObject"
                Layout.fillWidth: card.narrow
                text: qsTr("Decline this time")
                onTriggered: card.choose(false, false)
            }
            // The split button never changes its default action. Only the
            // two explicitly scoped menu commands can save a preference.
            RowLayout {
                Layout.fillWidth: card.narrow
                spacing: 0
                PrimarySegment {
                    id: approve
                    objectName: "approveAnalysisObject"
                    Layout.fillWidth: true
                    text: qsTr("Allow once")
                    onTriggered: card.choose(true, false)
                }
                PrimarySegment {
                    id: options
                    objectName: "analysisObjectOptions"
                    implicitWidth: Theme.iconFaceSize + 2 * Theme.spaceTiny
                    Layout.minimumWidth: implicitWidth
                    Layout.maximumWidth: implicitWidth
                    glyph: "chevron_down"
                    hint: qsTr("More approval options")
                    onTriggered: choices.showOptions()
                    Rectangle {
                        anchors.left: parent.left
                        anchors.verticalCenter: parent.verticalCenter
                        width: 1; height: Theme.iconSize
                        color: options.foreground
                        opacity: Theme.highContrast ? 1 : 0.25
                    }
                }
            }
        }
    }

    component ApprovalButton: ActionButton {
        // A pending request can leave the queue while the pointer is down.
        // Never apply its release to the next file in the same card.
        property string pressedId: ""
        signal triggered()
        onPressed: pressedId = card.requestId
        onClicked: if (pressedId === card.requestId) triggered()
        compactFace: true
        wrapLabel: labelled
        implicitHeight: Math.max(Theme.controlHeight, implicitContentHeight + 2 * Theme.spaceSmall)
        Layout.minimumHeight: implicitHeight
        // One physical key press must not answer a queue of requests.
        function activateOnce(event) {
            event.accepted = true
            if (!event.isAutoRepeat) click()
        }
        Keys.onReturnPressed: event => activateOnce(event)
        Keys.onEnterPressed: event => activateOnce(event)
    }
    component PrimarySegment: ApprovalButton {
        id: segment
        primary: true
        Layout.fillHeight: true
        leftInset: 0; rightInset: 0
        topInset: Theme.spaceTiny; bottomInset: Theme.spaceTiny
        Keys.onDownPressed: event => { choices.showOptions(); event.accepted = true }
        background: Rectangle {
            readonly property bool startOnLeft: segment.labelled !== segment.mirrored
            topLeftRadius: startOnLeft ? Theme.controlRadius : 0
            bottomLeftRadius: topLeftRadius
            topRightRadius: startOnLeft ? 0 : Theme.controlRadius
            bottomRightRadius: topRightRadius
            color: !segment.enabled ? Theme.primaryDisabled
                   : segment.down || (!segment.labelled && choices.visible) ? Theme.primaryPressed
                   : segment.hovered ? Theme.primaryHover : Theme.primary
            border.width: segment.visualFocus || Theme.highContrast ? 1 : 0
            border.color: segment.visualFocus ? Theme.buttonFocus : Theme.primaryBorder
        }
    }
    component Decision: ThemedMenuItem {
        id: command
        required property bool allow
        property bool persist: false
        wrapLabel: true
        // A closed menu has not laid out a newly translated caption yet.
        implicitWidth: leftPadding + rightPadding + Theme.iconSize + Theme.spaceSmall
                       + Math.ceil(metrics.advanceWidth)
        TextMetrics { id: metrics; text: command.text; font: command.font }
        glyph: allow ? "check" : "close"
        ink: allow ? Theme.resultInk : Theme.secondary
        highlightedInk: allow && !Theme.highContrast ? Theme.resultInk : Theme.menuSelectionText
        Accessible.description: persist
            ? qsTr("Applies to future requests in this project. Change it in Settings → General.") : ""
        onTriggered: if (choices.forRequest === card.requestId) card.choose(allow, persist)
    }
    ThemedMenu {
        id: choices
        objectName: "analysisObjectChoices"
        modal: true
        dim: false
        // Prefer leaving the file and its reason visible. The first open
        // measures the rows, so bind the position to the final height.
        parent: options
        property real roomBelow: 0
        x: options.mirrored ? 0 : options.width - width
        y: height <= roomBelow ? options.height + Theme.spaceTiny : -height - Theme.spaceTiny
        property string forRequest: ""
        function showOptions() {
            if (!card.requestId || visible) return
            forRequest = card.requestId
            roomBelow = options.Window.height - options.mapToItem(null, 0, options.height).y
                        - margins - Theme.spaceTiny
            open()
            currentIndex = 0
        }
        Decision {
            objectName: "allowThisObject"
            text: approve.text
            allow: true
        }
        Decision {
            objectName: "denyThisObject"
            text: decline.text
            allow: false
        }
        ThemedSeparator {}
        Decision {
            objectName: "allowProjectObjects"
            text: qsTr("Always allow for this project")
            allow: true
            persist: true
        }
        Decision {
            objectName: "denyProjectObjects"
            text: qsTr("Always decline for this project")
            allow: false
            persist: true
        }
    }
}
