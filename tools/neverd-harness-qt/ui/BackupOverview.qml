pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: page
    required property var backend
    property var report: ({})
    property var selected: []
    property var plan: ({})
    property var request: []
    property string notice: ""
    property bool failed: false
    readonly property var clients: report.clients || []
    readonly property var available: clients.filter(row => row.available)
    readonly property bool previewing: !!plan.revision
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
        report = backend.manageTools(["backup-overview"])
        limit.text = String(report.defaultRetention || "")
        failed = !report.clients
        notice = failed ? qsTranslate("neverd::harness::WorkspaceClient", "NeverD Harness CLI did not answer the request.") : ""
    }
    function review(choice) {
        const args = []
        for (const row of available)
            if (selected.includes(row.id)) args.push(row.id, row.revision)
        const result = backend.manageTools(["preview-backups", choice, ...args])
        if (result.registration !== "batch-preview") {
            refresh()
            failed = true
            notice = qsTranslate("ToolCenter", "Could not update backup history. Review the refreshed list and check the backup files.")
            return
        }
        failed = false
        if (!result.changes) {
            notice = qsTr("The selected clients already use this limit.")
            return
        }
        notice = ""
        request = ["apply-backups", choice, result.revision, ...args]
        plan = result
        list.ScrollBar.vertical.position = 0
    }
    function apply() {
        const result = backend.manageTools(request)
        refresh()
        if (!report.clients) return
        failed = result.registration !== "batch-applied"
        if (!failed)
            notice = qsTr("Clients updated: %1.").arg(result.updated)
        else if (result.registration === "batch-incomplete")
            notice = qsTr("Stopped after %1 updates. Check the remaining backup files.").arg(result.updated)
        else
            notice = qsTranslate("ToolCenter", "Could not update backup history. Review the refreshed list and check the backup files.")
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
            text: page.previewing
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
                    Layout.fillWidth: true
                    columns: width >= 500 ? 2 : 1
                    columnSpacing: Theme.spaceSmall
                    rowSpacing: Theme.spaceTiny
                    CheckField {
                        objectName: "selectBackup-" + row.info.id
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
                }
            }
        }
    }
}
