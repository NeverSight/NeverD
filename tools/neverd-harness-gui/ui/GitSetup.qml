pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A project can have no repository of its own yet live inside a checkout.
// Show its location without reading the parent's changes or trusting it.
FormScrollView {
    id: setup
    required property ProjectGit git
    required property string root
    required property bool trusted
    readonly property bool confirming: review.visible
    readonly property bool nested: !!git.parentRepository
    signal trustRequested()

    function focusEntry() {
        if (!trusted) trustButton.forceActiveFocus(Qt.ShortcutFocusReason)
        else branch.forceActiveFocus(Qt.ShortcutFocusReason)
    }

    objectName: "gitSetup"
    leftPadding: mirrored ? Theme.spaceMedium : Theme.spaceSmall
    rightPadding: mirrored ? Theme.spaceSmall : Theme.spaceMedium
    bar.x: mirrored ? 0 : width - bar.width
    onVisibleChanged: if (visible) scrollToStart()

    component Detail: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        color: Theme.secondary
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
    }

    ColumnLayout {
        width: setup.availableWidth
        spacing: Theme.spaceSmall
        Detail {
            text: setup.root
            horizontalAlignment: Text.AlignLeft
            font.pointSize: Theme.smallPointSize
            wrapMode: Text.WrapAnywhere
        }
        Detail {
            visible: !setup.trusted
            Layout.topMargin: Theme.spaceSmall
            text: qsTr("Open Git to review changes or initialize a repository. Only trust folders you know. Local filters and hooks can run.")
        }
        ActionButton {
            id: trustButton
            visible: !setup.trusted
            wrapLabel: true
            objectName: "trustProjectGit"
            text: qsTr("Trust and open Git")
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            compactFace: true
            onClicked: setup.trustRequested()
        }
        FormLabel {
            visible: setup.trusted
            text: qsTr("Initial branch")
            Layout.topMargin: Theme.spaceSmall
        }
        Field {
            id: branch
            visible: setup.trusted
            objectName: "gitInitialBranch"
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: "main"
            Accessible.name: qsTr("Initial branch")
            enabled: !setup.git.busy
            // A synthetic click moves focus to the button with a mouse
            // reason even when Return came from the branch field.
            onAccepted: if (initializeButton.enabled) initializeButton.start(Qt.TabFocusReason)
        }
        ActionButton {
            id: initializeButton
            visible: setup.trusted
            objectName: "gitInitialize"
            wrapLabel: true
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: qsTr("Initialize repository") + (setup.nested ? "…" : "")
            hint: text + " · git init"
            primary: true
            compactFace: true
            enabled: setup.git.canInitialize && !setup.git.busy && !!branch.text.trim()
            function start(reason) {
                if (setup.nested) review.begin(reason)
                else setup.git.initialize(branch.text.trim())
            }
            // A focused button may next be activated by either Space or
            // a click. Observe the press without taking over the gesture.
            property bool fromPointer: false
            PointHandler {
                onActiveChanged: if (active) initializeButton.fromPointer = true
            }
            onCanceled: fromPointer = false
            onClicked: {
                start(fromPointer ? Qt.MouseFocusReason : Qt.TabFocusReason)
                fromPointer = false
            }
        }
        Detail {
            objectName: "gitInitProblem"
            visible: setup.trusted && !!text && !setup.git.busy
            text: setup.git.problem
            color: Theme.error
            font.pointSize: Theme.smallPointSize
        }
        Detail {
            visible: setup.trusted && !setup.nested
            text: qsTr("Creates a local repository without staging, committing or pushing files.")
            font.pointSize: Theme.smallPointSize
        }
        Rectangle {
            visible: setup.nested
            Layout.fillWidth: true
            Layout.topMargin: Theme.spaceSmall
            implicitHeight: 1
            color: Theme.sectionLine
        }
        RowLayout {
            visible: setup.nested
            Layout.fillWidth: true
            spacing: Theme.spaceSmall
            Icon { name: "repo"; color: Theme.activityInk }
            Detail {
                text: qsTr("Parent repository")
                font.weight: Font.Medium
                color: Theme.text
            }
            ActionButton {
                objectName: "gitCopyParent"
                glyph: copied.running ? "check" : "copy"
                glyphColor: copied.running ? Theme.resultInk : Theme.secondary
                hint: copied.running ? qsTranslate("ChatTranscript", "Copied")
                                     : qsTranslate("ChatTranscript", "Copy") + " · " + setup.git.parentRepository
                MarkdownDocument { id: clipboard }
                Timer { id: copied; interval: 1500 }
                onClicked: { clipboard.copyText(setup.git.parentRepository); copied.restart() }
            }
        }
        Detail {
            objectName: "gitParentRepository"
            visible: setup.nested
            text: setup.git.parentRepository
            horizontalAlignment: Text.AlignLeft
            font.pointSize: Theme.smallPointSize
            wrapMode: Text.WrapAnywhere
        }
        Detail {
            visible: setup.nested
            text: qsTr("To use the parent repository instead, open its root as a project.")
            font.pointSize: Theme.smallPointSize
        }
    }

    SheetDialog {
        id: review
        property string parentPath
        property string initialBranch
        property int reason
        property Item opener
        function begin(origin) {
            // A reopened popup would otherwise restore Cancel with
            // PopupFocusReason before onOpened can set the right reason.
            cancel.focus = false
            opener = branch.activeFocus ? branch : initializeButton
            reason = origin
            parentPath = setup.git.parentRepository
            initialBranch = branch.text.trim()
            open()
        }
        parent: Overlay.overlay
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        implicitWidth: Math.max(500, Theme.baseMetrics.height * 24)
        width: Math.min(implicitWidth, parent.width - 48)
        height: Math.min(implicitHeight, parent.height - 48)
        horizontalPadding: 0
        topPadding: Theme.spaceSmall
        bottomPadding: Theme.dialogPadding
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        header: SheetHeading {
            glyph: "repo"
            text: qsTr("Create an independent repository?")
        }
        onOpened: {
            form.scrollToStart()
            cancel.forceActiveFocus(reason)
        }
        onRejected: opener.forceActiveFocus(reason)
        contentItem: FormScrollView {
            id: form
            ColumnLayout {
                width: form.availableWidth
                spacing: Theme.spaceSmall
                FormLabel { text: qsTranslate("Main", "Project folder") }
                Detail { text: setup.root; wrapMode: Text.WrapAnywhere }
                FormLabel { text: qsTr("Initial branch"); Layout.topMargin: Theme.spaceSmall }
                RowLayout {
                    spacing: Theme.spaceSmall
                    Icon { name: "git"; color: Theme.resultInk }
                    Detail { text: review.initialBranch; color: Theme.text; wrapMode: Text.WrapAnywhere }
                }
                FormLabel { text: qsTr("Parent repository"); Layout.topMargin: Theme.spaceSmall }
                Detail { text: review.parentPath; wrapMode: Text.WrapAnywhere }
                Detail {
                    Layout.topMargin: Theme.spaceMedium
                    text: qsTr("Files already tracked by the parent will stay tracked there. No files will be staged, committed or pushed.")
                }
            }
        }
        footer: RowLayout {
            spacing: Theme.spaceSmall
            Item { Layout.fillWidth: true }
            ActionButton {
                id: cancel
                objectName: "gitCancelInitialize"
                text: qsTranslate("PathDialog", "Cancel")
                Layout.bottomMargin: Theme.dialogPadding - 4
                compactFace: true
                onClicked: review.reject()
            }
            ActionButton {
                objectName: "gitConfirmInitialize"
                text: qsTr("Initialize repository")
                Layout.minimumWidth: 0
                Layout.bottomMargin: Theme.dialogPadding - 4
                Layout.rightMargin: Theme.dialogPadding
                primary: true
                compactFace: true
                enabled: !setup.git.busy && setup.git.canInitialize && review.parentPath === setup.git.parentRepository
                onClicked: {
                    review.accept()
                    setup.git.initialize(review.initialBranch, review.parentPath)
                }
            }
        }
    }
}
