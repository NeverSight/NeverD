pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A local path picker, not an editor. Only the caller can open or write the
// selected files, after acceptance. Never ask the OS for a second window.
Dialog {
    id: dialog
    enum Mode { OpenFile, OpenFiles, SaveFile, Folder, OpenApplication }
    property int fileMode: PathDialog.OpenFile
    property url currentFolder
    property string initialPath
    property bool allowReplace: true
    property string defaultSuffix
    property var nameFilters: []
    property var selectedFiles: []
    readonly property url selectedFile: selectedFiles.length ? selectedFiles[0] : ""
    readonly property url selectedFolder: selectedFile
    readonly property bool folders: fileMode === PathDialog.Folder
    readonly property bool saving: fileMode === PathDialog.SaveFile
    readonly property bool multiple: fileMode === PathDialog.OpenFiles
    parent: Overlay.overlay
    popupType: Popup.Item
    onInitialPathChanged: currentFolder = ""
    onAboutToShow: selectedFiles = []
    anchors.centerIn: parent
    modal: true
    focus: true
    padding: Theme.spaceMedium
    topPadding: Theme.spaceSmall
    width: Math.min(900, parent.width - 36)
    height: Math.min(600, parent.height - 36)
    closePolicy: browser.item && browser.item.question ? Popup.NoAutoClose : Popup.CloseOnEscape
    Overlay.modal: ModalDim {}
    background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
    header: SheetHeading {
        leftPadding: Theme.spaceMedium + (rtl ? 0 : indent)
        rightPadding: Theme.spaceMedium + (rtl ? indent : 0)
        padding: Theme.spaceMedium
        glyph: dialog.saving ? "save" : dialog.folders ? "folder" : "open"
        ink: Theme.draftInk
        text: dialog.title
    }

    // Opening a different picker must not keep earlier directory contents or
    // filename suggestions alive in the background.
    contentItem: Loader {
        id: browser
        active: dialog.visible
        focus: true
        sourceComponent: ColumnLayout {
            id: form
            spacing: Theme.spaceSmall
            property var selected: []
            objectName: "pickerForm"
            property int anchorRow: -1
            property var previous: []
            property var bookmarks: []
            // Like the tree, only classify visible names. Never open a file
            // or read its contents just to choose a glyph.
            readonly property MarkdownDocument types: MarkdownDocument {}
            FontMetrics { id: placeMetrics; font.pointSize: Theme.smallPointSize }
            property string problem
            property string replacePath
            property bool creating: false
            property bool sortSize: false
            property bool descending: false
            readonly property bool question: !!replacePath || creating
            readonly property string pattern: filters.visible ? filters.currentText : ""
            readonly property string suffix: filters.currentIndex > 0 && dialog.defaultSuffix.includes(".")
                                             ? dialog.defaultSuffix.split(".").pop() : dialog.defaultSuffix

            function clearSelection() {
                selected = []
                anchorRow = -1
                if (!dialog.saving) fileName.clear()
                problem = ""
            }
            function navigate(path, remember = true) {
                const before = directory.location
                if (!directory.enter(path, dialog.folders, hidden.checked)) {
                    problem = qsTr("Cannot read this folder.")
                    return false
                }
                if (remember && before && before !== directory.location)
                    previous = previous.concat(before)
                location.text = directory.location
                location.cursorPosition = location.length
                dialog.currentFolder = directory.inspect(".", "", "").url
                search.clear()
                clearSelection()
                directory.filter("", pattern)
                return true
            }
            // Only the macOS workbench picker treats application bundles as files.
            function treatAsDirectory(folder, name) {
                return folder && !(dialog.fileMode === PathDialog.OpenApplication && name.toLowerCase().endsWith(".app"))
            }
            // Ctrl+L accepts a complete file path too. Show the destination
            // and leave the final open/save (and any overwrite) to the user.
            function resolveLocation() {
                const entry = directory.inspect(location.text, "", "")
                if (treatAsDirectory(entry.folder, entry.name)) {
                    if (navigate(entry.path)) fileName.forceActiveFocus()
                } else if (!dialog.folders && (entry.exists || dialog.saving) && entry.parentPath) {
                    if (!navigate(entry.parentPath)) return
                    fileName.text = entry.name
                    if (entry.exists) selected = [entry.name]
                    fileName.forceActiveFocus()
                    fileName.selectAll()
                } else {
                    problem = qsTr("Check the path and file type.")
                    location.forceActiveFocus()
                }
            }
            function back() {
                if (previous.length && navigate(previous[previous.length - 1], false))
                    previous = previous.slice(0, -1)
            }
            function filterRows() {
                clearSelection()
                directory.filter(search.text, pattern)
            }
            function sort(bySize) {
                descending = sortSize === bySize ? !descending : bySize
                sortSize = bySize
                directory.order(sortSize, descending)
                anchorRow = -1
                rows.currentIndex = -1
                rows.positionViewAtBeginning()
            }
            function pick(index, modifiers) {
                if (index < 0 || index >= rows.count) return
                location.text = directory.location
                rows.currentIndex = index
                const name = directory.nameAt(index)
                problem = ""
                if (dialog.multiple && !directory.folderAt(index) &&
                        modifiers & Qt.ShiftModifier && anchorRow >= 0) {
                    const group = []
                    for (let row = Math.min(anchorRow, index); row <= Math.max(anchorRow, index); ++row)
                        if (!directory.folderAt(row)) group.push(directory.nameAt(row))
                    selected = group
                } else {
                    anchorRow = index
                    if (dialog.multiple && !directory.folderAt(index) &&
                            modifiers & (Qt.ControlModifier | Qt.MetaModifier)) {
                        selected = selected.includes(name) ? selected.filter(n => n !== name) : selected.concat(name)
                    } else {
                        selected = treatAsDirectory(directory.folderAt(index), name) && !dialog.folders ? [] : [name]
                    }
                }
                if (selected.length || !dialog.saving)
                    fileName.text = selected.length === 1 ? selected[0] : ""
            }
            function activate(index) {
                if (index < 0) return
                if (treatAsDirectory(directory.folderAt(index), directory.nameAt(index))) {
                    navigate(directory.nameAt(index))
                } else {
                    if (!selected.includes(directory.nameAt(index))) pick(index, 0)
                    submit()
                }
            }
            function submit(confirmed = false) {
                if (!confirmed && location.text !== directory.location) {
                    resolveLocation()
                    return
                }
                const names = selected.length > 1 ? selected :
                              [fileName.text || (dialog.folders ? "." : "")]
                const urls = []
                for (const name of names) {
                    const entry = directory.inspect(name, dialog.saving ? suffix : "", pattern)
                    const folder = treatAsDirectory(entry.folder, entry.name)
                    if (folder && !dialog.folders) {
                        navigate(entry.path)
                        fileName.clear()
                        return
                    }
                    if (!entry.url || folder !== dialog.folders || (!entry.exists && !dialog.saving)) {
                        problem = qsTr("Check the path and file type.")
                        return
                    }
                    if (dialog.saving && entry.exists && !dialog.allowReplace) {
                        problem = qsTr("A file already exists at this path.")
                        return
                    }
                    if (dialog.saving && entry.exists && (!confirmed || replacePath !== entry.path)) {
                        replacePath = entry.path
                        decline.forceActiveFocus()
                        return
                    }
                    urls.push(entry.url)
                }
                dialog.selectedFiles = urls
                dialog.accept()
            }
            function dismiss() {
                creating = false
                replacePath = ""
                problem = ""
                fileName.forceActiveFocus()
            }
            function create() {
                if (!directory.createFolder(folderName.text)) {
                    problem = qsTr("Cannot create this folder.")
                    return
                }
                dismiss()
                navigate(folderName.text)
            }
            Component.onCompleted: {
                const places = directory.places()
                const pin = directory.inspect(dialog.initialPath, "", "")
                bookmarks = pin.folder ? [{path: pin.path, title: qsTranslate("Main", "Project folder"), project: true}]
                                           .concat(places.filter(place => place.path !== pin.path)) : places
                if (!navigate(dialog.currentFolder.toString() ? directory.initial(dialog.currentFolder)
                              : dialog.initialPath || directory.initial(""))) navigate(directory.initial(""))
                fileName.forceActiveFocus()
            }
            PathDirectory {
                id: directory
                onLoadingChanged: if (!loading) {
                    rows.currentIndex = -1
                    rows.positionViewAtBeginning()
                }
            }
            Shortcut {
                enabled: dialog.opened && !form.question
                sequence: "Ctrl+L"
                onActivated: { location.forceActiveFocus(); location.selectAll() }
            }
            Shortcut {
                enabled: dialog.opened && !form.question
                sequence: "Alt+Up"
                onActivated: form.navigate("..")
            }
            Shortcut {
                enabled: dialog.opened && !form.question
                sequence: "Ctrl+F"
                onActivated: { search.forceActiveFocus(); search.selectAll() }
            }
            Shortcut {
                enabled: dialog.opened && !form.question
                sequence: "Ctrl+Shift+N"
                onActivated: makeFolder.click()
            }
            Shortcut {
                enabled: dialog.opened && !form.question
                sequence: "Alt+Left"
                onActivated: form.back()
            }
            Shortcut {
                enabled: dialog.opened && form.question
                sequence: "Escape"
                onActivated: form.dismiss()
            }
            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.spaceTiny
                enabled: !form.question
                ActionButton {
                    glyph: "back"; hint: qsTr("Back")
                    enabled: form.previous.length > 0
                    onClicked: form.back()
                }
                ActionButton {
                    glyph: "parent_dir"; hint: qsTr("Parent folder")
                    onClicked: form.navigate("..")
                }
                Field {
                    id: location
                    objectName: "pickerLocation"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 80
                    Accessible.name: qsTr("Folder path")
                    onAccepted: form.resolveLocation()
                    readonly property bool elided: !activeFocus && contentWidth > width - leftPadding - rightPadding
                    color: elided ? "transparent" : enabled ? Theme.text : Theme.disabledText
                    Text {
                        visible: location.elided
                        Accessible.ignored: true
                        anchors.verticalCenter: parent.verticalCenter
                        x: location.leftPadding
                        width: location.width - location.leftPadding - location.rightPadding
                        text: location.text
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        font: location.font
                        color: location.enabled ? Theme.text : Theme.disabledText
                    }
                    ThemedToolTip { visible: location.elided && location.hovered; text: location.text }
                    Keys.onEscapePressed: event => {
                        event.accepted = text !== directory.location
                        if (event.accepted) {
                            text = directory.location
                            form.problem = ""
                        }
                    }
                }
                ActionButton {
                    glyph: "refresh"; hint: qsTr("Refresh")
                    onClicked: form.navigate(".")
                }
                ActionButton {
                    id: hidden
                    checkable: true
                    glyph: "hidden_files"; hint: qsTr("Show hidden files")
                    onClicked: form.navigate(".")
                }
                ActionButton {
                    id: makeFolder
                    objectName: "pickerNewFolder"
                    glyph: "folder_new"; hint: qsTr("New folder")
                    onClicked: {
                        form.problem = ""
                        folderName.clear()
                        form.creating = true
                        folderName.forceActiveFocus()
                    }
                }
                QueryField {
                    id: search
                    objectName: "pickerFilter"
                    Layout.preferredWidth: Math.min(form.width * 0.34, Math.max(220, Theme.baseMetrics.advanceWidth(placeholderText) + 52))
                    placeholderText: qsTr("Filter by name")
                    onTextEdited: form.filterRows()
                    onTextChanged: if (text === "") form.filterRows()
                    onAccepted: if (rows.count === 1) form.activate(0)
                    Keys.onDownPressed: { rows.forceActiveFocus(); form.pick(0, 0) }
                }
            }
            RowLayout {
                Layout.fillHeight: true
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                enabled: !form.question
                ScrollList {
                    Layout.fillHeight: true
                    Layout.preferredWidth: {
                        const label = form.bookmarks.reduce((n, p) => Math.max(n, placeMetrics.advanceWidth(p.title)), 0)
                        return Math.min(form.width / 3, Math.max(Math.min(206, form.width * 0.24),
                                                               Math.ceil(label) + Theme.iconSize + 4 * Theme.spaceSmall))
                    }
                    clip: true
                    model: form.bookmarks
                    delegate: ActionButton {
                        required property var modelData
                        width: ListView.view.width - Theme.spaceSmall
                        clipGlyph: Theme.clipsGlyph(this, ListView.view)
                        glyph: modelData.project ? "open" : "folder"
                        glyphColor: modelData.project ? Theme.draftInk : Theme.secondary
                        text: modelData.title
                        font.pointSize: Theme.smallPointSize
                        hint: modelData.path
                        checked: directory.location === modelData.path
                        elideMode: Text.ElideMiddle
                        onClicked: form.navigate(modelData.path)
                    }
                }
                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: Theme.content
                    radius: Theme.controlRadius
                    border.color: rows.activeFocus ? Theme.focusBorder : Theme.softLine
                    Label {
                        anchors.centerIn: parent
                        color: Theme.secondary
                        visible: rows.count === 0
                        textFormat: Text.PlainText
                        text: directory.loading ? qsTr("Loading…") : qsTr("No items")
                    }
                    RowLayout {
                        id: columns
                        anchors.top: parent.top
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.margins: Theme.spaceTiny
                        height: Theme.navigationHeight
                        spacing: 0
                        ActionButton {
                            objectName: "sortPickerNames"
                            Layout.fillHeight: true
                            quiet: true
                            text: qsTr("Name")
                            font.pointSize: Theme.smallPointSize
                            onClicked: form.sort(false)
                        }
                        Icon {
                            visible: !form.sortSize
                            name: "chevron_down"; rotation: form.descending ? 0 : 180
                            color: Theme.quiet
                        }
                        Item { Layout.fillWidth: true }
                        Icon {
                            visible: form.sortSize
                            name: "chevron_down"; rotation: form.descending ? 0 : 180
                            color: Theme.quiet
                        }
                        ActionButton {
                            objectName: "sortPickerSizes"
                            visible: !dialog.folders
                            Layout.fillHeight: true
                            Layout.rightMargin: Theme.spaceSmall
                            quiet: true
                            text: qsTr("Size")
                            font.pointSize: Theme.smallPointSize
                            onClicked: form.sort(true)
                        }
                    }
                    Rectangle {
                        anchors.top: columns.bottom
                        anchors.left: columns.left
                        anchors.right: columns.right
                        implicitHeight: 1
                        color: Theme.softLine
                    }
                    ScrollList {
                        id: rows
                        objectName: "pickerEntries"
                        anchors.top: columns.bottom
                        anchors.bottom: parent.bottom
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.margins: Theme.spaceTiny
                        clip: true
                        model: directory
                        focus: true
                        activeFocusOnTab: true
                        keyNavigationEnabled: false
                        highlightMoveDuration: 0
                        Keys.onPressed: event => {
                            let row = currentIndex
                            const page = Math.max(1, Math.floor(height / Theme.rowHeight) - 1)
                            switch (event.key) {
                            case Qt.Key_Return: case Qt.Key_Enter:
                                if (row >= 0) form.activate(row)
                                break
                            case Qt.Key_Space: form.pick(row, Qt.ControlModifier); break
                            case Qt.Key_Backspace: form.navigate(".."); break
                            case Qt.Key_Up: row--; break
                            case Qt.Key_Down: row++; break
                            case Qt.Key_PageUp: row -= page; break
                            case Qt.Key_PageDown: row += page; break
                            case Qt.Key_Home: row = 0; break
                            case Qt.Key_End: row = count - 1; break
                            default: return
                            }
                            event.accepted = true
                            if (row !== currentIndex) {
                                form.pick(Math.min(count - 1, Math.max(row, 0)), event.modifiers)
                                positionViewAtIndex(currentIndex, ListView.Contain)
                            }
                        }
                        delegate: ItemDelegate {
                            id: entry
                            required property int index
                            objectName: "pickerEntry:" + entryName
                            required property string entryName
                            required property string entrySize
                            required property bool isFolder
                            readonly property bool picked: form.selected.includes(entryName)
                            width: rows.width - Theme.spaceSmall
                            height: Theme.rowHeight
                            padding: Theme.spaceSmall
                            hoverEnabled: true
                            focusPolicy: Qt.NoFocus
                            Accessible.name: entryName
                            Accessible.selected: picked
                            onClicked: {
                                rows.forceActiveFocus(Qt.MouseFocusReason)
                                form.pick(index, pointer.modifiers)
                            }
                            onDoubleClicked: form.activate(index)
                            TapHandler {
                                id: pointer
                                property int modifiers: 0
                                onPressedChanged: if (pressed) modifiers = point.modifiers
                            }
                            contentItem: RowLayout {
                                spacing: Theme.spaceSmall
                                Icon {
                                    layer.enabled: visible && Theme.clipsGlyph(entry, rows)
                                    name: form.treatAsDirectory(entry.isFolder, entry.entryName) ? "folder" :
                                          Theme.fileGlyph(form.types.fileLanguage(entry.entryName, ""))
                                    color: entry.picked && Theme.highContrast ? Theme.rowSelectedText : Theme.fileInk(name)
                                }
                                Label {
                                    id: nameText
                                    Layout.fillWidth: true
                                    textFormat: Text.PlainText
                                    text: entry.entryName
                                    horizontalAlignment: Text.AlignLeft
                                    elide: Text.ElideMiddle
                                    color: entry.picked ? Theme.rowSelectedText : Theme.text
                                    ThemedToolTip { visible: entry.hovered && nameText.truncated; text: entry.entryName }
                                }
                                Label {
                                    textFormat: Text.PlainText
                                    text: entry.entrySize
                                    font.pointSize: Theme.smallPointSize
                                    color: entry.picked ? Theme.rowSelectedText : Theme.secondary
                                }
                            }
                            background: Rectangle {
                                radius: Theme.controlRadius
                                color: entry.picked ? Theme.rowSelected : entry.hovered ? Theme.hover : "transparent"
                                border.color: entry.ListView.isCurrentItem && rows.activeFocus
                                              ? Theme.focusBorder : "transparent"
                            }
                        }
                    }
                }
            }
            Label {
                visible: !!form.problem
                Layout.fillWidth: true
                color: Theme.error
                text: form.problem
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            RowLayout {
                visible: !form.question
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Field {
                    id: fileName
                    objectName: "pickerName"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 140
                    placeholderText: form.selected.length > 1 ? qsTr("Selected: %1").arg(form.selected.length)
                                   : dialog.folders ? qsTr("Current folder") : qsTr("File name")
                    Accessible.name: placeholderText
                    onTextEdited: form.clearSelectionForTyping()
                    onAccepted: form.submit()
                    Keys.onUpPressed: {
                        rows.forceActiveFocus()
                        form.pick(rows.currentIndex < 0 ? 0 : rows.currentIndex, 0)
                    }
                }
                ChoiceField {
                    id: filters
                    visible: dialog.nameFilters.length > 0
                    model: dialog.nameFilters
                    Layout.preferredWidth: Math.min(230, form.width * 0.28)
                    onActivated: form.filterRows()
                }
                ActionButton {
                    objectName: "pickerCancel"
                    text: qsTr("Cancel")
                    compactFace: true
                    onClicked: dialog.reject()
                }
                ActionButton {
                    objectName: "pickerAccept"
                    primary: true
                    compactFace: true
                    enabled: dialog.folders || fileName.length > 0 || form.selected.length > 1
                             || location.text !== directory.location
                    text: dialog.saving ? qsTr("Save") : dialog.folders ? qsTr("Select folder") : qsTr("Open")
                    onClicked: form.submit()
                }
            }
            RowLayout {
                visible: form.question
                Layout.fillWidth: true
                spacing: Theme.spaceSmall
                Field {
                    id: folderName
                    objectName: "pickerFolderName"
                    visible: form.creating
                    Layout.fillWidth: true
                    placeholderText: qsTr("New folder")
                    Accessible.name: placeholderText
                    onAccepted: if (length) form.create()
                }
                Label {
                    visible: !!form.replacePath
                    Layout.fillWidth: true
                    text: qsTr("Replace existing file?") + "\n" + form.replacePath
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    maximumLineCount: 3
                    wrapMode: Text.WrapAnywhere
                    color: Theme.text
                }
                ActionButton {
                    id: decline
                    objectName: "pickerDecline"
                    compactFace: true
                    text: qsTr("Cancel")
                    onClicked: form.dismiss()
                }
                ActionButton {
                    objectName: "pickerConfirm"
                    compactFace: true
                    primary: true
                    text: form.creating ? qsTr("Create") : qsTr("Replace")
                    enabled: !form.creating || folderName.length > 0
                    onClicked: if (form.creating) form.create(); else form.submit(true)
                }
            }
            function clearSelectionForTyping() {
                selected = []
                anchorRow = -1
                problem = ""
            }
        }
    }
}
