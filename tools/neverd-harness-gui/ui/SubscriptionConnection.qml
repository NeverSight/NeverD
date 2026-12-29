import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Only the device confirmation code crosses the workspace boundary. The
// account is staged until the user saves the surrounding settings sheet.
Item {
    id: connection
    implicitHeight: controls.implicitHeight
    required property var backend
    signal approved(var profile)
    readonly property var login: backend.subscriptionLogin || ({})
    readonly property string active: backend.modelSettings?.subscription || ""
    readonly property bool api: selector.currentIndex === 0
    readonly property bool go: selector.currentIndex === 2
    readonly property string provider: api ? "" : go ? "opencode-go" : "grok"
    readonly property string name: api ? qsTr("Custom API") : go ? "OpenCode Go" : "Grok"
    readonly property bool current: active === provider
    readonly property var stored: api ? backend.savedApiSettings : backend.savedSubscriptions?.[provider]
    property bool staged: false
    property bool draft: false
    // A separately installed, older CLI has no device-login action.
    visible: !!login.status
    readonly property bool pending: prompt.visible && !prompt.signOut
    readonly property bool waiting: pending && login.status === "waiting"
    readonly property bool failed: pending && login.status === "failed"

    function load() {
        selector.currentIndex = active === "opencode-go" ? 2 : active === "grok" ? 1 : 0
    }
    function reset() {
        if (prompt.visible) prompt.close()
        if (draft) backend.cancelSubscriptionLogin()
        draft = false
        staged = false
    }
    function stage(profile, fresh) {
        draft = fresh
        staged = true
        if (prompt.visible) prompt.close()
        approved(profile)
    }

    GridLayout {
        id: controls
        width: parent.width
        columns: actions.visible && width >= Math.max(480, Theme.baseMetrics.height * 25) ? 2 : 1
        columnSpacing: Theme.spaceSmall
        rowSpacing: Theme.spaceTiny

        ColumnLayout {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            spacing: Theme.spaceSmall
            FormLabel {
                id: title
                objectName: "subscriptionPlan"
                Layout.fillWidth: true
                text: connection.staged ? qsTr("Save to use %1.").arg(connection.name)
                    : connection.active ? qsTr("%1 subscription · %2")
                        .arg(connection.active === "grok" ? "Grok" : "OpenCode Go")
                        .arg(connection.active === "grok" ? "api.x.ai" : "opencode.ai")
                    : qsTr("API or subscription sign-in")
            }
            ChoiceField {
                id: selector
                objectName: "subscriptionSelector"
                visible: !connection.staged
                Accessible.name: title.text
                Layout.fillWidth: true
                model: [qsTr("Custom API") + " · URL + Key", "Grok · SuperGrok / X Premium", "OpenCode Go"]
                enabled: !connection.backend.credentialBusy
            }
        }
        RowLayout {
            id: actions
            visible: !connection.staged && !(connection.api && connection.current)
            Layout.fillWidth: false
            Layout.alignment: Qt.AlignBottom
            Layout.maximumWidth: connection.width
            spacing: Theme.spaceTiny
            ActionButton {
                objectName: "subscriptionSignIn"
                glyph: "link"
                text: connection.current ? qsTr("Sign in again")
                    : connection.stored ? qsTr("Switch") : qsTr("Sign in")
                wrapLabel: true
                enabled: !connection.backend.credentialBusy
                onClicked: {
                    if (connection.stored) {
                        connection.stage(connection.stored, false)
                        return
                    }
                    if (connection.api) return
                    prompt.signOut = false
                    prompt.open()
                    connection.backend.beginSubscriptionLogin(connection.provider)
                }
            }
            ActionButton {
                objectName: "subscriptionSignOut"
                visible: connection.current
                quiet: true
                wrapLabel: true
                text: qsTr("Sign out…")
                enabled: !connection.backend.credentialBusy
                onClicked: {
                    prompt.signOut = true
                    prompt.open()
                }
            }
        }
    }

    Connections {
        target: connection.pending ? connection.backend : null
        function onSubscriptionLoginChanged() {
            const state = connection.backend.subscriptionLogin
            if (state.provider && state.provider !== connection.provider) return
            if (state.status === "waiting") {
                connection.backend.openSubscriptionLogin()
            } else if (state.status === "approved") {
                connection.stage(state.settings, true)
            }
        }
    }

    SheetDialog {
        id: prompt
        objectName: "subscriptionPrompt"
        property bool signOut: false
        parent: connection.Overlay.overlay
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        width: Math.min(500, parent ? parent.width - 48 : 500)
        height: Math.min(implicitHeight, parent ? parent.height - 48 : implicitHeight)
        horizontalPadding: 0
        padding: Theme.spaceSmall
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        header: SheetHeading {
            glyph: "link"
            text: prompt.signOut ? qsTr("Sign out of %1?").arg(connection.name)
                                 : qsTr("Sign in with %1").arg(connection.name)
        }
        onClosed: {
            if (!signOut && !connection.draft) connection.backend.cancelSubscriptionLogin()
        }
        contentItem: FormScrollView {
            id: form
            ColumnLayout {
                width: form.availableWidth
                spacing: Theme.spaceSmall
                Label {
                    objectName: "subscriptionStatus"
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: prompt.signOut ? qsTr("This removes the saved login and restores the previous API settings.")
                          : connection.failed ? connection.login.message
                          : connection.waiting ? qsTr("Confirm this code at %1. Do not share it.").arg(connection.login.url)
                          : qsTr("Requesting a code from %1…").arg(connection.name)
                    color: connection.failed ? Theme.error : Theme.text
                    wrapMode: Text.Wrap
                }
                Label {
                    objectName: "openCodePlanNotice"
                    visible: connection.go && !prompt.signOut
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: qsTr("Choose a workspace with Go. If Use balance is on, excess usage may be charged to your balance.")
                    color: Theme.secondary
                    wrapMode: Text.Wrap
                }
                RowLayout {
                    visible: connection.waiting
                    Layout.fillWidth: true
                    spacing: Theme.spaceSmall
                    Field {
                        id: code
                        objectName: "subscriptionUserCode"
                        Accessible.name: qsTr("Confirmation code")
                        Layout.fillWidth: true
                        readOnly: true
                        text: connection.waiting ? connection.login.code : ""
                        horizontalAlignment: TextInput.AlignHCenter
                        font.weight: Font.DemiBold
                    }
                    ActionButton {
                        glyph: "copy"
                        hint: qsTr("Copy code")
                        onClicked: { code.selectAll(); code.copy() }
                    }
                }
            }
        }
        footer: RowLayout {
            spacing: Theme.spaceSmall
            Item { Layout.fillWidth: true }
            ActionButton {
                objectName: "subscriptionCancel"
                Layout.bottomMargin: Theme.dialogPadding
                Layout.rightMargin: proceed.visible ? 0 : Theme.dialogPadding
                text: qsTr("Cancel")
                onClicked: prompt.close()
            }
            ActionButton {
                id: proceed
                objectName: "subscriptionProceed"
                Layout.bottomMargin: Theme.dialogPadding
                Layout.rightMargin: Theme.dialogPadding
                Layout.maximumWidth: prompt.width * 0.55
                visible: prompt.signOut || connection.waiting || connection.failed
                primary: true
                wrapLabel: true
                text: prompt.signOut ? qsTr("Sign out") : connection.failed ? qsTr("Try again") : qsTr("Open browser")
                onClicked: {
                    if (prompt.signOut) {
                        prompt.close()
                        connection.backend.signOutSubscription(connection.provider)
                    } else if (connection.failed) connection.backend.beginSubscriptionLogin(connection.provider)
                    else connection.backend.openSubscriptionLogin()
                }
            }
        }
    }
}
