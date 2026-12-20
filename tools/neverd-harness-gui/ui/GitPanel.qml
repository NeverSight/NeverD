pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// No process runs as a side effect of reading a project. Opt in each time
// this editor workspace opens, before asking Git for even the first status.
ColumnLayout {
    id: panel
    required property string root
    required property var objects
    required property var dirtyPaths
    readonly property alias git: repo
    readonly property bool confirming: review.visible
    property bool trusted: false
    property bool saved: false
    readonly property MarkdownDocument types: MarkdownDocument {}
    signal showDiff(string path, string text)
    signal changed()
    spacing: Theme.spaceSmall

    function refresh() {
        if (trusted && !repo.busy) repo.refresh()
    }
    function compare(row) {
        if (!repo.busy && row.available) repo.showDiff(row.path, row.staged)
    }
    function stage(row) {
        if (!repo.busy && row.available && (row.staged || !dirtyPaths.includes(row.path)))
            repo.stage(row.path, !row.staged)
    }
    ProjectGit {
        id: repo
        objects: panel.objects
        onDiffReady: panel.showDiff(diffPath, diff || qsTr("No text changes."))
        onCommitted: {
            message.clear()
            panel.saved = true
        }
        onStatusChanged: panel.changed()
    }
    ColumnLayout {
        visible: !panel.trusted
        Layout.fillWidth: true
        spacing: Theme.spaceMedium
        Label {
            text: panel.root
            textFormat: Text.PlainText
            Layout.fillWidth: true
            color: Theme.text
            wrapMode: Text.WrapAnywhere
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: qsTr("Only open Git in a trusted repository. Local filters and hooks may run. Commits stay local.")
            color: Theme.secondary
        }
        ActionButton {
            objectName: "trustProjectGit"
            text: qsTr("Trust and open Git")
            compactFace: true
            Layout.maximumWidth: panel.width
            onClicked: {
                panel.trusted = true
                repo.trust(panel.root)
            }
        }
    }
    Item { visible: !panel.trusted; Layout.fillHeight: true }
    RowLayout {
        visible: panel.trusted
        Layout.fillWidth: true
        spacing: Theme.spaceSmall
        Icon { name: "git"; color: Theme.activityInk }
        Label {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            horizontalAlignment: Text.AlignLeft
            text: repo.busy ? qsTranslate("PathDialog", "Loading…") : repo.branch || "Git"
            textFormat: Text.PlainText
            font.weight: Font.Medium
            elide: Text.ElideMiddle
            color: Theme.text
            HoverHandler { id: branchHover }
            ThemedToolTip { visible: branchHover.hovered && parent.truncated; text: parent.text }
        }
        ActionButton {
            objectName: "refreshGit"
            glyph: "refresh"
            hint: qsTranslate("PathDialog", "Refresh")
            enabled: !repo.busy
            onClicked: panel.refresh()
        }
    }
    Field {
        id: message
        objectName: "commitMessage"
        visible: panel.trusted && !!repo.branch
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        enabled: !repo.busy
        placeholderText: qsTr("Commit message")
        Accessible.name: placeholderText
        onTextEdited: panel.saved = false
        onAccepted: if (reviewCommit.enabled) review.open()
    }
    ActionButton {
        id: reviewCommit
        objectName: "reviewCommit"
        visible: message.visible
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        text: qsTr("Review staged (%1)").arg(repo.staged.length)
        compactFace: true
        primary: enabled
        enabled: !repo.busy && repo.canCommit && !!message.text.trim()
        onClicked: review.open()
    }
    Label {
        visible: panel.trusted && !!text && !repo.busy
        objectName: "gitStatusNote"
        Layout.fillWidth: true
        font.pointSize: Theme.smallPointSize
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        maximumLineCount: 4
        elide: Text.ElideRight
        text: repo.problem || (repo.staged.length && !repo.canCommit ? qsTr("Protected files are staged. Review them outside Harness.")
              : panel.dirtyPaths.length ? qsTr("Git shows saved files only.")
              : panel.saved ? qsTr("Committed locally.") : "")
        color: repo.problem ? Theme.error : panel.saved ? Theme.resultInk : Theme.secondary
        HoverHandler { id: statusHover }
        ThemedToolTip { visible: statusHover.hovered && parent.truncated; text: parent.text }
    }
    ScrollList {
        id: changes
        objectName: "gitEntries"
        property bool hideStaged: false
        property bool hideWorking: false
        visible: panel.trusted
        Layout.fillWidth: true
        Layout.fillHeight: true
        clip: true
        enabled: !repo.busy
        model: {
            if (!panel.trusted) return []
            const result = []
            for (const stage of [true, false]) {
                const part = stage ? repo.staged : repo.changes
                if (!part.length) continue
                const collapsed = stage ? hideStaged : hideWorking
                result.push({header: (stage ? qsTr("Staged") : qsTr("Changes")) + "  ·  " + part.length,
                             staged: stage, collapsed})
                if (collapsed) continue
                for (const item of part) result.push({staged: stage, path: item.path, status: item.status, available: item.available})
            }
            return result
        }
        delegate: Item {
            id: row
            required property var modelData
            width: changes.width - changes.bar.width
            x: changes.LayoutMirroring.enabled ? changes.bar.width : 0
            height: Theme.navigationHeight
            readonly property bool header: !!modelData.header
            readonly property bool active: repo.diffPath === modelData.path && repo.diffStaged === modelData.staged
            ActionButton {
                objectName: row.modelData.staged ? "foldStaged" : "foldChanges"
                visible: row.header
                anchors.fill: parent
                glyph: row.modelData.collapsed ? "chevron_right" : "chevron_down"
                glyphColor: Theme.quiet
                clipGlyph: Theme.clipsGlyph(this, changes)
                font.pointSize: Theme.smallPointSize
                font.weight: Font.Medium
                text: row.modelData.header || ""
                onClicked: {
                    if (row.modelData.staged) changes.hideStaged = !changes.hideStaged
                    else changes.hideWorking = !changes.hideWorking
                }
            }
            Rectangle {
                anchors.fill: parent
                visible: !row.header
                color: row.active ? Theme.rowSelected : hover.hovered ? Theme.hover : "transparent"
                radius: Theme.controlRadius
                HoverHandler { id: hover }
                RowLayout {
                    anchors.fill: parent
                    spacing: Theme.spaceTiny
                    ActionButton {
                        id: compare
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.minimumWidth: 0
                        objectName: (row.modelData.staged ? "stagedDiff:" : "workingDiff:") + text
                        glyph: Theme.fileGlyph(panel.types.fileLanguage(text, ""))
                        glyphColor: row.active ? (Theme.highContrast ? Theme.rowSelectedText : Theme.fileInk(glyph))
                                               : Theme.secondary
                        text: row.modelData.path || ""
                        hint: row.modelData.available ? qsTr("View diff") + " · " + text
                                                       : qsTr("Protected or unsupported file") + " · " + text
                        elideMode: Text.ElideMiddle
                        clipGlyph: Theme.clipsGlyph(compare, changes)
                        onClicked: panel.compare(row.modelData)
                    }
                    Label {
                        text: row.modelData.status || ""
                        textFormat: Text.PlainText
                        color: !row.modelData.available ? Theme.quiet : text === "D" ? Theme.error
                             : text === "M" ? Theme.attention : Theme.resultInk
                        font.family: "JetBrains Mono NL"
                        font.pointSize: Theme.smallPointSize
                    }
                    ActionButton {
                        objectName: (row.modelData.staged ? "unstage:" : "stage:") + (row.modelData.path || "")
                        Layout.fillHeight: true
                        enabled: !!row.modelData.available && (row.modelData.staged || !panel.dirtyPaths.includes(row.modelData.path))
                        glyph: row.modelData.staged ? "remove" : "plus"
                        clipGlyph: Theme.clipsGlyph(this, changes)
                        hint: row.modelData.staged ? qsTr("Unstage file") : qsTr("Stage file")
                        onClicked: panel.stage(row.modelData)
                    }
                }
            }
        }
        PaneHint {
            anchors.centerIn: parent
            width: parent.width
            visible: !repo.busy && !repo.problem && changes.count === 0
            glyph: "check"
            text: qsTr("Working tree clean")
        }
    }

    Dialog {
        id: review
        objectName: "commitReview"
        parent: Overlay.overlay
        anchors.centerIn: parent
        implicitWidth: 540
        width: Math.min(implicitWidth, parent.width - 48)
        modal: true
        focus: true
        padding: Theme.dialogPadding
        topPadding: Theme.spaceSmall
        closePolicy: Popup.CloseOnEscape
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        header: SheetHeading {
            glyph: "commit"
            text: qsTr("Commit to %1").arg(repo.branch)
        }
        contentItem: ColumnLayout {
            spacing: Theme.spaceSmall
            Label {
                Layout.fillWidth: true
                text: message.text
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
                color: Theme.text
            }
            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: qsTr("Only staged changes will be committed. Nothing will be pushed.")
                color: Theme.secondary
                wrapMode: Text.Wrap
            }
            ScrollList {
                id: stagedFiles
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(review.parent.height * 0.32, count * Theme.navigationHeight)
                clip: true
                model: repo.staged
                delegate: ActionButton {
                    required property var modelData
                    width: stagedFiles.width - stagedFiles.bar.width
                    clipGlyph: Theme.clipsGlyph(this, stagedFiles)
                    height: Theme.navigationHeight
                    text: modelData.path
                    glyph: "diff"
                    hint: qsTr("View diff") + " · " + text
                    elideMode: Text.ElideMiddle
                    onClicked: {
                        review.close()
                        repo.showDiff(modelData.path, true)
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Item { Layout.fillWidth: true }
                ActionButton {
                    text: qsTranslate("PathDialog", "Cancel"); compactFace: true
                    onClicked: review.close()
                }
                ActionButton {
                    objectName: "commitStaged"
                    text: qsTr("Commit staged")
                    primary: true; compactFace: true
                    enabled: reviewCommit.enabled
                    onClicked: {
                        review.close()
                        repo.commit(message.text)
                    }
                }
            }
        }
    }
}
