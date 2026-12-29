pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: view
    required property var backend
    // One inspector serves all tabs. A fresh query must not present another
    // tab's snapshot, even while the previous record is still in the client.
    property var activeTab: null
    readonly property var record: activeTab && activeTab.evidenceId !== backend.evidence.id
                                  ? ({}) : backend.evidence
    readonly property string scriptLanguage: objects.model?.[objects.currentIndex]?.scriptLanguage || ""
    readonly property bool scriptMode: ["lua", "java", "python", "web", "wasm", "cil"].includes(scriptLanguage)
    readonly property bool hasComponents: scriptLanguage === "java" || scriptLanguage === "python"
    readonly property var scriptActions: {
        if (!scriptMode) return []
        if (scriptLanguage === "web") return ["functions", "source"]
        return hasComponents ? ["components", "functions", "source", "instructions"]
                             : ["functions", "source", "instructions"]
    }
    readonly property bool scriptRecord: record.representation === "script-list" || record.representation === "script-read"
    readonly property bool nativeLocation: !scriptRecord && !scriptMode && !!record.hasWorkbenchLocation
    readonly property bool documentLocation: record.representation === "script-read" && !!scriptPage && !!record.hasDocumentLocation
    readonly property bool choosing: (!scriptRecord || documentLocation) && !!record.workbenches?.length
    // The reply can insert choices below the fold. Only reveal them
    // when they arrive, not on later edits or switches between tabs.
    onChoosingChanged: if (choosing) Qt.callLater(revealProjects)
    function revealProjects() {
        if (!projects.visible) return
        projects.forceLayout()
        fields.ensurePolished()
        // With a large font even the explanation can fill a short panel.
        // Leave at least the first path in view, without picking it.
        page.revealItem(projects.height <= page.availableHeight
                        ? projects : projectRows.itemAt(0))
    }
    readonly property var scriptLabels: ({components: qsTr("Components"), functions: qsTr("Functions"),
                                         source: qsTr("Source"), instructions: qsTr("Instructions")})
    function validId(value) {
        return Number.isInteger(value) && value >= 0 && value <= 2147483647
    }
    function rowLabel(mode, offset) {
        return mode === "instructions" ? qsTr("VM row %1").arg(offset + 1) : qsTr("L%1").arg(offset + 1)
    }
    function findInDocument() {
        scriptFilter.forceActiveFocus(Qt.ShortcutFocusReason)
        scriptFilter.selectAll()
        // Wheel scrolling may have hidden the already focused field.
        page.revealItem(searchTools)
    }
    // A long source line can cross local snapshot pages. Keep only the
    // complete first-line header, never parse a continuation as an action.
    property var readHeader: null
    onRecordChanged: {
        if (record.id !== readHeader?.id) readHeader = null
        if (record.offset || record.representation !== "script-read") return
        const end = record.text?.indexOf("\n") ?? -1
        readHeader = record.nextOffset >= 0 && end > 0
                   ? {id: record.id, line: record.text.slice(0, end)} : null
    }
    // File pages and tool pages have different offsets. A list or a JSON
    // response needs the entire record; a header-plus-text read does not.
    readonly property var scriptPage: {
        if (!scriptMode || !scriptRecord || !record.id || record.objectId !== objects.currentValue
                || record.complete !== true || record.successful !== true || record.issue || !record.revision
                || !record.arguments)
            return null
        const list = record.representation === "script-list"
        const request = record.arguments
        const text = record.text || ""
        const end = text.indexOf("\n")
        const continuation = record.offset > 0
        if (continuation && (list || readHeader?.id !== record.id)) return null
        if (!continuation && record.nextOffset >= 0 && (list || end < 0)) return null
        const header = continuation ? readHeader.line
                     : list || end < 0 ? text : text.slice(0, end)
        let result
        try { result = JSON.parse(header) } catch (error) { return null }
        if (!result || result.revision !== record.revision || result.language !== scriptLanguage
                || !validId(result.offset) || result.offset !== (request.offset ?? 0)
                || typeof result.complete !== "boolean"
                || (!result.complete && (!validId(result.next_offset) || result.next_offset <= result.offset)))
            return null
        const matches = list && request.part === "matches"
        const mode = list && !matches ? (request.part ?? "functions") : result.view
        if (!scriptActions.includes(mode)) return null
        const member = result.component
        if (mode !== "components" && (!hasComponents ? member != null : !validId(member)))
            return null
        if (request.component !== undefined && request.component !== member)
            return null
        const next = result.complete || record.nextOffset >= 0 ? null : result.next_offset
        if (!list) {
            if (!["source", "instructions"].includes(mode) || !validId(result.function)
                    || (request.view !== undefined && request.view !== mode)
                    || (request.function !== undefined && request.function !== result.function))
                return null
            // Manual reads use header + body. A citation may be an intact
            // JSON page instead; neither form is a native address.
            const body = continuation ? text : end < 0 ? result.text : text.slice(end + 1)
            if (typeof body !== "string") return null
            const first = scriptLanguage === "web" && validId(result.original_line) && result.original_line > 0
                ? result.original_line - 1 : result.offset
            const name = [result.name || result.function, rowLabel(mode, first)].join(" · ")
            return {mode, member, fn: result.function, name, next, text: body,
                    dialect: typeof result.dialect === "string" ? result.dialect : ""}
        }
        const rows = result.rows
        const columns = result.columns
        const filter = request.filter ?? ""
        if (typeof filter !== "string" || !Array.isArray(columns) || columns[0] !== "id" || columns[1] !== "name"
                || !Array.isArray(rows) || !validId(result.total) || result.offset + rows.length > result.total
                || result.complete !== (result.offset + rows.length === result.total)
                || (!result.complete && next !== result.offset + rows.length)
                || !rows.every(row => Array.isArray(row) && row.length === columns.length
                                      && validId(row[0]) && typeof row[1] === "string"))
            return null
        if (matches) {
            if (!filter || result.part !== "matches" || !["source", "instructions"].includes(mode)
                    || request.view !== mode || columns.length !== 4 || columns[2] !== "offset" || columns[3] !== "text"
                    || !rows.every(row => validId(row[2]) && typeof row[3] === "string"
                                          && (scriptLanguage !== "web" || row[0] === 0)))
                return null
        } else if (!["components", "functions"].includes(mode)
                   || (result.part !== undefined && result.part !== mode) || request.view !== undefined
                   || columns[2] === "offset") {
            return null
        }
        return {mode, matches, filter, member: mode === "components" ? null : member,
                next, rows, columns, offset: result.offset, total: result.total}
    }
    // Never replay arbitrary arguments or treat a display name as a location.
    property var openingResult: null
    property var returnList: null
    function inspectScript(mode, member, fn, offset, filter = "") {
        const names = mode === "components" || mode === "functions"
        const list = names || !!filter
        const request = names ? {part: mode} : {view: mode}
        if (filter) {
            if (!names) request.part = "matches"
            request.filter = filter
        }
        if (hasComponents && mode !== "components" && member != null) request.component = member
        if (!list && fn != null) request.function = fn
        if (offset != null) request.offset = offset
        // Only a new read of this result can inherit its way back. A
        // citation, or an inventory on another object, has its own context.
        const origin = scriptPage?.filter
            ? {id: record.id, scope: scriptPage.mode, filter: scriptPage.filter} : returnList
        openingResult = !list && origin
            ? {objectId: objects.currentValue, request, origin, tabbed: !!activeTab} : null
        backend.inspectObject(objects.currentValue, JSON.stringify(request), list ? "script-list" : "script-read")
    }
    readonly property string targetLabel: scriptPage
        ? [scriptPage.matches ? qsTranslate("CodeEditor", "Find") : null, scriptLabels[scriptPage.mode],
           scriptPage.name || scriptPage.fn].filter(item => item != null).join(" · ")
        : record.address || record.tool || ""
    readonly property string displayText: {
        const text = record.text || ""
        if (scriptRecord) return scriptPage?.text ?? text
        const end = text.indexOf("\n")
        if ((record.offset || 0) === 0 && end > 0) {
            try {
                const header = JSON.parse(text.slice(0, end))
                if (header.revision === record.revision && (header.representation || header.address))
                    return text.slice(end + 1)
            } catch (error) { /* Ordinary source has no metadata line. */ }
        }
        return text
    }
    // Format only an intact table. Pages, historical errors and future
    // formats stay selectable as the original snapshot. Row strings are
    // never navigation destinations; only the verified record can open.
    readonly property var references: {
        if (record.representation !== "xrefs" || record.issue || record.offset > 0 || record.nextOffset >= 0)
            return null
        let result
        try { result = JSON.parse(displayText) } catch (error) { return null }
        if (!result || !Array.isArray(result.columns) || !Array.isArray(result.rows)
                || result.columns.length !== 3
                || (result.revision !== undefined && result.revision !== record.revision))
            return null
        const incoming = result.columns.includes("from")
        const address = result.columns.indexOf(incoming ? "from" : "to")
        const kind = result.columns.indexOf("kind")
        const location = result.columns.indexOf("location")
        if (address < 0 || kind < 0 || location < 0
                || !result.rows.every(row => Array.isArray(row) && row.length === 3
                                      && row.every(cell => typeof cell === "string")))
            return null
        const total = result.total ?? result.rows.length
        if (!Number.isSafeInteger(total) || total < result.rows.length)
            return null
        return {incoming, address, kind, location, total, rows: result.rows}
    }
    property bool rawReferences: false
    Keys.onPressed: event => {
        if (event.key !== Qt.Key_X || event.modifiers !== Qt.NoModifier || event.isAutoRepeat
                || query.activeFocus || scriptFilter.activeFocus || rename.activeFocus || choosing || record.representation !== "xrefs"
                || !openInWorkbench.visible || !openInWorkbench.enabled)
            return
        event.accepted = true
        openInWorkbench.click()
    }
    spacing: Theme.spaceSmall

    // A project chooser, a hint and a draft can be taller than the
    // entire rail. They scroll with the text, not on top of it.
    FormScrollView {
        id: page; objectName: "evidencePage"
        horizontalInset: 0
        Layout.fillWidth: true; Layout.fillHeight: true
        ColumnLayout {
            id: fields
            width: page.availableWidth
            spacing: Theme.spaceSmall
            ChoiceField {
                id: objects; objectName: "evidenceObjects"
                Layout.fillWidth: true; textRole: "name"; valueRole: "id"
                // Discovering a document's language republishes the object
                // list. A ComboBox resets to row zero when its model changes.
                readonly property var choices: view.backend.activeProject.objects || []
                property bool restoring: false
                onChoicesChanged: {
                    const previous = currentValue
                    const index = choices.findIndex(item => item.id === previous)
                    restoring = index >= 0
                    model = choices
                    if (restoring) {
                        currentIndex = index
                    } else {
                        const target = view.activeTab?.draft?.objectId || view.activeTab?.objectId
                                       || view.record.objectId || view.backend.selectedObjectId
                        const selected = choices.findIndex(item => item.id === target)
                        if (selected >= 0) currentIndex = selected
                    }
                    restoring = false
                }
                Accessible.name: qsTr("Analysis object for evidence")
            }
            GridLayout {
                visible: view.scriptMode
                Layout.fillWidth: true; Layout.minimumWidth: 0
                columnSpacing: Theme.spaceSmall; rowSpacing: Theme.spaceTiny
                columns: page.availableWidth >= memberField.preferred + functionField.preferred + columnSpacing ? 2 : 1
                component ScriptField: Field {
                    id: input
                    Layout.minimumWidth: 0; Layout.fillWidth: true; Layout.preferredWidth: preferred
                    readonly property TextMetrics prompt: TextMetrics { font: input.font; text: input.placeholderText }
                    readonly property int inset: 10
                    readonly property int preferred: Math.ceil(prompt.advanceWidth) + 2 * inset
                    implicitWidth: preferred
                    // Once filled, keep the kind of ID visible without
                    // making the field wider or moving the typed digits.
                    // Measure the digits independently of the padding that
                    // reserves room for the label. Using contentWidth here
                    // feeds the padding change back into the visibility test.
                    readonly property TextMetrics digits: TextMetrics { font: input.font; text: input.text }
                    readonly property bool showKind: text.length > 0 &&
                        Math.ceil(digits.advanceWidth) + kind.implicitWidth + Theme.spaceSmall + 2 * inset <= width
                    readonly property real extra: showKind ? kind.implicitWidth + Theme.spaceSmall : 0
                    leftPadding: inset + (LayoutMirroring.enabled ? extra : 0)
                    rightPadding: inset + (LayoutMirroring.enabled ? 0 : extra)
                    horizontalAlignment: TextInput.AlignLeft
                    Label {
                        id: kind
                        anchors.right: parent.right
                        anchors.rightMargin: input.inset
                        anchors.verticalCenter: parent.verticalCenter
                        visible: input.showKind
                        textFormat: Text.PlainText
                        text: input.placeholderText
                        color: Theme.quiet
                        font.pointSize: Theme.smallPointSize
                        Accessible.ignored: true
                    }
                    readonly property var number: text.length ? Number(text) : null
                    inputMethodHints: Qt.ImhDigitsOnly
                    validator: RegularExpressionValidator { regularExpression: /[0-9]{0,10}/ }
                    Accessible.name: placeholderText
                }
                ScriptField {
                    id: memberField; objectName: "scriptComponent"
                    visible: view.hasComponents
                    placeholderText: qsTr("Component ID")
                    onTextEdited: functionField.clear()
                }
                ScriptField {
                    id: functionField; objectName: "scriptFunction"
                    placeholderText: qsTr("Function ID")
                }
            }
            Connections {
                target: objects
                function onCurrentValueChanged() {
                    if (objects.restoring) return
                    memberField.clear()
                    functionField.clear()
                    scriptFilter.clear()
                    scriptScope.currentIndex = 0
                    view.returnList = null
                }
            }
            Field { id: query; objectName: "evidenceQuery"; visible: !view.scriptMode; Layout.fillWidth: true; placeholderText: qsTr("Function name or address, e.g. 0x140001000") }
            GridLayout {
                id: scriptViews
                visible: view.scriptMode
                Layout.fillWidth: true; Layout.minimumWidth: 0
                // Keep the two member actions together above the two views.
                columns: view.scriptActions.length === 3 ? 3 : 2
                columnSpacing: Theme.spaceTiny; rowSpacing: Theme.spaceTiny
                uniformCellWidths: true
                Repeater {
                    model: view.scriptActions
                    ActionButton {
                        required property string modelData
                        objectName: "inspect_" + modelData
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        quiet: true; wrapLabel: true
                        glyph: scriptViews.width / scriptViews.columns < 125 ? ""
                               : modelData === "components" ? "folder"
                               : modelData === "functions" ? "outline"
                               : modelData === "source" ? "code" : "list_selection"
                        glyphColor: Theme.highContrast ? foreground
                                    : modelData === "components" ? Theme.folderRowInk
                                    : modelData === "source" ? Theme.workbenchInk : Theme.chatRowInk
                        text: view.scriptLabels[modelData]
                        checked: view.scriptPage?.mode === modelData && !view.scriptPage.matches
                        enabled: !view.backend.reviewBusy && !view.backend.evidenceBusy && !!objects.currentValue
                                 && (modelData === "components" || memberField.number == null || view.validId(memberField.number))
                                 && (modelData === "components" || modelData === "functions"
                                     || functionField.number == null || view.validId(functionField.number))
                        onClicked: view.inspectScript(modelData, memberField.number, functionField.number)
                    }
                }
            }
            // One explicit search, not a saved snapshot per keystroke.
            // Keep the scope and submit action on the field, separate from
            // the direct ID reads above it.
            InputSurface {
                visible: view.scriptMode
                Layout.fillWidth: true; Layout.minimumWidth: 0
                implicitHeight: searchTools.implicitHeight
                focused: scriptFilter.activeFocus
                hovered: scriptFilter.hovered
                GridLayout {
                    id: searchTools
                    anchors.fill: parent
                    anchors.leftMargin: Theme.spaceTiny; anchors.rightMargin: Theme.spaceTiny
                    columnSpacing: Theme.spaceTiny; rowSpacing: 0
                    columns: width >= scriptScope.fittingWidth + searchButton.implicitWidth
                                      + 3 * columnSpacing + 1 + 4 * Theme.iconFaceSize ? 4 : 2
                    QueryField {
                        id: scriptFilter; objectName: "scriptFilter"
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        background: null; inset: Theme.spaceSmall; glyph: ""
                        placeholderText: qsTranslate("CodeEditor", "Find")
                        horizontalAlignment: TextInput.AlignLeft
                        Accessible.description: scriptScope.currentText
                        onAccepted: if (searchButton.enabled) searchButton.click()
                        Keys.onEscapePressed: event => {
                            if (length && !inputMethodComposing) clear()
                            else event.accepted = false
                        }
                        Keys.onDownPressed: event => {
                            event.accepted = !inputMethodComposing && table.focusResult(0)
                        }
                    }
                    ActionButton {
                        id: searchButton; objectName: "scriptSearch"
                        glyph: "search"; glyphColor: Theme.activityInk
                        hint: scriptFilter.placeholderText + " · " + scriptScope.currentText
                        enabled: !view.backend.evidenceBusy && !view.backend.reviewBusy && !!objects.currentValue
                                 && scriptFilter.length > 0 && !scriptFilter.inputMethodComposing
                                 && (scriptScope.currentValue === "components" || memberField.number == null
                                     || view.validId(memberField.number))
                        onClicked: view.inspectScript(scriptScope.currentValue, memberField.number, null,
                                                      null, scriptFilter.text)
                    }
                    Rectangle {
                        visible: searchTools.columns === 4
                        implicitWidth: 1; implicitHeight: Theme.iconSize
                        color: Theme.highContrast ? Theme.border : Theme.inputLine
                    }
                    ChoiceField {
                        id: scriptScope; objectName: "scriptScope"
                        Layout.columnSpan: searchTools.columns === 4 ? 1 : 2
                        Layout.fillWidth: searchTools.columns === 2
                        Layout.minimumWidth: 0; Layout.preferredWidth: fittingWidth
                        quiet: true
                        font.pointSize: Theme.smallPointSize
                        textRole: "title"; valueRole: "id"
                        readonly property var choices: view.scriptActions.map(id => ({id, title: view.scriptLabels[id]}))
                        onChoicesChanged: {
                            const before = currentValue
                            model = choices
                            choose(before)
                        }
                        function choose(scope) { currentIndex = Math.max(0, view.scriptActions.indexOf(scope)) }
                        popup.x: mirrored ? 0 : width - popup.width
                        Accessible.name: qsTranslate("GitHistoryDialog", "Search by")
                        onActivated: scriptFilter.forceActiveFocus(Qt.ShortcutFocusReason)
                    }
                }
            }
            Flow {
                visible: !view.scriptMode
                Layout.fillWidth: true; spacing: 6
                Repeater {
                    model: view.scriptMode ? [] : [{id:"c",title:qsTr("Pseudocode")},{id:"disasm",title:qsTr("Disassembly")},{id:"xrefs",title:qsTr("Cross references")},{id:"cfg",title:qsTr("Control flow") }]
                    // A view switch: quiet tool buttons, the shown view checked.
                    ActionButton {
                        required property var modelData
                        objectName: "inspect_" + modelData.id
                        width: Math.min(implicitWidth, parent.width)
                        quiet: true; wrapLabel: true
                        text: modelData.title
                        checked: view.record.representation === modelData.id
                        enabled: !view.backend.reviewBusy && !view.backend.evidenceBusy && !!objects.currentValue && query.text.trim().length > 0
                        onClicked: {
                            // Keep X local to this rail. The query can include the
                            // letter x, and selecting a tab must not open a window.
                            if (modelData.id === "xrefs")
                                view.forceActiveFocus(Qt.MouseFocusReason)
                            view.backend.inspectObject(objects.currentValue, query.text, modelData.id)
                        }
                    }
                }
            }
            Label {
                textFormat: Text.PlainText
                Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.secondary; font.pointSize: Theme.smallPointSize
                text: view.backend.evidenceBusy ? qsTr("Reading and saving evidence…") : view.record.id
                      ? qsTr("%1 · %2\nAnalysis revision %3 · %4").arg(view.record.objectName).arg(view.targetLabel).arg(view.record.revision || "—").arg(new Date(view.record.createdAt).toLocaleString(Qt.locale(), Locale.ShortFormat))
                      : qsTr("Read a function, or click an evidence link in an answer.")
            }
            Label { textFormat: Text.PlainText; visible: !!view.record.issue; text: view.record.issue || ""; color: Theme.error; wrapMode: Text.Wrap; Layout.fillWidth: true }
            Flow {
                spacing: 6
                visible: !!view.record.id; Layout.fillWidth: true
                ActionButton {
                    width: Math.min(implicitWidth, parent.width); wrapLabel: true
                    quiet: true; glyph: "plus"; glyphColor: Theme.activityInk
                    text: qsTr("Attach as reference")
                    onClicked: view.backend.attachEvidence(view.record.id)
                }
                ActionButton {
                    width: Math.min(implicitWidth, parent.width); wrapLabel: true
                    id: openInWorkbench
                    objectName: "openEvidenceInGui"; visible: view.nativeLocation || view.documentLocation; quiet: true; glyph: "float"; glyphColor: Theme.workbenchInk
                    text: view.record.representation === "xrefs" ? qsTr("Open references in NeverD")
                                                               : qsTr("Open in the NeverD workbench")
                    hint: view.record.representation === "xrefs" ? text + "  ·  X" : text
                    enabled: !view.backend.evidenceBusy
                    onClicked: view.backend.openEvidenceInGui(view.record.id)
                }
            }
            Label {
                visible: !!view.record.workbenchHint && !view.record.issue; Layout.fillWidth: true
                text: view.record.workbenchHint || ""
                textFormat: Text.PlainText; color: Theme.secondary; wrapMode: Text.Wrap
            }
            Column {
                id: projects
                visible: view.choosing
                spacing: Theme.spaceSmall
                Layout.fillWidth: true; Layout.minimumWidth: 0
                Label {
                    width: page.availableWidth
                    text: qsTr("Choose the workbench project for this build. The saved evidence stays in its original project.")
                    textFormat: Text.PlainText; color: Theme.secondary; wrapMode: Text.Wrap
                }
                Repeater {
                    id: projectRows
                    model: view.record.workbenches || []
                    ActionButton {
                        required property int index
                        required property string modelData
                        text: modelData; wrapLabel: true
                        glyph: "file"; glyphColor: Theme.workbenchInk
                        glyphSize: Theme.iconSize - 2
                        width: page.availableWidth
                        // Resolve wrapped captions before the column is revealed.
                        Component.onCompleted: contentItem.ensurePolished()
                        onClicked: view.backend.openEvidenceInGui(view.record.id, index)
                    }
                }
            }
            GridLayout {
                id: proposal
                visible: view.nativeLocation
                Layout.fillWidth: true; Layout.minimumWidth: 0
                rowSpacing: Theme.spaceTiny; columnSpacing: Theme.spaceSmall
                // The placeholder is stable as the user types a longer name.
                readonly property TextMetrics prompt: TextMetrics {
                    font: rename.font; text: rename.placeholderText
                }
                columns: page.availableWidth >= Math.ceil(prompt.advanceWidth)
                    + rename.leftPadding + rename.rightPadding + columnSpacing
                    + suggest.implicitWidth ? 2 : 1
                Field {
                    id: rename; objectName: "proposedName"
                    Layout.minimumWidth: 0; Layout.fillWidth: true
                    placeholderText: qsTr("New function name")
                }
                ActionButton {
                    id: suggest; objectName: "proposeRename"
                    Layout.minimumWidth: 0; Layout.maximumWidth: page.availableWidth
                    Layout.fillWidth: proposal.columns === 1
                    wrapLabel: true; text: qsTr("Propose rename")
                    enabled: !view.backend.reviewBusy && !view.backend.evidenceBusy && rename.text.trim().length > 0
                    onClicked: view.backend.proposeRename(view.record.id, rename.text)
                }
            }
            ColumnLayout {
                id: table
                Layout.fillWidth: true; Layout.minimumWidth: 0
                visible: !!view.references || scriptList
                spacing: Theme.spaceTiny
                // Bound delegate count, even for a full evidence page.
                readonly property int pageSize: 24
                property int first: 0
                property int picked: -1
                readonly property bool scriptList: !!view.scriptPage?.rows
                readonly property var rows: view.references?.rows || view.scriptPage?.rows || []
                readonly property int total: view.references?.total ?? view.scriptPage?.total ?? 0
                // Slice each kind from its own page. A match's third cell
                // is a row number, not an inventory status or a reference.
                function windowOf(items) {
                    return view.rawReferences || !items ? [] : items.slice(first, first + pageSize)
                }
                function resultAt(index) {
                    return matchRows.itemAt(index) || scriptRows.itemAt(index)?.nameButton
                }
                function focusResult(index) {
                    const target = index < 0 ? scriptFilter : resultAt(index)
                    if (!target?.enabled) return false
                    target.forceActiveFocus(Qt.TabFocusReason)
                    return true
                }
                function stepResult(index) {
                    // Arrow keys can browse the whole saved snapshot, never
                    // request a new page of evidence on the user's behalf.
                    const previous = index < 0 && first > 0
                    if (previous || (index === pageSize && first + pageSize < rows.length)) {
                        picked = -1
                        first += previous ? -pageSize : pageSize
                        fields.ensurePolished()
                        index = previous ? pageSize - 1 : 0
                    }
                    focusResult(index)
                }
                function revealResult() {
                    const result = resultAt(picked)
                    if (!result) return
                    fields.ensurePolished()
                    page.revealItem(result)
                }
                component ResultButton: ActionButton {
                    required property int rowIndex
                    Layout.fillWidth: true; Layout.minimumWidth: 0
                    quiet: true; wrapLabel: true
                    Keys.onUpPressed: table.stepResult(rowIndex - 1)
                    Keys.onDownPressed: table.stepResult(rowIndex + 1)
                    Keys.onEscapePressed: table.focusResult(-1)
                    Keys.onReturnPressed: click()
                    Keys.onEnterPressed: click()
                }
                onRowsChanged: if (view.references) first = 0
                function turn(by, keyboard) {
                    picked = -1
                    first += by * pageSize
                    if (keyboard && (!backPage.enabled || !nextPage.enabled))
                        (backPage.enabled ? backPage : nextPage).forceActiveFocus(Qt.TabFocusReason)
                    // The new page may have a different height. Reveal the
                    // rows, not just the heading at the bottom of the form.
                    Qt.callLater(revealPage)
                }
                function revealPage() {
                    fields.ensurePolished()
                    page.revealItem(table)
                }
                RowLayout {
                    Layout.fillWidth: true; Layout.minimumWidth: 0
                    spacing: Theme.spaceTiny
                    Label {
                        textFormat: Text.PlainText
                        objectName: "referenceHeading"
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        text: view.scriptPage?.rows ? [view.scriptLabels[view.scriptPage.mode], view.scriptPage.filter]
                                                        .filter(Boolean).join(" · ")
                              : view.references?.incoming ? qsTr("Incoming references") : qsTr("Outgoing references")
                        wrapMode: table.scriptList ? Text.NoWrap : Text.Wrap
                        elide: table.scriptList ? Text.ElideMiddle : Text.ElideNone
                        color: Theme.text; font.weight: Font.DemiBold
                        HoverHandler { id: titleHover }
                        ThemedToolTip { visible: titleHover.hovered && parent.truncated; text: parent.text }
                    }
                    Label {
                        objectName: "referenceCount"
                        textFormat: Text.PlainText
                        color: Theme.secondary; font.pointSize: Theme.smallPointSize
                        visible: !pager.visible || (!table.scriptList && table.rows.length < table.total)
                        text: view.scriptPage?.rows && table.rows.length && table.rows.length < table.total
                              ? (view.scriptPage.offset + 1) + "–" + (view.scriptPage.offset + table.rows.length)
                                + " / " + table.total
                              : table.rows.length < table.total
                              ? table.rows.length + " / " + table.total : table.rows.length
                    }
                    ActionButton {
                        objectName: "toggleRawReferences"
                        glyph: "code"; groupedTool: true
                        hint: qsTr("Show raw data"); checked: view.rawReferences
                        onClicked: view.rawReferences = !view.rawReferences
                    }
                }
                Label {
                    textFormat: Text.PlainText
                    objectName: "referenceEmpty"
                    visible: !view.rawReferences && !table.rows.length
                    Layout.fillWidth: true; wrapMode: Text.Wrap; color: Theme.secondary
                    text: table.scriptList ? qsTr("No results.") : qsTr("No references found.")
                }
                Rectangle {
                    visible: !view.rawReferences && table.rows.length > 0
                    Layout.fillWidth: true; implicitHeight: 1
                    color: Theme.tableRule
                }
                Repeater {
                    id: matchRows
                    model: view.scriptPage?.matches ? table.windowOf(view.scriptPage.rows) : []
                    ResultButton {
                        id: hit
                        required property var modelData
                        required property int index
                        objectName: "scriptMatch" + index
                        rowIndex: index
                        enabled: !!view.scriptPage?.matches && !view.backend.evidenceBusy && !view.backend.reviewBusy
                        checked: table.picked === index
                        readonly property string location: view.rowLabel(view.scriptPage?.mode, modelData[2])
                        readonly property string title: modelData[1] + (view.scriptLanguage === "web" ? "" : " · " + modelData[0])
                        text: title + " · " + location + "\n" + modelData[3]
                        hint: ""
                        Accessible.name: text
                        contentItem: GridLayout {
                            id: metadata
                            // Give a long translated position its own line,
                            // without squeezing out the function name.
                            readonly property bool stacked: width < position.implicitWidth + arrow.implicitWidth
                                + 2 * columnSpacing + Math.min(name.implicitWidth, 3 * Theme.baseMetrics.height)
                            columns: stacked ? 2 : 3
                            columnSpacing: Theme.spaceSmall; rowSpacing: Theme.spaceTiny
                            Label {
                                id: name
                                objectName: "scriptMatchTitle" + hit.index
                                Layout.row: 0; Layout.column: 0
                                Layout.fillWidth: true; Layout.minimumWidth: 0
                                text: hit.title
                                textFormat: Text.PlainText; elide: Text.ElideMiddle
                                horizontalAlignment: Text.AlignLeft
                                color: hit.enabled ? Theme.secondary : Theme.disabledText
                                font.pointSize: Theme.smallPointSize
                            }
                            Label {
                                id: position
                                Layout.row: metadata.stacked ? 1 : 0
                                Layout.column: metadata.stacked ? 0 : 1
                                Layout.columnSpan: metadata.stacked ? 2 : 1
                                Layout.fillWidth: metadata.stacked; Layout.minimumWidth: 0
                                text: hit.location
                                textFormat: Text.PlainText; wrapMode: Text.Wrap
                                horizontalAlignment: Text.AlignLeft
                                color: hit.enabled ? Theme.activityInk : Theme.disabledText
                                font.pointSize: Theme.smallPointSize
                                font.features: ({ "tnum": 1 })
                            }
                            PickerLabel {
                                id: excerpt
                                Layout.row: metadata.stacked ? 2 : 1
                                Layout.column: 0; Layout.columnSpan: 2
                                Layout.fillWidth: true; Layout.minimumWidth: 0
                                fullText: hit.modelData[3]
                                words: [view.scriptPage?.filter || ""]
                                highlighted: hit.checked
                                font.family: "JetBrains Mono NL"
                                color: hit.foreground
                            }
                            Icon {
                                id: arrow
                                Layout.row: 0; Layout.column: metadata.columns - 1
                                Layout.rowSpan: metadata.stacked ? 1 : 2
                                name: "chevron_right"
                                color: hit.hovered || hit.visualFocus ? hit.foreground : Theme.quiet
                            }
                        }
                        ThemedToolTip {
                            visible: (hit.hovered || hit.visualFocus) && (name.truncated || excerpt.clipped)
                            text: hit.text
                        }
                        onClicked: {
                            const item = view.scriptPage
                            if (!item?.matches) return
                            table.picked = index
                            view.inspectScript(item.mode, item.member, modelData[0], modelData[2])
                        }
                    }
                }
                Repeater {
                    id: scriptRows
                    model: view.scriptPage?.matches ? [] : table.windowOf(view.scriptPage?.rows)
                    RowLayout {
                        id: item
                        required property var modelData
                        required property int index
                        property alias nameButton: rowName
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        spacing: Theme.spaceTiny
                        enabled: !!view.scriptPage && !view.backend.evidenceBusy && !view.backend.reviewBusy
                        readonly property bool member: view.scriptPage?.mode === "components"
                        readonly property int key: modelData[0]
                        readonly property string nextView: {
                            if (member) return "functions"
                            const columns = view.scriptPage?.columns
                            if (!columns) return ""
                            for (const pair of [["source_lines", "source"], ["instructions", "instructions"]]) {
                                const count = modelData[columns.indexOf(pair[0])]
                                if (view.validId(count) && count && view.scriptActions.includes(pair[1]))
                                    return pair[1]
                            }
                            return ""
                        }
                        // Selecting the name only fills the form. The separate
                        // arrow opens the member or the best available body.
                        ResultButton {
                            id: rowName
                            objectName: "scriptRow" + item.index
                            rowIndex: item.index
                            glyph: item.member ? "file" : "code"; glyphColor: Theme.activityInk
                            text: item.modelData[1] + "  ·  " + item.key
                            checked: item.member ? item.key === memberField.number
                                     : item.key === functionField.number && (view.scriptPage?.member ?? null) === memberField.number
                            onClicked: {
                                if (!view.scriptPage?.rows) return
                                memberField.text = item.member ? String(item.key) : String(view.scriptPage.member ?? "")
                                functionField.text = item.member ? "" : String(item.key)
                                const field = item.member ? memberField : functionField
                                field.forceActiveFocus(Qt.OtherFocusReason)
                                field.selectAll()
                                page.scrollToStart()
                            }
                        }
                        ActionButton {
                            objectName: "scriptRead" + item.index
                            visible: !!item.nextView
                            quiet: true; glyph: "forward"
                            hint: (view.scriptLabels[item.nextView] || "") + " · " + item.modelData[1]
                            onClicked: {
                                if (!view.scriptPage?.rows || !item.nextView) return
                                table.picked = item.index
                                view.inspectScript(item.nextView, item.member ? item.key : view.scriptPage.member,
                                                   item.member ? null : item.key)
                            }
                        }
                    }
                }
                Repeater {
                    model: table.windowOf(view.references?.rows)
                    Rectangle {
                        id: entry
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        implicitHeight: values.implicitHeight + 2 * Theme.spaceTiny
                        radius: Theme.iconFaceRadius
                        color: hover.hovered ? Theme.hover : "transparent"
                        border.width: Theme.highContrast && hover.hovered ? 1 : 0
                        border.color: Theme.toolHoverBorder
                        Behavior on color {
                            enabled: Theme.motionAllowed
                            ColorAnimation { duration: 90 }
                        }
                        // Track both lines without taking a selection drag
                        // from the address or turning a snapshot into a link.
                        HoverHandler { id: hover }
                        ColumnLayout {
                            id: values
                            x: Theme.spaceSmall; y: Theme.spaceTiny
                            width: Math.max(0, entry.width - 2 * x)
                            spacing: Theme.spaceTiny
                            RowLayout {
                                Layout.fillWidth: true; Layout.minimumWidth: 0
                                spacing: Theme.spaceSmall
                                TextEdit {
                                    objectName: "referenceAddress" + entry.index
                                    Layout.fillWidth: true; Layout.minimumWidth: 0
                                    text: view.references ? entry.modelData[view.references.address] : ""
                                    readOnly: true; selectByMouse: true; textFormat: TextEdit.PlainText
                                    horizontalAlignment: TextEdit.AlignLeft
                                    wrapMode: TextEdit.Wrap; color: Theme.activityInk
                                    font.family: "JetBrains Mono NL"; font.pointSize: Theme.codePointSize
                                    selectedTextColor: Theme.passageSelectionText; selectionColor: Theme.passageSelection
                                }
                                Label {
                                    Layout.maximumWidth: Math.max(1, table.width * 0.42)
                                    text: view.references ? entry.modelData[view.references.kind] : ""
                                    textFormat: Text.PlainText; wrapMode: Text.Wrap
                                    color: Theme.secondary; font.pointSize: Theme.smallPointSize
                                }
                            }
                            TextEdit {
                                objectName: "referenceLocation" + entry.index
                                Layout.fillWidth: true; Layout.minimumWidth: 0
                                text: view.references ? entry.modelData[view.references.location] : ""
                                visible: text.length > 0
                                readOnly: true; selectByMouse: true; textFormat: TextEdit.PlainText
                                horizontalAlignment: TextEdit.AlignLeft
                                wrapMode: TextEdit.Wrap; color: Theme.text
                                font: Theme.baseFont
                                selectedTextColor: Theme.passageSelectionText; selectionColor: Theme.passageSelection
                            }
                        }
                    }
                }
            }
            MarkdownView {
                id: article; objectName: "evidenceText"
                visible: !table.visible || view.rawReferences
                Layout.fillWidth: true; Layout.minimumWidth: 0
                source: visible ? view.displayText : ""
                sourceLanguage: visible && view.scriptPage?.fn != null
                    ? documentModel.documentLanguage(view.scriptLanguage, view.scriptPage.dialect,
                                                     view.scriptPage.mode, view.scriptPage.fn) : ""
                markdown: false; font.family: "JetBrains Mono NL"
                canReference: true; canAskSide: true
                onReferenceRequested: text => view.backend.attachSelection(text, view.record.objectName + " · " + view.targetLabel)
                onSideQuestionRequested: text => view.backend.createSideChatFromSelection(text)
                onLinkRequested: link => { if (!view.scriptRecord) view.backend.openTextLink(link) }
            }
            ActionButton {
                objectName: "scriptNext"
                visible: view.scriptPage?.next != null
                         && (!pager.visible || table.first + table.pageSize >= table.rows.length)
                enabled: !view.backend.evidenceBusy && !view.backend.reviewBusy
                Layout.maximumWidth: page.availableWidth; Layout.alignment: Qt.AlignRight
                glyph: "forward"; wrapLabel: true; text: qsTr("Read next page")
                onClicked: {
                    const item = view.scriptPage
                    if (item?.next != null)
                        view.inspectScript(item.mode, item.member, item.fn, item.next, item.filter)
                }
            }
        }
    }
    Rectangle {
        visible: pager.visible
        Layout.fillWidth: true; implicitHeight: 1
        color: Theme.tableRule
    }
    GridLayout {
        id: footer
        visible: !!view.record.id
        Layout.fillWidth: true; Layout.minimumWidth: 0
        readonly property real actionsWidth: pager.visible ? pager.implicitWidth : navigation.implicitWidth
        columns: width >= status.implicitWidth + actionsWidth + columnSpacing ? 2 : 1
        columnSpacing: Theme.spaceSmall
        rowSpacing: Theme.spaceTiny
        RowLayout {
            id: status
            Layout.fillWidth: true; Layout.minimumWidth: 0
            spacing: Theme.spaceTiny
            ActionButton {
                objectName: "scriptBack"
                visible: !!view.returnList && view.scriptPage?.fn != null
                enabled: !view.backend.evidenceBusy
                glyph: "back"; glyphColor: Theme.activityInk
                hint: qsTranslate("PathDialog", "Back") + " · " + (view.returnList?.filter || "")
                onClicked: view.backend.openEvidence(view.returnList.id, 0)
            }
            Label {
                textFormat: Text.PlainText
                text: view.record.complete === false ? qsTr("Partially saved") : qsTr("Saved to the current project")
                color: Theme.quiet; font.pointSize: Theme.smallPointSize
                wrapMode: Text.Wrap; Layout.fillWidth: true
            }
        }
        // Paging within a saved table is local. Keep its range and controls
        // in reach at both ends, apart from requests for another snapshot.
        RowLayout {
            id: pager
            visible: table.visible && !view.rawReferences && table.rows.length > table.pageSize
            Layout.alignment: Qt.AlignRight; spacing: Theme.spaceTiny
            // A worker snapshot is a window of the document results. The
            // arrows only page locally, but the visible numbers stay global.
            readonly property int startRow: view.scriptPage?.offset ?? 0
            readonly property int endRow: startRow + table.rows.length
            readonly property int count: table.scriptList ? table.total : table.rows.length
            ActionButton {
                id: backPage; objectName: "previousReferences"
                glyph: "back"; glyphColor: Theme.activityInk; hint: qsTr("Previous page")
                enabled: table.first > 0
                onClicked: table.turn(-1, visualFocus)
            }
            Label {
                id: rangeLabel; objectName: "referenceRange"
                textFormat: Text.PlainText
                color: Theme.secondary; font.pointSize: Theme.smallPointSize
                font.features: ({ "tnum": 1 })
                // Give the shorter first range the same space as the last.
                // Paging should not move the buttons under the pointer.
                readonly property TextMetrics widest: TextMetrics {
                    text: pager.endRow + "–" + pager.endRow + " / " + pager.count
                    font: rangeLabel.font
                }
                Layout.preferredWidth: Math.ceil(widest.advanceWidth) + 2 * Theme.spaceTiny
                horizontalAlignment: Text.AlignHCenter
                text: (pager.startRow + table.first + 1) + "–"
                      + Math.min(pager.startRow + table.first + table.pageSize, pager.endRow) + " / " + pager.count
            }
            ActionButton {
                id: nextPage; objectName: "nextReferences"
                glyph: "forward"; glyphColor: Theme.activityInk; hint: qsTr("Next page")
                enabled: table.first + table.pageSize < table.rows.length
                onClicked: table.turn(1, visualFocus)
            }
        }
        RowLayout {
            id: navigation
            visible: view.record.offset > 0 || view.record.nextOffset >= 0
            Layout.alignment: Qt.AlignRight
            spacing: Theme.spaceTiny

            // A translated label may need more than a whole row at
            // reading sizes. Change both faces together, not the targets.
            readonly property bool captions: start.captionWidth + next.captionWidth
                + (start.visible && next.visible ? spacing : 0) <= footer.width
            component PageButton: ActionButton {
                required property string symbol
                id: command
                readonly property TextMetrics label: TextMetrics {
                    text: command.hint; font: Theme.baseFont
                }
                readonly property int captionWidth: visible
                    ? Math.max(Theme.compactPushMinimum, Math.ceil(label.advanceWidth)
                               + 2 * Theme.compactPushPadding) : 0
                compactFace: true
                glyphSize: Theme.iconSize + Theme.spaceTiny
                text: navigation.captions ? hint : ""
                glyph: navigation.captions ? "" : symbol
            }
            PageButton {
                id: start
                objectName: "evidenceStart"
                visible: view.record.offset > 0
                symbol: "home"
                hint: qsTr("Back to start")
                onClicked: view.backend.openEvidence(view.record.id, 0)
            }
            PageButton {
                id: next
                objectName: "evidenceNext"
                visible: view.record.nextOffset >= 0
                symbol: "forward"
                hint: qsTr("Next page")
                onClicked: view.backend.openEvidence(view.record.id, view.record.nextOffset)
            }
        }
    }

    property string shownId: ""
    property real shownOffset: 0
    // The script hint and the citation can arrive in either order. Carry
    // the resolved IDs into the next read once, not on every busy signal.
    property bool pendingTarget: false
    function resolveTarget() {
        if (!pendingTarget || !scriptPage || shownId !== record.id) return
        pendingTarget = false
        scriptFilter.text = scriptPage.filter ?? returnList?.filter ?? ""
        scriptScope.choose(returnList?.scope ?? scriptPage.mode)
        if (scriptPage.mode === "components") return
        memberField.text = String(scriptPage.member ?? "")
        if (scriptPage.fn != null) functionField.text = String(scriptPage.fn)
        if (returnList) Qt.callLater(showText)
    }
    onScriptPageChanged: if (pendingTarget) Qt.callLater(resolveTarget)
    function activateTab(tab) {
        if (activeTab?.key === tab?.key) return
        // Keep unfinished edits on the tab itself. Closing a tab or changing
        // conversation discards them, without storing them in the project.
        if (activeTab && objects.currentValue)
            activeTab.draft = {objectId: objects.currentValue, query: query.text, rename: rename.text,
                               member: memberField.text, fn: functionField.text, filter: scriptFilter.text,
                               scope: scriptScope.currentValue, first: table.first, picked: table.picked, returnList}
        activeTab = tab
        if (tab) syncRecord(true)
    }
    function syncRecord(switched = false) {
        // The client publishes the new evidence before it activates its tab.
        // Leave the old tab's fields intact until activateTab saves them.
        if (!switched && activeTab && activeTab.evidenceId !== backend.evidence.id) return
        const offset = record.offset || 0
        const changed = switched || shownId !== (record.id || "")
        if (changed) {
            shownId = record.id || ""
            rawReferences = false
            page.scrollToStart()
        } else if (shownOffset !== offset) {
            // Advancing a page should reveal its first line, not require
            // another trip through the query form. Keep the draft intact.
            Qt.callLater(showText)
        }
        shownOffset = offset
        // Busy-state notifications still carry the previous snapshot.
        // Don't replace the selected object or ID draft while a read starts.
        if (!changed) return
        const draft = activeTab?.draft
        const target = draft?.objectId || record.objectId || activeTab?.objectId
        if (target) objects.currentIndex = objects.choices.findIndex(o => o.id === target)
        query.text = draft?.query ?? (scriptRecord ? "" : record.address || "")
        rename.text = draft?.rename || ""
        memberField.text = draft?.member || ""
        functionField.text = draft?.fn || ""
        scriptFilter.text = draft?.filter || ""
        scriptScope.choose(draft?.scope)
        table.first = draft?.first ?? 0
        table.picked = draft?.picked ?? -1
        if (table.picked >= 0) Qt.callLater(table.revealResult)
        returnList = draft?.returnList ?? null
        // A saved tab can open while the worker is still reading. From
        // Files or chat the reply arrives before its tab is active. Neither
        // transition consumes the result's way back to the search.
        if (openingResult && record.id && !backend.evidenceBusy && (!openingResult.tabbed || activeTab)) {
            const target = openingResult.request
            const read = record.arguments
            if (!draft && record.objectId === openingResult.objectId && record.representation === "script-read"
                    && read?.view === target.view && read.function === target.function
                    && read.component === target.component && read.offset === target.offset)
                returnList = openingResult.origin
            openingResult = null
        }
        pendingTarget = !draft && scriptRecord
        resolveTarget()
    }
    function showText() {
        page.scrollToStart()
        if (!shownOffset && !returnList) return
        const viewport = page.contentItem
        const top = article.mapToItem(viewport, 0, 0).y
        viewport.contentY = viewport.originY + Math.min(top, Math.max(0, viewport.contentHeight - viewport.height))
    }
    Component.onCompleted: syncRecord()
    Connections { target: view.backend; function onEvidenceChanged() { view.syncRecord() } }
}
