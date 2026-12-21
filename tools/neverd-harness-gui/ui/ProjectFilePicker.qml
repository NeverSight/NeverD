import QtQuick
import QtQuick.Controls.Basic
import NeverD.Harness

// Both the conversation reader and the user editor search listed paths.
// Let the caller decide whether to open a preview or an editable tab.
SearchPicker {
    required property var backend
    required property string currentPath
    required property string prefix
    property var extraPaths: []
    filterName: "projectFileQuery"
    listName: "projectFileResults"
    placeholder: qsTranslate("Main", "Search files or paste path:line:column")
    emptyMessage: qsTranslate("Main", "No matches. Expand folders in Project files.")
    titleRole: "name"
    fileRole: "path"
    detailRole: "folder"
    checkedIndex: currentPath ? matches.findIndex(file => file.path === currentPath) : -1
    // Freeze the same paths as the file tree until Enter or dismissal.
    // Never crawl closed folders or read file contents while filtering.
    property var files: []
    function browse() {
        backend.refreshFiles()
        const listed = backend.files.filter(file => !file.directory)
        for (const path of extraPaths) {
            if (path && !listed.some(entry => entry.path === path))
                listed.push({name: path.split("/").pop(), path})
        }
        files = listed.map(file => {
            const path = file.path.startsWith(prefix) ? file.path.slice(prefix.length) : file.name
            return {name: file.name, path: file.path, label: path, key: path.toLowerCase(),
                    folder: path.slice(0, path.lastIndexOf("/") + 1) || "./"}
        })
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
    onClosed: files = []
}
