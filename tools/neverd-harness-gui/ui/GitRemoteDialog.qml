pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Opening this sheet only reads local configuration. Every transfer has
// its own button, a resolved destination and a reviewed commit.
SheetDialog {
    id: sheet
    required property ProjectGit repo
    property bool adding: false
    property bool saving: false
    property bool preparing: false
    property bool fetched: false
    readonly property var destination: repo.target
    readonly property bool reviewed: !!destination.name && !adding
    readonly property bool tracking: reviewed && destination.upstream === destination.name + "/" + destination.branch
    readonly property bool publishing: reviewed && !destination.upstream
    // The tracking ref describes the fetch URL. A separate push URL or a
    // second remote may legitimately accept this branch.
    readonly property bool behind: tracking && destination.fetchUrl === destination.url && repo.behind > 0
    readonly property bool canSend: reviewed && !!destination.id && !repo.busy && !behind
    objectName: "gitRemoteDialog"
    parent: Overlay.overlay
    modal: true
    focus: true
    closePolicy: repo.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    implicitWidth: Math.max(540, Theme.baseMetrics.height * 25)
    width: Math.min(implicitWidth, parent.width - 48)
    height: Math.min(implicitHeight, parent.height - 48)
    horizontalPadding: 0
    topPadding: Theme.spaceSmall
    bottomPadding: Theme.dialogPadding
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetHeading {
        glyph: sheet.adding ? "repo" : "repo_push"
        ink: Theme.chrome("IconFile")
        text: sheet.adding ? qsTr("Add remote") : qsTr("Push branch")
    }

    function begin() {
        fetched = false
        adding = saving = false
        preparing = true
        open()
        repo.prepareRemote("")
    }
    function add() {
        fetched = false
        adding = true
        name.text = repo.remotes.includes("origin") ? "" : "origin"
        address.clear()
        if (name.text) address.forceActiveFocus(Qt.ShortcutFocusReason)
        else name.forceActiveFocus(Qt.ShortcutFocusReason)
    }
    onClosed: address.clear()
    Connections {
        target: sheet.repo
        enabled: sheet.visible
        function onStatusChanged() {
            if (sheet.saving && sheet.repo.target.name) {
                sheet.adding = false
                address.clear()
            }
            sheet.saving = false
            if (sheet.preparing && !sheet.repo.remotes.length && !sheet.repo.problem) sheet.add()
            sheet.preparing = false
        }
        function onFetched() { sheet.fetched = true }
        function onPushed() { if (!sheet.repo.problem) sheet.close() }
    }
    component Detail: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Theme.secondary
    }
    contentItem: FormScrollView {
        id: form
        ColumnLayout {
            width: form.availableWidth
            spacing: Theme.spaceSmall
            FormLabel { visible: sheet.adding; text: qsTr("Remote name") }
            Field {
                id: name
                visible: sheet.adding
                objectName: "gitRemoteName"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                enabled: !sheet.repo.busy
                Accessible.name: qsTr("Remote name")
                placeholderText: "origin"
            }
            FormLabel { visible: sheet.adding; text: qsTr("Repository URL") }
            Field {
                id: address
                objectName: "gitRemoteURL"
                visible: sheet.adding
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                enabled: !sheet.repo.busy
                Accessible.name: qsTr("Repository URL")
                placeholderText: "https://github.com/team/project.git"
                inputMethodHints: Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
            }
            Detail {
                visible: sheet.adding
                text: qsTr("Use an existing repository. Git handles authentication. Do not paste a password or token.")
            }
            RowLayout {
                Layout.fillWidth: true
                visible: !sheet.adding
                FormLabel { text: qsTr("Remote"); Layout.alignment: Qt.AlignVCenter }
                Detail {
                    visible: selector.count === 1
                    color: Theme.text
                    text: sheet.repo.remotes[0] ?? ""
                    horizontalAlignment: Text.AlignRight
                }
                ChoiceField {
                    id: selector
                    visible: count > 1
                    objectName: "gitRemoteChoice"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: form.availableWidth * 0.64
                    model: sheet.repo.remotes
                    currentIndex: Math.max(0, model.indexOf(sheet.destination.name ?? ""))
                    enabled: !sheet.repo.busy && count > 1
                    Accessible.name: qsTr("Remote")
                    onActivated: {
                        sheet.fetched = false
                        sheet.repo.prepareRemote(currentText)
                    }
                }
                ActionButton {
                    glyph: "plus"
                    hint: qsTr("Add remote")
                    objectName: "gitNewRemote"
                    enabled: !sheet.repo.busy
                    onClicked: sheet.add()
                }
            }
            Detail {
                visible: sheet.reviewed
                objectName: "gitPushAddress"
                text: sheet.destination.url ?? ""
                color: Theme.text
                horizontalAlignment: Text.AlignLeft
            }
            Detail {
                visible: sheet.reviewed && sheet.destination.fetchUrl !== sheet.destination.url
                text: qsTr("Fetch") + " · " + (sheet.destination.fetchUrl ?? "")
                horizontalAlignment: Text.AlignLeft
            }
            Rectangle {
                visible: sheet.reviewed
                Layout.fillWidth: true
                implicitHeight: 1
                Layout.topMargin: Theme.spaceSmall
                Layout.bottomMargin: Theme.spaceSmall
                color: Theme.sectionLine
            }
            RowLayout {
                visible: sheet.reviewed
                Layout.fillWidth: true
                LayoutMirroring.enabled: false
                LayoutMirroring.childrenInherit: true
                Icon { name: "git"; color: Theme.resultInk }
                Detail {
                    text: (sheet.destination.local ?? "") + "  →  " + (sheet.destination.name ?? "") + "/" + (sheet.destination.branch ?? "")
                    font.weight: Font.Medium
                    color: Theme.emphasis
                }
            }
            Detail {
                visible: sheet.reviewed && !!sheet.destination.id
                text: sheet.destination.id ?? ""
                font.family: "JetBrains Mono NL"
                font.pointSize: Theme.smallPointSize
                horizontalAlignment: Text.AlignLeft
            }
            Detail {
                visible: sheet.reviewed && (sheet.tracking || sheet.fetched)
                text: (sheet.fetched ? qsTr("Fetched. Local files are unchanged.") + "  " : "")
                      + (sheet.tracking ? "↑ " + sheet.repo.ahead + "   ↓ " + sheet.repo.behind : "")
                color: sheet.fetched ? Theme.resultInk : Theme.secondary
            }
            Detail {
                objectName: "gitPublishHint"
                visible: sheet.reviewed
                color: sheet.behind ? Theme.attention : Theme.secondary
                text: !sheet.destination.id ? qsTranslate("neverd::harness::ProjectGit", "Create a commit before publishing.")
                      : sheet.behind ? qsTr("This branch is behind. Integrate upstream changes outside Harness, then fetch again.")
                      : sheet.publishing ? qsTr("Publish this branch and set its upstream. Only committed history will be sent.")
                      : qsTr("Only committed history will be sent. Your working files will not change.")
            }
            Detail {
                visible: !!sheet.repo.problem || sheet.repo.busy
                objectName: "gitRemoteStatus"
                text: sheet.repo.busy ? qsTranslate("PathDialog", "Loading…") : sheet.repo.problem
                color: sheet.repo.busy ? Theme.secondary : Theme.error
            }
        }
    }
    footer: RowLayout {
        spacing: Theme.spaceSmall
        Item { Layout.preferredWidth: Theme.dialogPadding - parent.spacing }
        ActionButton {
            visible: sheet.reviewed
            objectName: "gitFetch"
            Layout.bottomMargin: Theme.dialogPadding - 4
            glyph: "repo_fetch"
            glyphColor: Theme.chrome("IconFile")
            hint: qsTr("Fetch")
            text: sheet.width > 600 || Theme.baseMetrics.advanceWidth(hint) < sheet.width * 0.20 ? hint : ""
            enabled: !sheet.repo.busy
            onClicked: sheet.repo.fetch()
        }
        Item { Layout.fillWidth: true }
        ActionButton {
            text: qsTranslate("PathDialog", "Cancel")
            objectName: "gitRemoteCancel"
            Layout.bottomMargin: Theme.dialogPadding - 4
            compactFace: true
            enabled: !sheet.repo.busy
            Layout.minimumWidth: 0
            onClicked: {
                if (sheet.adding && sheet.repo.remotes.length) {
                    sheet.adding = false
                    sheet.repo.prepareRemote("")
                } else sheet.close()
            }
        }
        ActionButton {
            objectName: sheet.adding ? "gitAddRemote" : "gitPublish"
            Layout.bottomMargin: Theme.dialogPadding - 4
            text: sheet.adding ? qsTr("Add remote") : sheet.publishing ? qsTr("Publish branch") : qsTr("Push")
            primary: true
            compactFace: true
            Layout.minimumWidth: 0
            Layout.maximumWidth: sheet.width * 0.50
            enabled: sheet.adding ? !sheet.repo.busy && !!name.text.trim() && !!address.text.trim() : sheet.canSend
            onClicked: {
                if (sheet.adding) {
                    sheet.saving = true
                    sheet.repo.addRemote(name.text.trim(), address.text.trim())
                } else sheet.repo.push()
            }
        }
        Item { Layout.preferredWidth: Theme.dialogPadding - parent.spacing }
    }
}
