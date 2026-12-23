pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// The workspace opens the selected files. QML only handles their paths.
FormScrollView {
    id: keys
    required property var backend
    required property var report
    property var preview: ({})
    readonly property var choices: {
        if (report.locked) return [{ id: "recover-backups", name: qsTr("Recover access") }]
        if (report.rotating) return [{ id: "resume-rotation", name: qsTr("Resume rotation") }]
        const options = [
            { id: "create-backup-key", name: qsTr("Create recovery key") },
            { id: "rotate-backups", name: qsTr("Rotate encryption key") }
        ]
        if (report.recovery)
            options.push({ id: "export-backups", name: qsTr("Export encrypted backups") })
        options.push({ id: "preview-import", name: qsTr("Import from another device") })
        return options
    }
    readonly property string action: choices[picker.currentIndex]?.id || ""
    readonly property bool importing: action === "preview-import"
    readonly property bool exporting: action === "export-backups"
    readonly property bool issuing: action === "create-backup-key" || action === "rotate-backups"
    readonly property bool ready: !!action && (!report.locked || !!report.recovery)
        && (action === "resume-rotation" || exporting || !!keyPath.text.trim())
        && (!(importing || exporting) || !!folderPath.text.trim())
        && (!preview.revision || preview.available > 0)
    readonly property string confirmation: importing
        ? (preview.revision ? qsTr("Import") : qsTr("Preview import"))
        : qsTranslate("ToolCenter", "Apply changes")
    horizontalPadding: 0

    function reset() {
        preview = ({})
        keyPath.clear()
        folderPath.clear()
        scrollToStart()
    }
    function start() {
        picker.currentIndex = 0
        reset()
        picker.forceActiveFocus()
    }
    function request() {
        if (importing) return preview.revision
            ? ["import-backups", folderPath.text, keyPath.text, preview.revision]
            : ["preview-import", folderPath.text, keyPath.text]
        if (action === "resume-rotation") return [action]
        return [action, exporting ? folderPath.text : keyPath.text]
    }

    PathDialog {
        id: keyDialog
        objectName: "backupKeyDialog"
        title: keyPath.Accessible.name
        fileMode: keys.issuing ? PathDialog.SaveFile : PathDialog.OpenFile
        defaultSuffix: "ndkey"
        onAccepted: keyPath.text = keys.backend.pathFromUrl(selectedFile.toString())
    }
    PathDialog {
        fileMode: PathDialog.Folder
        id: folderDialog
        objectName: "backupFolderDialog"
        title: folderPath.Accessible.name
        onAccepted: folderPath.text = keys.backend.pathFromUrl(selectedFolder.toString())
    }
    ColumnLayout {
        width: keys.availableWidth
        spacing: Theme.spaceSmall
        ChoiceField {
            id: picker
            objectName: "backupKeyAction"
            Accessible.name: qsTr("Keys and transfer")
            Layout.fillWidth: true
            model: keys.choices.map(option => option.name)
            onActivated: keys.reset()
        }
        Label {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.text
            text: {
                if (keys.issuing)
                    return (keys.action === "rotate-backups"
                        ? qsTr("Re-encrypt all backup histories. The old recovery key will no longer unlock them.")
                        : qsTr("Create or replace the recovery key for this device."))
                        + "\n" + qsTr("Choose a new .ndkey file outside the Harness data directory. Keep it separate and private. Anyone with both files and key can read the backups.")
                if (keys.exporting)
                    return qsTr("Create a new client-backups folder in the selected directory. Transfer your recovery key separately.")
                if (keys.importing)
                    return qsTr("Select the client-backups folder and its recovery key. Existing histories are skipped. Import does not change client settings.")
                if (keys.action === "resume-rotation")
                    return qsTr("Finish the interrupted rotation using the new key. Already converted backups are kept.")
                return keys.report.recovery
                    ? qsTr("Use the matching recovery file to save a fresh system credential. Client settings will not change.")
                    : qsTr("No recovery key was set up before access was lost.")
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: keys.importing || keys.exporting
            Field {
                id: folderPath
                objectName: "backupFolderPath"
                Accessible.name: keys.importing ? "client-backups" : qsTr("Destination folder")
                placeholderText: Accessible.name
                Layout.fillWidth: true
                onTextChanged: keys.preview = ({})
            }
            ActionButton {
                id: chooseFolder
                Layout.preferredWidth: keys.importing ? Math.max(implicitWidth, chooseKey.implicitWidth) : implicitWidth
                glyph: "open"; glyphColor: Theme.folderInk
                text: qsTr("Choose folder…")
                objectName: "chooseBackupFolder"
                onClicked: folderDialog.open()
            }
        }
        RowLayout {
            Layout.fillWidth: true
            visible: keys.issuing || keys.importing || (!!keys.report.locked && !!keys.report.recovery)
            Field {
                id: keyPath
                objectName: "backupKeyPath"
                Accessible.name: qsTr("Recovery key file")
                placeholderText: Accessible.name + " (.ndkey)"
                Layout.fillWidth: true
                onTextChanged: keys.preview = ({})
            }
            ActionButton {
                id: chooseKey
                Layout.preferredWidth: keys.importing ? Math.max(implicitWidth, chooseFolder.implicitWidth) : implicitWidth
                glyph: "file"; glyphColor: Theme.chrome("IconFile")
                text: qsTr("Choose key file…")
                objectName: "chooseBackupKey"
                onClicked: keyDialog.open()
            }
        }
        Label {
            Layout.fillWidth: true
            visible: !!keys.preview.revision && !keys.preview.available
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.secondary
            text: qsTr("No new histories to import.")
        }
        Repeater {
            model: keys.preview.rows || []
            delegate: Label {
                required property var modelData
                objectName: "backupImport-" + modelData.title
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: modelData.available ? Theme.text : Theme.secondary
                text: modelData.title + " · " + (modelData.available
                    ? qsTr("Versions to import: %1").arg(modelData.count)
                    : qsTr("Skipped: local history or unavailable profile"))
            }
        }
    }
}
