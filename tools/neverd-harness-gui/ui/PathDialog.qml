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
    onAboutToShow: {
        selectedFiles = []
        expanded = false
        placement = Qt.rect(0, 0, 0, 0)
    }
    modal: true
    focus: true
    padding: 1
    bottomPadding: Theme.spaceSmall + Theme.spaceTiny
    // Keep the user's rectangle separate from the available space. Shrinking
    // the host must not strand a corner, or lose the restored position.
    property rect placement
    property bool expanded: false
    readonly property int inset: Theme.spaceSmall
    readonly property int roomWidth: Math.max(0, parent.width - 2 * inset)
    readonly property int roomHeight: Math.max(0, parent.height - 2 * inset)
    readonly property int minWidth: Math.min(roomWidth, Math.max(620, 16 * Theme.rowHeight))
    readonly property int minHeight: Math.min(roomHeight, Math.max(380, 10 * Theme.rowHeight))
    function bounded(value, lower, upper) { return Math.max(lower, Math.min(Math.round(value), upper)) }
    width: expanded ? roomWidth : bounded(placement.width || Math.min(900, parent.width - 36), minWidth, roomWidth)
    height: expanded ? roomHeight : bounded(placement.height || Math.min(600, parent.height - 36), minHeight, roomHeight)
    x: bounded(placement.width ? placement.x : (parent.width - width) / 2, inset, parent.width - inset - width)
    y: bounded(placement.height ? placement.y : (parent.height - height) / 2, inset, parent.height - inset - height)
    closePolicy: browser.item && browser.item.question ? Popup.NoAutoClose : Popup.CloseOnEscape
    Overlay.modal: ModalDim {}
    // Use overlay coordinates, not deltas measured on the moving surface.
    // Zero edges denotes the title. Edge directions are physical even in RTL.
    component Grip: MouseArea {
        required property int edges
        readonly property bool atLeft: (edges & Qt.LeftEdge) !== 0
        readonly property bool atRight: (edges & Qt.RightEdge) !== 0
        readonly property bool atTop: (edges & Qt.TopEdge) !== 0
        readonly property bool atBottom: (edges & Qt.BottomEdge) !== 0
        property point origin
        property rect start
        preventStealing: true
        cursorShape: !edges ? (pressed && !dialog.expanded ? Qt.ClosedHandCursor : Qt.ArrowCursor)
                   : !atLeft && !atRight ? Qt.SizeVerCursor : !atTop && !atBottom ? Qt.SizeHorCursor
                   : atLeft === atTop ? Qt.SizeFDiagCursor : Qt.SizeBDiagCursor
        onPressed: mouse => {
            origin = mapToItem(dialog.parent, mouse.x, mouse.y)
            start = Qt.rect(dialog.x, dialog.y, dialog.width, dialog.height)
        }
        onPositionChanged: mouse => {
            if (!pressed || dialog.expanded) return
            const point = mapToItem(dialog.parent, mouse.x, mouse.y)
            const dx = Math.round(point.x - origin.x)
            const dy = Math.round(point.y - origin.y)
            if (!edges) {
                const x = dialog.bounded(start.x + dx, dialog.inset, dialog.parent.width - start.width - dialog.inset)
                const y = dialog.bounded(start.y + dy, dialog.inset, dialog.parent.height - start.height - dialog.inset)
                dialog.placement = Qt.rect(x, y, start.width, start.height)
                return
            }
            const endX = start.x + start.width
            const endY = start.y + start.height
            const x1 = atLeft ? dialog.bounded(start.x + dx, dialog.inset, endX - dialog.minWidth) : start.x
            const y1 = atTop ? dialog.bounded(start.y + dy, dialog.inset, endY - dialog.minHeight) : start.y
            const x2 = atRight ? dialog.bounded(endX + dx, x1 + dialog.minWidth, dialog.parent.width - dialog.inset) : endX
            const y2 = atBottom ? dialog.bounded(endY + dy, y1 + dialog.minHeight, dialog.parent.height - dialog.inset) : endY
            dialog.placement = Qt.rect(x1, y1, x2 - x1, y2 - y1)
        }
        onDoubleClicked: if (!edges) dialog.expanded = !dialog.expanded
    }
    background: Surface {
        glass: true
        color: Theme.surface
        Repeater {
            model: dialog.expanded ? [] : [Qt.LeftEdge, Qt.RightEdge, Qt.TopEdge, Qt.BottomEdge,
                   Qt.LeftEdge | Qt.TopEdge, Qt.RightEdge | Qt.TopEdge,
                   Qt.LeftEdge | Qt.BottomEdge, Qt.RightEdge | Qt.BottomEdge]
            delegate: Grip {
                required property int modelData
                edges: modelData
                readonly property int extent: (atLeft || atRight) && (atTop || atBottom) ? 10 : 6
                width: atLeft || atRight ? extent : parent.width
                height: atTop || atBottom ? extent : parent.height
                x: atRight ? parent.width - width : 0
                y: atBottom ? parent.height - height : 0
            }
        }
    }
    header: RowLayout {
        spacing: 0
        SheetHeading {
            Layout.minimumHeight: Theme.topBarHeight + Theme.spaceSmall
            verticalAlignment: Text.AlignVCenter
            font.pointSize: Theme.basePointSize
            Layout.fillWidth: true
            leftPadding: (rtl ? 0 : Theme.spaceMedium + indent)
            rightPadding: (rtl ? Theme.spaceMedium + indent : 0)
            padding: Theme.spaceMedium
            topPadding: Theme.spaceSmall + Theme.spaceTiny
            bottomPadding: Theme.spaceSmall + Theme.spaceTiny
            // The places list already marks the current folder. Keep the
            // distinct write cue on Save, without reserving a slot on Open.
            glyph: dialog.saving ? "save" : ""
            ink: Theme.chrome("IconFile")
            text: dialog.title
            Grip {
                objectName: "pickerTitleDrag"
                anchors.fill: parent
                anchors.margins: 6
                edges: 0
            }
        }
        CaptionButton {
            objectName: "pickerMaximize"
            kind: "maximize"
            maximized: dialog.expanded
            onClicked: dialog.expanded = !dialog.expanded
        }
        CaptionButton {
            objectName: "pickerClose"
            Layout.rightMargin: Theme.spaceSmall
            kind: "close"
            onClicked: dialog.reject()
        }
    }

    component PickerButton: ActionButton {
        implicitHeight: Theme.navigationHeight
        implicitWidth: Math.max(64, implicitContentWidth + 2 * Theme.spaceSmall + Theme.iconSize)
        compactFace: false
        font.pointSize: Theme.smallPointSize
    }
    component Rule: Rectangle {
        Layout.fillWidth: true
        implicitHeight: 1
        color: Theme.sectionLine
    }

    // Opening a different picker must not keep earlier directory contents or
    // filename suggestions alive in the background.
    contentItem: Loader {
        id: browser
        active: dialog.visible
        focus: true
        sourceComponent: ColumnLayout {
            id: form
            spacing: 0
            readonly property int sideWidth: {
                const label = bookmarks.reduce((n, p) => Math.max(n, placeMetrics.advanceWidth(p.title)), 0)
                return Math.min(Math.floor(width * 0.29), Math.max(Math.min(184, Math.round(width / 5)),
                                Math.ceil(label) + Theme.iconSize + 6 * Theme.spaceSmall))
            }
            property bool editingPath: false
            function editPath() {
                editingPath = true
                location.forceActiveFocus()
                location.selectAll()
            }
            property var selected: []
            objectName: "pickerForm"
            property int anchorRow: -1
            property var previous: []
            property var bookmarks: []
            // Like the tree, only classify visible names. Never open a file
            // or read its contents just to choose a glyph.
            FontMetrics { id: placeMetrics; font.pointSize: Theme.smallPointSize }
            property string problem
            property var replacement: null
            property bool creating: false
            property bool sortSize: false
            property bool descending: false
            readonly property bool question: !!replacement || creating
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
                editingPath = false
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
                    if (dialog.saving && entry.exists && (!confirmed || replacement?.path !== entry.path)) {
                        replacement = entry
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
                replacement = null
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
                onActivated: form.editPath()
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
            Rule {}
            RowLayout {
                Layout.fillWidth: true
                Layout.margins: Theme.spaceSmall
                spacing: 0
                enabled: !form.question
                ActionButton {
                    groupedTool: true
                    glyphColor: Theme.activityInk
                    glyph: "back"; hint: qsTr("Back")
                    enabled: form.previous.length > 0
                    onClicked: form.back()
                }
                ActionButton {
                    groupedTool: true
                    glyphColor: Theme.activityInk
                    glyph: "parent_dir"; hint: qsTr("Parent folder")
                    enabled: directory.ancestors.length > 1
                    onClicked: form.navigate("..")
                }
                ActionButton {
                    groupedTool: true
                    glyph: "refresh"; hint: qsTr("Refresh")
                    onClicked: form.navigate(".")
                }
                Rectangle {
                    Layout.leftMargin: Theme.spaceTiny
                    Layout.rightMargin: Theme.spaceTiny
                    implicitWidth: 1
                    implicitHeight: Theme.iconSize
                    color: Theme.inputLine
                }
                FolderTrail {
                    Layout.fillWidth: true
                    Layout.minimumWidth: 100
                    visible: !location.visible
                    parts: directory.ancestors
                    onBrowse: path => form.navigate(path)
                    onEditPath: form.editPath()
                }
                Field {
                    id: location
                    objectName: "pickerLocation"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 100
                    visible: form.editingPath || text !== directory.location
                    onActiveFocusChanged: if (!activeFocus) form.editingPath = false
                    Accessible.name: qsTr("Folder path")
                    onAccepted: form.resolveLocation()
                    Keys.onEscapePressed: {
                        text = directory.location
                        form.problem = ""
                        form.editingPath = false
                        fileName.forceActiveFocus()
                    }
                }
                ActionButton {
                    groupedTool: true
                    id: hidden
                    checkable: true
                    glyph: "hidden_files"; hint: qsTr("Show hidden files")
                    onClicked: form.navigate(".")
                }
                ActionButton {
                    groupedTool: true
                    id: makeFolder
                    objectName: "pickerNewFolder"
                    glyph: "folder_new"; hint: qsTr("New folder")
                    glyphColor: Theme.folderInk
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
                    Layout.leftMargin: Theme.spaceSmall
                    Layout.preferredWidth: Math.floor(Math.min(form.width * 0.26, Math.max(184, placeMetrics.advanceWidth(placeholderText) + 52)))
                    Layout.minimumWidth: 96
                    font.pointSize: Theme.smallPointSize
                    implicitHeight: Theme.navigationHeight
                    placeholderText: qsTr("Filter by name")
                    onTextEdited: form.filterRows()
                    onTextChanged: if (text === "") form.filterRows()
                    onAccepted: if (rows.count === 1) form.activate(0)
                    Keys.onDownPressed: rows.focusRow(0)
                }
            }
            Rule {}
            RowLayout {
                Layout.fillHeight: true
                Layout.fillWidth: true
                Layout.minimumHeight: 0
                spacing: 0
                enabled: !form.question
                ColumnLayout {
                    Layout.fillHeight: true
                    Layout.fillWidth: false
                    Layout.preferredWidth: form.sideWidth
                    Layout.maximumWidth: form.sideWidth
                    Layout.minimumWidth: 0
                    Layout.leftMargin: Theme.spaceSmall
                    Layout.rightMargin: Theme.spaceTiny
                    spacing: 0
                    Label {
                        Layout.leftMargin: Theme.spaceSmall
                        Layout.preferredHeight: columns.height + Theme.spaceSmall
                        verticalAlignment: Text.AlignVCenter
                        text: qsTr("Locations")
                        textFormat: Text.PlainText
                        font.pointSize: Theme.smallPointSize
                        font.weight: Font.Medium
                        color: Theme.quiet
                    }
                    ScrollList {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        model: form.bookmarks
                        delegate: Item {
                            id: place
                            required property int index
                            required property var modelData
                            readonly property bool firstVolume: modelData.glyph === "volume" && index > 0
                                && form.bookmarks[index - 1].glyph !== "volume"
                            width: ListView.view.width
                            height: placeAction.height + (firstVolume ? Theme.spaceMedium : 0)
                            Rectangle {
                                visible: place.firstVolume
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.margins: Theme.spaceSmall
                                y: Theme.spaceSmall
                                height: 1
                                color: Theme.sectionLine
                            }
                            ActionButton {
                                id: placeAction
                                objectName: "pickerPlace:" + glyph
                                anchors.bottom: parent.bottom
                                width: parent.width - Theme.spaceSmall
                                height: Theme.navigationHeight
                                clipGlyph: Theme.clipsGlyph(this, place.ListView.view)
                                glyph: place.modelData.project ? "open" : place.modelData.glyph
                                glyphColor: {
                                    switch (glyph) {
                                    case "open": return Theme.folderRowInk
                                    case "home": return Theme.chrome("RowIconNavigation")
                                    case "documents": return Theme.chrome("RowIconList")
                                    case "desktop":
                                    case "downloads": return Theme.chrome("RowIconLibrary")
                                    default: return Theme.secondary
                                    }
                                }
                                text: place.modelData.title
                                font.pointSize: Theme.smallPointSize
                                hint: place.modelData.path
                                checked: directory.location === place.modelData.path
                                elideMode: Text.ElideMiddle
                                onClicked: form.navigate(place.modelData.path)
                            }
                        }
                    }
                }
                Rectangle {
                    Layout.fillHeight: true
                    implicitWidth: 1
                    color: Theme.navigationLine
                }
                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    color: Theme.toolPaper
                    border.color: Theme.highContrast && rows.waitingForRow ? Theme.focusBorder : "transparent"
                    PaneHint {
                        anchors.centerIn: rows
                        width: rows.width
                        visible: rows.count === 0
                        glyph: directory.loading ? "refresh" : search.length ? "search" : ""
                        ink: Theme.secondary
                        text: directory.loading ? qsTr("Loading…")
                              : search.length ? qsTranslate("WorkspaceSettings", "No matches")
                              : qsTr("No items")
                    }
                    // Before the first arrow key, light the headings rather
                    // than outlining the entire file pane or picking a file.
                    Rectangle {
                        id: headingFocus
                        objectName: "pickerHeadingFocus"
                        anchors.fill: columns
                        visible: rows.waitingForRow && rows.keyboardSelection && !Theme.highContrast
                        color: Theme.hover
                        radius: Theme.iconFaceRadius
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
                            Layout.leftMargin: Theme.spaceTiny
                            Layout.fillHeight: true
                            quiet: true
                            text: qsTr("Name")
                            font.pointSize: Theme.smallPointSize
                            onClicked: form.sort(false)
                        }
                        Icon {
                            visible: !form.sortSize
                            name: "chevron_down"; rotation: form.descending ? 0 : 180
                            color: headingFocus.visible ? Theme.activityInk : Theme.quiet
                        }
                        Item { Layout.fillWidth: true }
                        Icon {
                            visible: form.sortSize
                            name: "chevron_down"; rotation: form.descending ? 0 : 180
                            color: headingFocus.visible ? Theme.activityInk : Theme.quiet
                        }
                        ActionButton {
                            objectName: "sortPickerSizes"
                            visible: !dialog.folders
                            Layout.fillHeight: true
                            Layout.rightMargin: Theme.spaceMedium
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
                        readonly property bool waitingForRow: activeFocus && currentIndex < 0
                        property bool keyboardSelection: false
                        // Tab and Backtab return to the existing row without
                        // picking it again. A pointer click opts out below.
                        onActiveFocusChanged: if (activeFocus) keyboardSelection = true
                        function focusRow(index) {
                            keyboardSelection = true
                            forceActiveFocus(Qt.TabFocusReason)
                            form.pick(index, 0)
                        }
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
                            const page = Math.max(1, Math.floor(height / Theme.navigationHeight) - 1)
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
                            keyboardSelection = true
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
                            height: Theme.navigationHeight
                            leftPadding: Theme.spaceSmall + Theme.spaceTiny
                            rightPadding: leftPadding
                            padding: Theme.spaceSmall
                            hoverEnabled: true
                            focusPolicy: Qt.NoFocus
                            Accessible.name: entryName
                            Accessible.selected: picked
                            onClicked: {
                                rows.forceActiveFocus(Qt.MouseFocusReason)
                                rows.keyboardSelection = false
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
                                          Theme.fileGlyph(entry.entryName)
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
                                    ThemedToolTip {
                                        objectName: "pickerEntryHint"
                                        parent: entry
                                        // Leave both the row and the column headings readable.
                                        y: entry.y - rows.contentY < height + Theme.spaceTiny
                                           ? entry.height + Theme.spaceTiny : -height - Theme.spaceTiny
                                        pathLeaf: entry.entryName
                                        visible: entry.enabled && !entry.pressed && nameText.truncated
                                                 && (entry.hovered || (rows.activeFocus && rows.keyboardSelection
                                                     && entry.ListView.isCurrentItem))
                                                 && !rows.moving && entry.y + entry.height > rows.contentY
                                                 && entry.y < rows.contentY + rows.height
                                        text: entry.entryName
                                    }
                                }
                                Label {
                                    textFormat: Text.PlainText
                                    text: entry.entrySize
                                    font.pointSize: Theme.smallPointSize
                                    color: entry.picked ? Theme.rowSelectedText : Theme.quiet
                                }
                            }
                            background: Rectangle {
                                radius: Theme.iconFaceRadius
                                color: entry.picked ? Theme.toolRowSelected : entry.hovered ? Theme.hover : "transparent"
                                border.color: entry.ListView.isCurrentItem && rows.activeFocus && (!entry.picked || rows.keyboardSelection || Theme.highContrast)
                                              ? Theme.quietFocus : "transparent"
                            }
                        }
                    }
                }
            }
            Rule {}
            Label {
                visible: !!form.problem
                Layout.leftMargin: Theme.spaceMedium
                Layout.rightMargin: Theme.spaceMedium
                Layout.topMargin: Theme.spaceSmall
                Layout.fillWidth: true
                color: Theme.error
                text: form.problem
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            RowLayout {
                visible: !form.question
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceSmall + Theme.spaceTiny
                Layout.leftMargin: Theme.spaceMedium
                Layout.rightMargin: Theme.spaceMedium
                spacing: Theme.spaceSmall
                Label {
                    visible: form.width >= 820 && !filters.visible
                    Layout.preferredWidth: form.sideWidth - Theme.spaceSmall
                    text: form.selected.length > 1 ? qsTr("Selected: %1").arg(form.selected.length)
                                                  : qsTr("Items: %1").arg(rows.count)
                    textFormat: Text.PlainText
                    font.pointSize: Theme.smallPointSize
                    elide: Text.ElideRight
                    color: Theme.quiet
                }
                Field {
                    id: fileName
                    implicitHeight: Theme.navigationHeight
                    objectName: "pickerName"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 140
                    placeholderText: form.selected.length > 1 ? qsTr("Selected: %1").arg(form.selected.length)
                                   : dialog.folders ? qsTr("Current folder") : qsTr("File name")
                    Accessible.name: placeholderText
                    onTextEdited: form.clearSelectionForTyping()
                    onAccepted: form.submit()
                    Keys.onUpPressed: rows.focusRow(Math.max(0, rows.currentIndex))
                }
                ChoiceField {
                    id: filters
                    visible: dialog.nameFilters.length > 0
                    model: dialog.nameFilters
                    implicitHeight: Theme.navigationHeight
                    font.pointSize: Theme.smallPointSize
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.preferredWidth: fittingWidth
                    Layout.maximumWidth: fittingWidth
                    onActivated: form.filterRows()
                }
                PickerButton {
                    objectName: "pickerCancel"
                    text: qsTr("Cancel")
                    onClicked: dialog.reject()
                }
                PickerButton {
                    objectName: "pickerAccept"
                    primary: true
                    enabled: dialog.folders || fileName.length > 0 || form.selected.length > 1
                             || location.text !== directory.location
                    text: dialog.saving ? qsTr("Save") : dialog.folders ? qsTr("Select folder") : qsTr("Open")
                    onClicked: form.submit()
                }
            }
            RowLayout {
                visible: form.question
                Layout.fillWidth: true
                Layout.topMargin: Theme.spaceSmall + Theme.spaceTiny
                Layout.leftMargin: Theme.spaceMedium
                Layout.rightMargin: Theme.spaceMedium
                spacing: Theme.spaceSmall
                Field {
                    id: folderName
                    implicitHeight: Theme.navigationHeight
                    objectName: "pickerFolderName"
                    visible: form.creating
                    Layout.fillWidth: true
                    placeholderText: qsTr("New folder")
                    Accessible.name: placeholderText
                    onAccepted: if (length) form.create()
                }
                ColumnLayout {
                    visible: !!form.replacement
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    spacing: Theme.spaceTiny
                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Replace existing file?")
                        textFormat: Text.PlainText
                        font.weight: Font.Medium
                        color: Theme.emphasis
                        wrapMode: Text.Wrap
                    }
                    Label {
                        Layout.fillWidth: true
                        text: form.replacement?.name ?? ""
                        textFormat: Text.PlainText
                        color: Theme.text
                        wrapMode: Text.WrapAnywhere
                    }
                    Label {
                        id: parentPath
                        Layout.fillWidth: true
                        text: form.replacement?.parentPath ?? ""
                        textFormat: Text.PlainText
                        font.pointSize: Theme.smallPointSize
                        color: Theme.secondary
                        elide: Text.ElideMiddle
                        HoverHandler { id: pathHover }
                        ThemedToolTip {
                            visible: pathHover.hovered && parentPath.truncated
                            text: parentPath.text
                        }
                    }
                }
                PickerButton {
                    id: decline
                    objectName: "pickerDecline"
                    text: qsTr("Cancel")
                    onClicked: form.dismiss()
                }
                PickerButton {
                    objectName: "pickerConfirm"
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
