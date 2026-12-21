pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Inspect one revision at a time. Selecting a file opens its historical
// patch in the same reader as a working change, never the checkout.
Dialog {
    id: sheet
    required property ProjectGit repo
    readonly property bool stacked: availableWidth < Theme.baseMetrics.height * 32
    readonly property MarkdownDocument types: MarkdownDocument {}
    objectName: "gitHistoryDialog"
    parent: Overlay.overlay
    anchors.centerIn: parent
    focus: true
    modal: true
    closePolicy: Popup.CloseOnEscape
    implicitWidth: 840
    width: Math.min(implicitWidth, parent.width - 48)
    // Keep the divider and file panel still when selecting another commit.
    // A short history can use a smaller sheet; paging keeps the full height.
    implicitHeight: stacked || repo.historyPage || repo.history.length > 4 ? 578 : 394
    height: Math.min(implicitHeight, parent.height - 48)
    padding: Theme.dialogPadding
    topPadding: Theme.spaceSmall
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetHeading {
        glyph: "clock"
        text: qsTr("Commit history")
    }

    function begin() {
        open()
        log.forceActiveFocus(Qt.ShortcutFocusReason)
        repo.logPage(0)
    }
    Connections {
        target: sheet.repo
        enabled: sheet.visible
        function onDiffReady() {
            if (sheet.repo.diffCommit) sheet.close()
        }
        function onStatusChanged() { copied.stop() }
    }
    component Caption: Label {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        textFormat: Text.PlainText
        elide: Text.ElideMiddle
        color: Theme.secondary
        font.pointSize: Theme.smallPointSize
    }
    Timer { id: copied; interval: 1500 }
    contentItem: ColumnLayout {
        spacing: Theme.spaceSmall
        GridLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            columns: sheet.stacked ? 1 : 3
            columnSpacing: Theme.spaceMedium
            rowSpacing: Theme.spaceSmall
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 5
                Layout.preferredHeight: 1
                spacing: Theme.spaceTiny
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.rowHeight
                    spacing: Theme.spaceSmall
                    Icon { name: "git"; color: Theme.activityInk }
                    Caption {
                        text: sheet.repo.branch
                        color: Theme.text
                        font.pointSize: Theme.basePointSize
                        font.weight: Font.Medium
                    }
                    RowLayout {
                        visible: sheet.repo.historyPage > 0 || sheet.repo.moreHistory
                        spacing: Theme.spaceTiny
                        ActionButton {
                            objectName: "gitNewer"
                            hint: qsTr("Newer commits")
                            glyph: "back"
                            enabled: !sheet.repo.busy && sheet.repo.historyPage > 0
                            onClicked: sheet.repo.logPage(sheet.repo.historyPage - 1)
                        }
                        Label {
                            textFormat: Text.PlainText
                            text: sheet.repo.historyPage + 1
                            color: Theme.secondary
                            font.pointSize: Theme.smallPointSize
                        }
                        ActionButton {
                            objectName: "gitOlder"
                            hint: qsTr("Older commits")
                            glyph: "forward"
                            enabled: !sheet.repo.busy && sheet.repo.moreHistory
                            onClicked: sheet.repo.logPage(sheet.repo.historyPage + 1)
                        }
                    }
                }
                ScrollList {
                    id: log
                    objectName: "gitCommits"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    // Arrows move the cursor; only activation reads a commit.
                    // Keep the cursor in view even when keys repeat at large type.
                    activeFocusOnTab: true
                    highlightMoveDuration: 0
                    onCurrentIndexChanged: stopWheel()
                    model: sheet.repo.history
                    onModelChanged: {
                        currentIndex = count ? 0 : -1
                        positionViewAtBeginning()
                    }
                    Keys.onReturnPressed: if (currentItem) currentItem.click()
                    Keys.onEnterPressed: if (currentItem) currentItem.click()
                    delegate: ItemDelegate {
                        id: revision
                        required property var modelData
                        required property int index
                        readonly property bool chosen: sheet.repo.selectedCommit === modelData.id
                        readonly property string stamp: Qt.formatDateTime(new Date(Number(modelData.time) * 1000), "yyyy-MM-dd hh:mm")
                        objectName: "gitCommit:" + modelData.id
                        width: log.width - log.bar.width
                        x: log.LayoutMirroring.enabled ? log.bar.width : 0
                        height: implicitContentHeight + 2 * Theme.spaceSmall
                        focusPolicy: Qt.ClickFocus
                        padding: Theme.spaceSmall
                        Accessible.name: modelData.subject + " · " + modelData.author + " · " + stamp
                        Accessible.selected: chosen
                        hoverEnabled: true
                        onClicked: {
                            log.currentIndex = index
                            if (!sheet.repo.busy && !chosen) sheet.repo.inspectCommit(modelData.id)
                        }
                        background: Rectangle {
                            radius: Theme.toolRadius
                            color: revision.chosen ? Theme.rowSelected : revision.hovered ? Theme.hover : "transparent"
                            border.width: (revision.activeFocus && !revision.chosen)
                                          || (Theme.highContrast && revision.chosen) ? 1 : 0
                            border.color: Theme.quietFocus
                        }
                        contentItem: RowLayout {
                            spacing: Theme.spaceSmall
                            Icon {
                                name: "commit"
                                color: revision.chosen ? (Theme.highContrast ? Theme.rowSelectedText : Theme.activityInk) : Theme.quiet
                                layer.enabled: Theme.clipsGlyph(revision, log) && GraphicsInfo.api === GraphicsInfo.Software
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: Theme.spaceTiny
                                Caption {
                                    id: subject
                                    text: revision.modelData.subject || revision.modelData.id
                                    elide: Text.ElideRight
                                    color: revision.chosen ? Theme.pickerTitle : Theme.text
                                    font.pointSize: Theme.basePointSize
                                    font.weight: revision.chosen ? Font.Medium : Font.Normal
                                }
                                Caption {
                                    id: author
                                    text: revision.modelData.author + "  ·  " + revision.stamp
                                    color: revision.chosen && Theme.highContrast ? Theme.rowSelectedText : Theme.secondary
                                }
                            }
                        }
                        ThemedToolTip {
                            visible: revision.hovered && (subject.truncated || author.truncated)
                            text: revision.Accessible.name
                        }
                    }
                }
            }
            Rectangle {
                Layout.fillWidth: sheet.stacked
                Layout.fillHeight: !sheet.stacked
                implicitWidth: 1
                implicitHeight: 1
                color: Theme.softLine
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 4
                Layout.preferredHeight: 1
                spacing: Theme.spaceTiny
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spaceTiny
                    Caption {
                        text: qsTr("Changed files")
                        font.weight: Font.Medium
                        font.pointSize: Theme.basePointSize
                        color: Theme.text
                    }
                    Label {
                        textFormat: Text.PlainText
                        text: sheet.repo.selectedCommit.slice(0, 8)
                        font.family: "JetBrains Mono NL"
                        font.pointSize: Theme.smallPointSize
                        color: Theme.secondary
                    }
                    ActionButton {
                        objectName: "gitCopyCommit"
                        glyph: copied.running ? "check" : "copy"
                        hint: copied.running ? qsTranslate("ChatTranscript", "Copied") : qsTr("Copy commit ID")
                        enabled: !!sheet.repo.selectedCommit && !sheet.repo.busy
                        onClicked: {
                            sheet.types.copyText(sheet.repo.selectedCommit)
                            copied.restart()
                        }
                    }
                }
                PickerList {
                    id: files
                    objectName: "gitCommitFiles"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    activeFocusOnTab: count > 0
                    rowHeight: Theme.navigationHeight
                    model: sheet.repo.commitFiles
                    onCurrentIndexChanged: stopWheel()
                    Keys.onReturnPressed: if (currentItem) currentItem.open()
                    Keys.onEnterPressed: if (currentItem) currentItem.open()
                    delegate: RowLayout {
                        id: file
                        required property var modelData
                        width: files.width - files.bar.width
                        x: files.LayoutMirroring.enabled ? files.bar.width : 0
                        height: files.rowHeight
                        spacing: Theme.spaceTiny
                        function open() { if (patch.enabled) patch.click() }
                        ActionButton {
                            id: patch
                            focusPolicy: Qt.ClickFocus
                            checked: files.activeFocus && file.ListView.isCurrentItem
                            objectName: "gitHistoryFile:" + file.modelData.path
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumWidth: 0
                            enabled: file.modelData.available && !sheet.repo.busy
                            text: file.modelData.path
                            glyph: Theme.fileGlyph(sheet.types.fileLanguage(text, ""))
                            glyphColor: Theme.fileInk(glyph)
                            clipGlyph: Theme.clipsGlyph(this, files)
                            elideMode: Text.ElideMiddle
                            hint: file.modelData.available ? qsTranslate("GitPanel", "View diff") + " · " + text
                                                         : qsTranslate("GitPanel", "Protected or unsupported file") + " · " + text
                            onClicked: sheet.repo.showCommitFile(file.modelData.path)
                        }
                        Label {
                            text: file.modelData.status
                            textFormat: Text.PlainText
                            color: !file.modelData.available ? Theme.quiet : text === "D" ? Theme.error
                                 : text === "M" ? Theme.attention : Theme.resultInk
                            font.family: "JetBrains Mono NL"
                            font.pointSize: Theme.smallPointSize
                        }
                    }
                    PaneHint {
                        visible: !sheet.repo.busy && !sheet.repo.problem && !files.count && !!sheet.repo.selectedCommit
                        anchors.centerIn: parent
                        width: parent.width
                        glyph: "commit"
                        text: qsTranslate("GitPanel", "No text changes.")
                    }
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Caption {
                text: sheet.repo.busy ? qsTranslate("PathDialog", "Loading…") : sheet.repo.problem
                color: sheet.repo.problem && !sheet.repo.busy ? Theme.error : Theme.secondary
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
            }
            ActionButton {
                objectName: "closeGitHistory"
                text: qsTranslate("CodeEditor", "Close")
                compactFace: true
                onClicked: sheet.close()
            }
        }
    }
}
