pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: page
    required property var backend
    required property var versionLabel
    required property var operationLabel
    property var report: ({})
    property var selected: []
    property var choices: ({})
    property var outcomes: ({})
    property bool history: false
    property bool protecting: false
    property bool managingKeys: false
    readonly property bool canConfirm: !encryptionRequest && (!managingKeys || keys.ready)
    readonly property string confirmText: managingKeys ? keys.confirmation : qsTranslate("ToolCenter", "Encrypt backups")
    property int encryptionRequest: 0
    property var undoSelection: []
    readonly property var batches: report.batches || []
    readonly property var batch: batches[batchPicker.currentIndex] || ({})
    readonly property var undoCandidates: (batch.clients || [])
        .filter(row => row.registration === "restored" && !row.undone).map(row => row.id)
    readonly property bool browsing: !previewing && !history && !protecting
    property var plan: ({})
    property var request: []
    property string notice: ""
    property bool failed: false
    readonly property var clients: report.clients || []
    readonly property var available: clients.filter(row => row.available)
    readonly property bool previewing: !!plan.revision
    readonly property bool restoring: !!plan.restore
    readonly property bool canRestore: !report.historyUnavailable && available.some(row => row.count > 0 && selected.includes(row.id))
    readonly property bool canClean: available.some(row => row.count > 1 && selected.includes(row.id))
    spacing: Theme.spaceSmall

    function sizeText(bytes) {
        const units = ["B", "KiB", "MiB", "GiB"]
        let unit = 0
        while (bytes >= 1024 && unit < units.length - 1) {
            bytes /= 1024
            ++unit
        }
        return bytes.toLocaleString(Qt.locale(), "f", unit ? 1 : 0) + " " + units[unit]
    }
    function cancel() {
        if (managingKeys) keys.reset()
        managingKeys = false
        protecting = false
        plan = ({})
        request = []
        list.scrollToStart()
    }
    function showHistory(show) {
        history = show
        notice = ""
        outcomes = ({})
        list.scrollToStart()
        if (show) {
            selectBatch()
            batchPicker.forceActiveFocus()
        }
    }
    function selectBatch() {
        undoSelection = undoCandidates
        list.scrollToStart()
    }
    function encrypt() {
        if (!canConfirm) return
        const result = backend.manageTools(managingKeys ? keys.request() : ["encrypt-backups"])
        encryptionRequest = result.requestId || 0
        if (!encryptionRequest) finishEncryption(result)
    }
    Connections {
        target: page.backend
        function onBackupEncryptionFinished(requestId, result) {
            if (page.encryptionRequest === requestId) page.finishEncryption(result)
        }
    }
    function finishEncryption(result) {
        encryptionRequest = 0
        if (managingKeys) {
            if (result.registration === "import-preview") {
                keys.preview = result
                return
            }
            const status = result.registration
            if (report.locked && status !== "key-recovered")
                cancel()
            else
                refresh()
            if (!report.clients) return
            failed = !["key-created", "key-recovered", "rotated", "exported", "imported"].includes(status)
            notice = status === "imported" ? qsTr("Histories imported: %1. Preview a restore to change a gateway.").arg(result.updated)
                : status === "import-incomplete" ? qsTr("Imported %1 histories before stopping. Preview again to continue.").arg(result.updated)
                : status === "exported" ? qsTr("Encrypted backups exported. Transfer the recovery key separately.")
                : report.rotating ? qsTr("Rotation interrupted. Resume it in Keys and transfer.")
                : failed ? qsTr("Operation blocked. Check the key, backup folder and permissions. Use a new destination when saving.")
                : qsTr("Backup key updated. Keep your recovery file safe.")
            return
        }
        cancel()
        if (result.clients) refresh(result)
        if (result.historyUnavailable) return
        failed = result.registration !== "encrypted"
        notice = failed ? qsTr("Encryption incomplete. Check the system credential store and backup files, then retry.")
                        : qsTr("Current profiles’ backups are encrypted.")
    }
    function refresh(updated) {
        cancel()
        history = false
        undoSelection = []
        selected = []
        choices = ({})
        outcomes = ({})
        report = updated || backend.manageTools(["backup-overview"])
        batchPicker.currentIndex = batches.length ? 0 : -1
        limit.text = String(report.defaultRetention || "")
        failed = !report.clients || !!report.historyUnavailable || !!report.locked || !!report.rotating
        notice = report.rotating ? qsTr("Rotation interrupted. Resume it in Keys and transfer.")
            : report.locked ? qsTr("Backups locked. Unlock the system credential store and refresh.")
            : report.historyUnavailable ? qsTr("Restore history is unavailable. Check the history file.")
            : failed ? qsTranslate("neverd::harness::WorkspaceClient", "NeverD Harness CLI did not answer the request.") : ""
    }
    function review(choice) {
        const args = []
        if (choice === "undo") {
            if (!undoSelection.length) return
            args.push(batch.id, ...undoSelection)
        } else {
            for (const row of available) {
                if (!selected.includes(row.id)) continue
                if (choice === "restore") {
                    if (row.count) args.push(row.id, row.path, row.versions[choices[row.id] || 0].id)
                } else {
                    args.push(row.id, row.revision)
                }
            }
        }
        const result = backend.manageTools(["preview-backups", choice, ...args])
        if (result.registration !== "batch-preview") {
            refresh()
            failed = true
            notice = qsTranslate("ToolCenter", "Could not update backup history. Review the refreshed list and check the backup files.")
            return
        }
        failed = false
        outcomes = ({})
        if (!result.restore && !result.changes) {
            notice = qsTr("The selected clients already use this limit.")
            return
        }
        notice = ""
        request = ["apply-backups", choice, ...(result.undo ? [batch.id] : []), result.revision,
            ...(result.restore ? result.decisions : args)]
        plan = result
        list.scrollToStart()
    }
    function apply() {
        const result = backend.manageTools(request)
        refresh()
        if (!report.clients) return
        failed = result.registration !== "batch-applied"
        if (!failed && result.restore) {
            const statuses = {}
            for (const row of result.clients)
                statuses[row.id] = result.undo && row.registration === "restored" ? "undone" : row.registration
            outcomes = statuses
            failed = result.failed > 0
            notice = summary(result)
            if (result.updated)
                notice += "\n" + (result.undo ? qsTr("Restart the affected clients.") : qsTr("Restart the restored clients."))
            if (result.historyUnavailable) {
                failed = true
                notice += "\n" + qsTr("Could not save restore history. Check individual backups.")
            }
        } else if (!failed)
            notice = qsTr("Clients updated: %1.").arg(result.updated)
        else if (result.registration === "batch-incomplete")
            notice = qsTr("Stopped after %1 updates. Check the remaining backup files.").arg(result.updated)
        else
            notice = qsTranslate("ToolCenter", "Could not update backup history. Review the refreshed list and check the backup files.")
    }
    function summary(item) {
        const counts = item.undo ? qsTr("Undone: %1 · Unchanged: %2 · Skipped: %3 · Failed: %4")
            : qsTr("Restored: %1 · Unchanged: %2 · Skipped: %3 · Failed: %4")
        return counts.arg(item.updated).arg(item.unchanged).arg(item.skipped).arg(item.failed)
    }
    function restoreStatus(status, info) {
        switch (status) {
        case "": return ""
        case "preview": return operationLabel(info.operation)
        case "restored": return qsTr("Restored")
        case "undone": return qsTr("Undone")
        case "not-run": return qsTr("Not run")
        case "uncertain": return qsTr("Unconfirmed · check current settings")
        case "superseded": return qsTr("Skipped: backup missing or superseded.")
        case "unchanged": return qsTr("No changes")
        case "history-retained":
            return qsTranslate("ToolCenter", "%1: settings changed, but the oldest backup could not be deleted. Restart the client.").arg(info.title)
        case "failed":
        case "unavailable":
        case "backup-failed": return qsTr("Restore failed. Check permissions and backups.")
        default: return qsTr("Skipped: conflict or changed file.")
        }
    }

    ChoiceField {
        id: batchPicker
        objectName: "restoreBatchPicker"
        Layout.fillWidth: true
        visible: page.history
        enabled: !page.previewing
        Accessible.name: qsTranslate("ToolCenter", "Restore history")
        model: page.batches.map((b, i) => (i + 1) + "/" + page.batches.length + " · "
            + Qt.formatDateTime(new Date(b.created), "yyyy-MM-dd hh:mm:ss.zzz")
            + " · " + b.clients.filter(c => c.registration === "restored").map(c => c.title).join(", "))
        onActivated: page.selectBatch()
    }
    GridLayout {
        id: totals
        Layout.fillWidth: true
        visible: !page.protecting
        // The collapsed grid is only as wide as its two tools. Decide
        // whether to unfold using the space the page actually offers.
        columns: !page.browsing || page.width >= totalsText.implicitWidth
                 + historyButton.implicitWidth + refreshButton.implicitWidth + 2 * columnSpacing ? 3 : 2
        columnSpacing: Theme.spaceSmall; rowSpacing: Theme.spaceTiny
        Label {
            id: totalsText
            objectName: "backupTotals"
            Layout.columnSpan: page.previewing || page.history ? 3 : totals.columns === 2 ? 2 : 1
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.text
            font.weight: Font.Medium
            text: page.plan.restore
                ? qsTr("Ready: %1 · Unchanged: %2 · Skipped: %3").arg(page.plan.changes).arg(page.plan.unchanged).arg(page.plan.skipped)
                : page.plan.revision
                ? qsTr("Backups to delete: %1 · Estimated space freed: %2").arg(page.plan.deleted).arg(page.sizeText(page.plan.freedBytes))
                : page.history ? page.summary(page.batch)
                : qsTr("Backups: %1 · %2 · Selected: %3").arg(page.report.count || 0).arg(page.sizeText(page.report.bytes || 0)).arg(page.selected.length)
        }
        ActionButton {
            id: historyButton
            objectName: "restoreHistory"
            glyph: "clock"
            visible: page.browsing
            enabled: page.batches.length > 0 && !page.report.locked && !page.report.rotating
            text: qsTranslate("ToolCenter", "Restore history")
            onClicked: page.showHistory(true)
        }
        ActionButton {
            id: refreshButton
            objectName: "refreshBackupOverview"
            Layout.alignment: Qt.AlignRight
            visible: page.browsing
            glyph: "refresh"; text: qsTranslate("ToolCenter", "Refresh")
            onClicked: page.refresh()
        }
    }
    Label {
        Layout.fillWidth: true
        visible: page.protecting && !page.managingKeys
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Theme.text
        text: qsTr("Encrypt existing backups for current profiles and all new backups with a system-stored key. Losing the key makes them unreadable. Client settings will not change.")
    }
    Label {
        Layout.fillWidth: true
        visible: !!page.encryptionRequest
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Theme.secondary
        text: qsTranslate("neverd::harness::HarnessController", "Accessing the system credential store.")
    }
    Label {
        objectName: "interruptedBatch"
        textFormat: Text.PlainText
        Layout.fillWidth: true
        visible: !page.previewing && !page.protecting && (page.history ? !!page.batch.interrupted
            : page.batches.some(item => item.interrupted))
        wrapMode: Text.Wrap
        color: Theme.secondary
        text: qsTr("Interrupted batch detected. Check restore history. No client edits were replayed.")
    }
    BackupKeys {
        id: keys
        // The scrolling form supplies its own dialog insets and bar gutter.
        Layout.leftMargin: -Theme.dialogPadding
        Layout.rightMargin: -Theme.dialogPadding
        Layout.fillWidth: true
        Layout.fillHeight: true
        visible: page.managingKeys
        enabled: !page.encryptionRequest
        backend: page.backend
        report: page.report
    }
    GridLayout {
        Layout.fillWidth: true
        visible: page.browsing
        columns: page.width >= encryptButton.implicitWidth + keysButton.implicitWidth + columnSpacing ? 2 : 1
        columnSpacing: Theme.spaceSmall
        ActionButton {
            id: encryptButton
            objectName: "encryptBackups"
            compactFace: true
            enabled: !!page.report.clients && !page.report.locked && !page.report.rotating
            text: page.report.encrypted ? qsTr("Verify encryption…") : qsTr("Encrypt backups…")
            onClicked: page.protecting = true
        }
        ActionButton {
            id: keysButton
            objectName: "manageBackupKeys"
            compactFace: true
            visible: !!page.report.encrypted
            text: qsTranslate("BackupKeys", "Keys and transfer")
            onClicked: {
                page.managingKeys = true
                page.protecting = true
                keys.start()
            }
        }
    }
    CheckField {
        objectName: "selectAllUndo"
        visible: page.history && !page.previewing && page.undoCandidates.length > 1
        Layout.fillWidth: true
        text: qsTr("Select all") + " · " + page.undoSelection.length + "/" + page.undoCandidates.length
        checked: page.undoSelection.length === page.undoCandidates.length
        onToggled: page.undoSelection = checked ? page.undoCandidates : []
    }
    RowLayout {
        Layout.fillWidth: true
        visible: page.browsing
        CheckField {
            objectName: "selectAllBackups"
            Layout.fillWidth: true
            text: qsTr("Select all")
            enabled: page.available.length > 0
            checked: enabled && page.selected.length === page.available.length
            onToggled: page.selected = checked ? page.available.map(row => row.id) : []
        }
        Field {
            id: limit
            objectName: "batchRetention"
            Layout.preferredWidth: 60
            Accessible.name: qsTranslate("ToolCenter", "Backups to keep (1–%1)").arg(page.report.maxRetention || "")
            inputMethodHints: Qt.ImhDigitsOnly
            validator: IntValidator { bottom: 1; top: page.report.maxRetention || 1 }
        }
        ActionButton {
            objectName: "previewRetention"
            compactFace: true
            text: qsTr("Set limit…")
            hint: limit.Accessible.name
            enabled: page.selected.length > 0 && limit.acceptableInput
            onClicked: page.review(String(Number(limit.text)))
        }
    }
    Label {
        objectName: "backupBatchNotice"
        Layout.fillWidth: true
        visible: !!text && !page.protecting
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: page.failed ? Theme.error : Theme.secondary
        text: page.previewing && page.plan.deleted
            ? qsTranslate("ToolCenter", "This cannot be undone. Client settings will not change.") : page.notice
    }
    Item { visible: page.protecting && !page.managingKeys; Layout.fillHeight: true }
    ScrollPane {
        id: list
        visible: !page.protecting
        Layout.fillWidth: true; Layout.fillHeight: true
        contentWidth: availableWidth
        clip: true
        ColumnLayout {
            width: list.availableWidth
            spacing: Theme.spaceMedium
            Repeater {
                model: page.history && !page.previewing ? page.batch.clients : []
                delegate: CheckField {
                    required property var modelData
                    objectName: "undoClient-" + modelData.id
                    Layout.fillWidth: true
                    enabled: modelData.registration === "restored" && !modelData.undone
                    checked: page.undoSelection.includes(modelData.id)
                    onToggled: page.undoSelection = checked ? page.undoSelection.concat([modelData.id])
                        : page.undoSelection.filter(id => id !== modelData.id)
                    text: {
                        const action = modelData.action === "connect" ? qsTr("Gateway added")
                            : modelData.action === "disconnect" ? qsTr("Gateway removed")
                            : page.restoreStatus(modelData.registration, modelData)
                        return modelData.title + " · " + action + (modelData.undone
                            ? " · " + qsTr("Undone") + " · " + Qt.formatDateTime(new Date(modelData.undone), "yyyy-MM-dd hh:mm:ss")
                            : "")
                    }
                }
            }
            Repeater {
                model: page.previewing ? page.plan.clients : page.history ? [] : page.clients
                delegate: GridLayout {
                    id: row
                    required property var modelData
                    readonly property var info: modelData
                    readonly property bool reviewing: !!info.versionId
                    readonly property string status: info.registration || page.outcomes[info.id] || ""
                    Layout.fillWidth: true
                    columns: width >= 500 ? 2 : 1
                    columnSpacing: Theme.spaceSmall
                    rowSpacing: Theme.spaceTiny
                    CheckField {
                        objectName: "selectBackup-" + row.info.id
                        visible: !row.reviewing
                        Layout.fillWidth: true
                        Layout.preferredWidth: 200
                        text: row.info.title
                        enabled: !page.previewing && !!row.info.available
                        checked: page.selected.includes(row.info.id)
                        onToggled: page.selected = checked ? page.selected.concat([row.info.id])
                            : page.selected.filter(id => id !== row.info.id)
                    }
                    Label {
                        objectName: "backupStats-" + row.info.id
                        visible: !row.reviewing
                        Layout.preferredWidth: 330
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: row.info.available ? Theme.secondary : Theme.error
                        text: {
                            const item = row.info
                            if (!item.available) return qsTr("Unavailable · excluded from totals")
                            if (page.previewing) {
                                if (!item.changed) return qsTr("No changes")
                                return qsTr("Keep: %1 · Delete: %2 · Limit: %3 → %4")
                                    .arg(item.remaining).arg(item.count - item.remaining).arg(item.retention).arg(item.newRetention)
                                    + (item.freedBytes ? " · " + page.sizeText(item.freedBytes) : "")
                            }
                            return qsTr("Backups: %1 · %2 · Limit: %3").arg(item.count).arg(page.sizeText(item.bytes)).arg(item.retention)
                                + "\n" + qsTr("Latest: %1").arg(item.latest ? Qt.formatDateTime(new Date(item.latest), "yyyy-MM-dd hh:mm:ss") : "—")
                        }
                    }
                    ChoiceField {
                        objectName: "restoreVersion-" + row.info.id
                        Layout.columnSpan: row.columns
                        Layout.fillWidth: true
                        visible: !page.previewing && page.selected.includes(row.info.id) && count > 0
                        Accessible.name: qsTranslate("ToolCenter", "Backup history") + " · " + row.info.title
                        model: (row.info.versions || []).map((v, i) => page.versionLabel(row.info.versions, i))
                        currentIndex: count ? page.choices[row.info.id] || 0 : -1
                        onActivated: index => page.choices[row.info.id] = index
                    }
                    Label {
                        Layout.columnSpan: row.columns
                        Layout.fillWidth: true
                        visible: row.reviewing
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: Theme.text
                        font.weight: Font.Medium
                        text: {
                            if (!row.reviewing) return ""
                            const versions = page.clients.find(item => item.id === row.info.id)?.versions || []
                            const index = versions.findIndex(v => v.id === row.info.versionId)
                            return row.info.title + (index < 0 ? "" : " · " + page.versionLabel(versions, index))
                                + "\n" + row.info.path
                        }
                    }
                    Label {
                        objectName: "restoreStatus-" + row.info.id
                        Layout.columnSpan: row.columns
                        Layout.fillWidth: true
                        visible: !!row.status
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: ["preview", "restored", "undone", "unchanged"].includes(row.status) ? Theme.secondary : Theme.error
                        text: page.restoreStatus(row.status, row.info)
                    }
                    Label {
                        objectName: "batchDiff-" + row.info.id
                        Layout.columnSpan: row.columns
                        Layout.fillWidth: true
                        visible: !!row.info.diff
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAnywhere
                        color: Theme.text
                        padding: Theme.spaceSmall
                        font.family: "JetBrains Mono NL"
                        text: row.info.diff || ""
                        background: Rectangle { color: Theme.toolPaper; radius: Theme.controlRadius }
                    }
                }
            }
        }
    }
}
