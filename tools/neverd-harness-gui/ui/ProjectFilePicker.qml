import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Both the conversation reader and the user editor search listed paths.
// Let the caller decide whether to open a preview or an editable tab.
SearchPicker {
    required property var backend
    required property string currentPath
    required property string prefix
    filterName: "projectFileQuery"
    listName: "projectFileResults"
    placeholder: qsTranslate("Main", "Search files or paste path:line:column")
    emptyMessage: qsTranslate("Main", "No matches. Expand folders in Project files.")
    titleRole: "name"
    glyphFor: file => Theme.fileGlyph(file.path)
    detailRole: "folder"
    checkedIndex: currentPath ? matches.findIndex(file => file.path === currentPath) : -1
    // Freeze the same paths as the file tree until Enter or dismissal.
    // Never crawl closed folders or read file contents while filtering.
    property var files: []
    function browse(preferred = []) {
        backend.refreshFiles()
        const paths = new Set(preferred)
        for (const file of backend.files)
            if (!file.directory) paths.add(file.path)
        const listed = []
        for (const path of paths) {
            const name = path.slice(path.lastIndexOf("/") + 1)
            const label = path.startsWith(prefix) ? path.slice(prefix.length) : name
            listed.push({name, path, label, key: label.toLowerCase(),
                         folder: label.slice(0, label.lastIndexOf("/") + 1) || "./"})
        }
        files = listed
        show()
    }
    matches: {
        if (!query) return files
        // A colon can be part of a real file name. Prefer the longest
        // exact listed path before interpreting the location suffix.
        const literal = input.text.trim()
        const address = /^(.+?):(\d+(?:[-:]\d+)?)$/.exec(literal)
        let path = literal, lines = ""
        if (address) {
            const named = files.find(file => file.label === literal)
            if (named) return [named]
            const base = literal.slice(0, literal.lastIndexOf(":"))
            path = address[2].includes(":") && files.some(file => file.label === base) ? base : address[1]
            lines = literal.slice(path.length + 1)
        }
        const exact = address && files.find(file => file.label === path)
        const words = path.toLowerCase().split(/\s+/)
        const candidates = exact ? [exact] : files.filter(file => words.every(word => file.key.includes(word)))
        if (!address) return candidates
        return candidates.map(file => ({path: file.path, folder: file.folder, lines,
                                       name: file.name + ":" + lines}))
    }
    // Cycle through the frozen results without refreshing the tree or
    // losing a typed query. Enter is still the only keyboard activation.
    Shortcut {
        enabled: opened && input.activeFocus && !input.inputMethodComposing
        sequence: "Ctrl+P"
        autoRepeat: false
        onActivated: results.navigate(Qt.Key_Down)
    }
    onClosed: files = []
}
