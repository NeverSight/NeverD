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
    property var plan: ({})
    property var request: []
    property string notice: ""
    property bool failed: false
    readonly property var clients: report.clients || []
    readonly property var available: clients.filter(row => row.available)
    readonly property bool previewing: !!plan.revision
    readonly property bool restoring: !!plan.restore
    readonly property bool canRestore: available.some(row => row.count > 0 && selected.includes(row.id))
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
        plan = ({})
        request = []
        list.ScrollBar.vertical.position = 0
    }
    function refresh() {
        cancel()
        selected = []
        choices = ({})
        outcomes = ({})
        report = backend.manageTools(["backup-overview"])
        limit.text = String(report.defaultRetention || "")
        failed = !report.clients
        notice = failed ? qsTranslate("neverd::harness::WorkspaceClient", "NeverD Harness CLI did not answer the request.") : ""
    }
    function review(choice) {
        const args = []
        for (const row of available) {
            if (!selected.includes(row.id)) continue
            if (choice === "restore") {
                if (row.count) args.push(row.id, row.path, row.versions[choices[row.id] || 0].id)
            } else {
                args.push(row.id, row.revision)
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
        request = ["apply-backups", choice, result.revision, ...(result.restore ? result.decisions : args)]
        plan = result
        list.ScrollBar.vertical.position = 0
    }
    function apply() {
        const result = backend.manageTools(request)
        refresh()
        if (!report.clients) return
        failed = result.registration !== "batch-applied"
        if (!failed && result.restore) {
            const statuses = {}
            for (const row of result.clients) statuses[row.id] = row.registration
            outcomes = statuses
            failed = result.failed > 0
            notice = qsTr("Restored: %1 · Unchanged: %2 · Skipped: %3 · Failed: %4")
                .arg(result.updated).arg(result.unchanged).arg(result.skipped).arg(result.failed)
            if (result.updated) notice += "\n" + qsTr("Restart the restored clients.")
        } else if (!failed)
            notice = qsTr("Clients updated: %1.").arg(result.updated)
        else if (result.registration === "batch-incomplete")
            notice = qsTr("Stopped after %1 updates. Check the remaining backup files.").arg(result.updated)
        else
            notice = qsTranslate("ToolCenter", "Could not update backup history. Review the refreshed list and check the backup files.")
    }
    function restoreStatus(status, info) {
        switch (status) {
        case "": return ""
        case "preview": return operationLabel(info.operation)
        case "restored": return qsTr("Restored")
        case "unchanged": return qsTr("No changes")
        case "history-retained":
            return qsTranslate("ToolCenter", "%1: settings changed, but the oldest backup could not be deleted. Restart the client.").arg(info.title)
        case "unavailable":
        case "backup-failed": return qsTr("Restore failed. Check permissions and backups.")
        default: return qsTr("Skipped: conflict or changed file.")
        }
    }

    RowLayout {
        Layout.fillWidth: true
        Label {
            objectName: "backupTotals"
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.text
            font.weight: Font.Medium
            text: page.plan.restore
                ? qsTr("Ready: %1 · Unchanged: %2 · Skipped: %3").arg(page.plan.changes).arg(page.plan.unchanged).arg(page.plan.skipped)
                : page.plan.revision
                ? qsTr("Backups to delete: %1 · Estimated space freed: %2").arg(page.plan.deleted).arg(page.sizeText(page.plan.freedBytes))
                : qsTr("Backups: %1 · %2 · Selected: %3").arg(page.report.count || 0).arg(page.sizeText(page.report.bytes || 0)).arg(page.selected.length)
        }
        ActionButton {
            objectName: "refreshBackupOverview"
            visible: !page.previewing
            glyph: "refresh"; text: qsTranslate("ToolCenter", "Refresh")
            onClicked: page.refresh()
        }
    }
    RowLayout {
        Layout.fillWidth: true
        visible: !page.previewing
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
            text: qsTr("Set limit…")
            hint: limit.Accessible.name
            enabled: page.selected.length > 0 && limit.acceptableInput
            onClicked: page.review(String(Number(limit.text)))
        }
    }
    Label {
        objectName: "backupBatchNotice"
        Layout.fillWidth: true
        visible: !!text
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: page.failed ? Theme.error : Theme.secondary
        text: page.previewing && page.plan.deleted
            ? qsTranslate("ToolCenter", "This cannot be undone. Client settings will not change.") : page.notice
    }
    ScrollView {
        id: list
        Layout.fillWidth: true; Layout.fillHeight: true
        contentWidth: availableWidth
        clip: true
        ScrollBar.vertical: ThemedScrollBar {}
        ColumnLayout {
            width: list.availableWidth - Theme.spaceMedium
            spacing: Theme.spaceMedium
            Repeater {
                model: page.previewing ? page.plan.clients : page.clients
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
                            const versions = page.clients.find(item => item.id === row.info.id).versions
                            const index = versions.findIndex(v => v.id === row.info.versionId)
                            return row.info.title + " · " + page.versionLabel(versions, index) + "\n" + row.info.path
                        }
                    }
                    Label {
                        objectName: "restoreStatus-" + row.info.id
                        Layout.columnSpan: row.columns
                        Layout.fillWidth: true
                        visible: !!row.status
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        color: ["preview", "restored", "unchanged"].includes(row.status) ? Theme.secondary : Theme.error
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
                        background: Rectangle { color: Theme.content; radius: Theme.controlRadius }
                    }
                }
            }
        }
    }
}
