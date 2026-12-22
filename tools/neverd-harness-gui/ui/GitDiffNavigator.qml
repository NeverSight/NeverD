pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// Navigate one reviewed group, not the open tabs or the hunks in a file.
// Reuse the single diff page and the same Git requests as the sidebar.
RowLayout {
    id: nav
    required property ProjectGit repo
    required property var files
    required property var backend
    required property bool compact
    required property bool shortcuts
    readonly property bool choosing: picker.visible
    readonly property int position: files.findIndex(file => file.path === repo.diffPath)
    visible: files.length > 1 && position >= 0
    enabled: !repo.busy
    spacing: 0

    function review(path) {
        if (!visible || !enabled || path === repo.diffPath) return
        if (repo.diffCommit) repo.showCommitFile(path)
        else repo.showDiff(path, repo.diffStaged)
    }
    component Step: ActionButton {
        required property bool back
        readonly property string key: back ? "Alt+PgUp" : "Alt+PgDown"
        objectName: back ? "gitPreviousFile" : "gitNextFile"
        visible: !nav.compact
        glyph: back ? "back" : "forward"
        hint: (back ? qsTr("Previous changed file") : qsTr("Next changed file")) + " · " + nav.backend.shortcutText(key)
        function step() {
            const at = (nav.position + (back ? -1 : 1) + nav.files.length) % nav.files.length
            nav.review(nav.files[at].path)
        }
        onClicked: step()
        Shortcut {
            enabled: nav.visible && nav.enabled && nav.shortcuts
            sequence: key
            autoRepeat: false
            onActivated: step()
        }
    }
    Step { back: true }
    ActionButton {
        id: counter
        objectName: "gitDiffFiles"
        // Both arrows stay put when stepping from 9 to 10 or wrapping.
        FontMetrics { id: digits; font: counter.font }
        Layout.preferredWidth: implicitWidth + digits.advanceWidth(nav.files.length + " / " + nav.files.length)
                                - digits.advanceWidth(text)
        text: (nav.position + 1) + " / " + nav.files.length
        font.pointSize: Theme.smallPointSize
        glyph: "chevron_down"
        quiet: true
        readonly property string scope: nav.repo.diffCommit ? nav.repo.diffCommit.slice(0, 8)
            : nav.repo.diffStaged ? qsTranslate("GitPanel", "Staged") : qsTranslate("GitPanel", "Changes")
        hint: qsTranslate("GitHistoryDialog", "Changed files") + " · " + scope + " · " + text
        checked: nav.choosing
        onClicked: picker.show()
    }
    Step { back: false }

    SearchPicker {
        id: picker
        filterName: "gitDiffQuery"
        listName: "gitDiffResults"
        width: Math.min(480, Math.max(0, nav.Window.width - 2 * Theme.spaceLarge))
        x: nav.LayoutMirroring.enabled ? 0 : nav.width - width
        placeholder: qsTranslate("GitPanel", "Filter by path")
        emptyMessage: qsTranslate("WorkspaceSettings", "No matches")
        titleRole: "name"
        detailRole: "folder"
        glyphFor: file => Theme.fileGlyph(file.path)
        matches: {
            if (!visible) return []
            const words = query.split(/\s+/)
            const found = []
            for (const file of nav.files) {
                const path = file.path
                const key = path.toLowerCase()
                if (!words.every(word => key.includes(word))) continue
                const slash = path.lastIndexOf("/") + 1
                found.push({path, name: path.slice(slash), folder: path.slice(0, slash) || "./"})
            }
            return found
        }
        checkedIndex: matches.findIndex(file => file.path === nav.repo.diffPath)
        onChosen: file => nav.review(file.path)
    }
}
