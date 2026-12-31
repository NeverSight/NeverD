import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

ColumnLayout {
    id: trace
    required property var backend
    required property string runId
    // Width decisions must not depend on a size this layout negotiates.
    required property real columnWidth
    property Flickable viewport: null
    property bool active: false
    property bool hasReply: false
    property string steerPhase: ""
    property string elapsed: ""
    property string quiet: ""
    property double quietCutoff: 0
    property var sessionId
    property var progress: []
    signal followupRequested(string prompt)
    property bool expanded: false
    property var summary: ({})
    property var records: []
    property bool failedOnly: false
    readonly property var failedRows: records.filter(entry => entry.state === "failed")
    onFailedRowsChanged: if (!failedRows.length) failedOnly = false
    property int loadedCount: 0
    property int loadedFailures: 0
    readonly property int recordCount: expanded ? records.length : summary.executionRows ?? loadedCount
    readonly property int failures: summary.failedTools ?? loadedFailures
    property string detailId: ""
    property bool showAll: false
    // Retain exceptions, work in progress and the inspected call alongside
    // the latest four. A new result must not move details to a different call.
    readonly property var recent: records.filter((entry, index) =>
        index >= records.length - 4 || entry.state !== "succeeded" || (!showAll && entry.id === detailId))
    readonly property var shownRows: failedOnly ? failedRows : showAll ? records : recent
    property var usage: ({})
    readonly property var run: active && runId && usage.run && usage.run.id === runId ? usage.run : null
    readonly property int revision: run ? run.revision : -1
    readonly property var childrenInRun: run
        ? progress.filter(entry => entry.runId === trace.runId && entry.depth > 0) : []
    readonly property var pending: childrenInRun.filter(entry => !entry.state || entry.state === "running" || entry.state === "queued")
    readonly property int queuedCount: pending.filter(entry => entry.state === "queued").length
    // An open call may still be waiting for a slot. Match only reservations
    // in this run; a request by itself is not a saved follow-up address.
    readonly property var pendingByName: {
        if (!expanded || !pending.length) return null
        const workers = new Map()
        for (const child of pending)
            if (child.taskName) workers.set(child.taskName, child)
        return workers
    }
    // A batch should not grow the transcript by a row for each fast call.
    readonly property var analysts: expanded ? childrenInRun : pending.slice(0, 1)
    spacing: 6
    // Opened, the record asks to be shown whole, once it has its rows.
    signal opened()
    property bool revealPending: false
    // Export the displayed call, never the raw session/event or siblings.
    // Keep truncation metadata from the runtime's existing result preview.
    signal copyRequested(string text)
    property string copied: ""
    Timer { id: feedback; interval: 1500; onTriggered: trace.copied = "" }
    function callInfo(entry) {
        return {name: entry.name || entry.tool, tool: entry.tool, label: entry.label,
                address: entry.address, state: entry.state, elapsedMs: entry.elapsedMs,
                arguments: entry.arguments, result: entry.result}
    }
    function copyCall(id, payload) {
        copyRequested(JSON.stringify(payload, null, 2))
        copied = id
        feedback.restart()
    }
    function refresh() {
        if (!expanded || !runId || !backend) return
        records = backend.execution(runId)
        loadedCount = records.length
        loadedFailures = failedRows.length
        if (revealPending) { revealPending = false; Qt.callLater(trace.opened) }
    }
    onRunIdChanged: {
        expanded = false
        loadedCount = loadedFailures = 0
    }
    onExpandedChanged: {
        revealPending = expanded
        if (expanded) {
            refresh()
        } else {
            refreshTimer.stop()
            records = []
            detailId = ""
            showAll = false
            failedOnly = false
            copied = ""
            feedback.stop()
        }
    }
    onActiveChanged: if (!active) refresh()
    // An unchanged trace must not block the UI on a synchronous CLI read.
    onRevisionChanged: if (expanded && active && !refreshTimer.running) refreshTimer.start()
    Timer { id: refreshTimer; interval: 200; onTriggered: if (trace.active) trace.refresh() }
    Repeater {
        model: trace.analysts
        RowLayout {
            required property var modelData
            Layout.fillWidth: true
            spacing: 10
            Icon {
                id: analystGlyph
                name: "file"
                layer.enabled: Theme.clipsGlyph(analystGlyph, trace.viewport)
                Layout.preferredWidth: 14; Layout.preferredHeight: 14
                color: Theme.quiet
            }
            Label {
                objectName: "subagentName"
                textFormat: Text.PlainText
                text: modelData.label
                Layout.maximumWidth: trace.columnWidth * 0.4
                elide: Text.ElideMiddle
                color: Theme.text; font.pointSize: Theme.smallPointSize
                HoverHandler { id: nameHover }
                ThemedToolTip { visible: nameHover.hovered && parent.truncated; text: parent.text }
            }
            Label {
                objectName: "subagentActivity"
                textFormat: Text.PlainText
                Layout.fillWidth: true
                text: modelData.state === "queued" ? qsTr("Queued")
                    : modelData.state === "succeeded" ? qsTr("Concluded")
                    : modelData.state === "failed" ? qsTr("Not completed; see details")
                    : modelData.state === "cancelled" ? qsTr("Stopped")
                    : modelData.modelOutputAtMs > trace.quietCutoff ? qsTr("Receiving model output…")
                    : modelData.modelOutputAtMs !== undefined ? qsTr("Waiting for the model…")
                    : modelData.activity === "nd_query" ? qsTr("Querying NeverD")
                    : modelData.activity || qsTr("Preparing analysis")
                color: modelData.state === "failed" ? Theme.error : Theme.secondary
                elide: Text.ElideRight; font.pointSize: Theme.smallPointSize
            }
            Label {
                textFormat: Text.PlainText
                text: modelData.steps ? qsTr("Steps: %1").arg(modelData.steps) : ""
                color: Theme.quiet; font.pointSize: Theme.smallPointSize
            }
        }
    }
    // The folded row uses the lightweight live snapshot, never a synchronous
    // trace read. A fast call may finish between snapshots: keep its name.
    RowLayout {
        Layout.fillWidth: true
        spacing: Theme.spaceSmall
        Rectangle {
            id: liveDot
            visible: trace.active && !progressLabel.steerActive
            implicitWidth: 6
            implicitHeight: 6
            radius: 3
            color: Theme.highContrast ? Theme.text
                 : trace.quiet ? Theme.quiet
                 : trace.run?.activeTools || !trace.run?.finishedTools ? Theme.activityInk : Theme.resultInk
            SequentialAnimation on opacity {
                running: liveDot.visible && !trace.quiet && Theme.motionAllowed
                loops: Animation.Infinite
                NumberAnimation { from: 1; to: 0.5; duration: 680; easing.type: Easing.InOutSine }
                NumberAnimation { from: 0.5; to: 1; duration: 680; easing.type: Easing.InOutSine }
                onRunningChanged: if (!running) liveDot.opacity = 1
            }
        }
        Row {
            visible: progressLabel.steerActive
            spacing: 3
            Repeater {
                model: progressLabel.steerActive ? 3 : 0
                Rectangle {
                    id: pulse
                    required property int index
                    width: 4; height: 4; radius: 2
                    color: Theme.highContrast ? Theme.text : Theme.activityInk
                    SequentialAnimation on opacity {
                        running: pulse.visible && Theme.motionAllowed
                        loops: Animation.Infinite
                        PauseAnimation { duration: pulse.index * 120 }
                        NumberAnimation { from: 1; to: 0.35; duration: 280; easing.type: Easing.InOutSine }
                        NumberAnimation { from: 0.35; to: 1; duration: 280; easing.type: Easing.InOutSine }
                        PauseAnimation { duration: (3 - pulse.index) * 120 }
                        onRunningChanged: if (!running) pulse.opacity = 1
                    }
                }
            }
        }
        Label {
            objectName: "runElapsed"
            visible: trace.active && !!text
            textFormat: Text.PlainText
            text: trace.elapsed
            font.pointSize: Theme.smallPointSize
            color: Theme.highContrast ? Theme.text : Theme.activityInk
            Layout.maximumWidth: trace.columnWidth / 3
            elide: Text.ElideLeft
        }
        Rectangle {
            visible: trace.active && !!trace.elapsed
            implicitWidth: 1
            implicitHeight: Theme.iconSize - Theme.spaceTiny
            color: Theme.highContrast ? Theme.border : Theme.inputLine
        }
        Label {
            id: progressLabel
            objectName: "publicRunProgress"
            readonly property bool steerActive: trace.steerPhase.length > 0
            // Round out at fractional advances so the final glyph stays
            // on the line when space is plentiful.
            Layout.maximumWidth: Math.ceil(implicitWidth) + 2
            Layout.preferredWidth: Layout.maximumWidth
            visible: trace.active
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font.pointSize: steerActive ? Theme.basePointSize : Theme.smallPointSize
            color: steerActive ? Theme.text : Theme.secondary
            text: {
                const parts = [phase]
                const total = trace.childrenInRun.length
                if (total > 1) parts.push(qsTr("Subtasks finished: %1/%2").arg(total - trace.pending.length).arg(total))
                if (trace.queuedCount) parts.push(qsTr("Queued: %1").arg(trace.queuedCount))
                if (trace.quiet) parts.push(trace.quiet)
                return parts.join(" · ")
            }
            readonly property string phase: {
                const r = trace.run
                if (!trace.active) return ""
                if (trace.usage.preflighting) return qsTr("Summarizing earlier messages before requesting an answer.")
                if (trace.usage.compacting) return qsTr("Compacting context…")
                if (r?.waitingForExpert) return qsTr("Waiting for expert %1…").arg(r.waitingForExpert)
                const name = r?.tool || ""
                const tool = name === "read_project_file" ? qsTr("Read project file")
                    : name === "ask_advisor" ? qsTranslate("AdvisorDialog", "Advisor")
                    : name === "list_objects" ? qsTranslate("ProjectSidebar", "Analysis objects")
                    : name === "list_project_files" ? qsTranslate("Conversation", "Project files")
                    : name === "read_subagent" ? qsTranslate("ExpertTeam", "Expert team")
                    : name === "spawn_subagent" || name === "followup_subagent"
                        ? (trace.childrenInRun.length > 1 ? "" : qsTranslate("neverd::harness::ResearchRuntime", "Subtask"))
                    : name === "submit_result" ? "" : name
                if (r?.activeTools) {
                    if (name === "submit_result") return qsTr("Checking answer…")
                    const step = r.steps > 0 ? qsTr("Steps: %1").arg(r.steps) + " · " : ""
                    // A queued delegation already has an open tool call.
                    const working = r.activeTools - trace.queuedCount
                    let status = step + qsTr("Running") + (working > 1 ? " × " + working : "")
                    if (tool) status += " · " + tool
                    if (r.failedTools) status += " · " + qsTr("Failed") + ": " + r.failedTools
                    return status
                }
                if (steerActive && !r?.finishedTools) return trace.steerPhase
                const output = trace.hasReply ? qsTr("Writing reply…") : qsTr("Receiving model output…")
                if (!r?.finishedTools)
                    return !trace.quiet && (trace.hasReply || r?.receiving) ? output : qsTr("Waiting for the model…")
                let status = qsTr("Step %1 · Results: %2").arg(r.steps).arg(r.finishedTools)
                if (tool) status += " · " + tool
                if (r.failedTools) status += " · " + qsTr("Failed") + ": " + r.failedTools
                if (r.evidenceCount) status += " · " + qsTr("Evidence") + ": " + r.evidenceCount
                if (steerActive) return trace.steerPhase + " · " + status
                if (r.receiving && !trace.quiet) status += " · " + output
                return status
            }
        }
        ActionButton {
            objectName: "executionToggle"
            clipGlyph: Theme.clipsGlyph(this, trace.viewport)
            visible: !trace.active || trace.revision > 0
            implicitHeight: Theme.navigationHeight
            chip: !trace.active
            Layout.fillWidth: !trace.active
            Layout.maximumWidth: implicitWidth
            Layout.minimumWidth: trace.active ? implicitHeight : 0
            // The chevron opens the log. A failed tool is not necessarily a failed answer.
            glyphColor: trace.active ? Theme.activityInk : trace.failures ? Theme.secondary : Theme.resultInk
            glyph: trace.expanded ? "chevron_down" : "chevron_right"
            text: trace.active ? "" : executionRange.visible && !trace.showAll ? qsTr("Execution")
                : trace.recordCount ? qsTr("Execution · %1").arg(trace.recordCount) : qsTr("Execution")
            hint: !trace.active ? text : trace.recordCount
                ? qsTr("Running · Show tool and object progress · %1").arg(trace.recordCount)
                : qsTr("Running · Show tool and object progress")
            font.pointSize: Theme.smallPointSize
            onClicked: trace.expanded = !trace.expanded
        }
        ActionButton {
            objectName: "openFailedExecutions"
            visible: !trace.active && !trace.expanded && trace.failures > 0
            text: qsTr("Failed") + ": " + trace.failures
            hint: qsTr("Show failed calls only") + " · " + trace.failures
            font.pointSize: Theme.smallPointSize
            quiet: true
            chip: true
            implicitHeight: Theme.navigationHeight
            leftPadding: Theme.spaceTiny
            rightPadding: leftPadding
            Layout.maximumWidth: trace.columnWidth / 2
            onClicked: {
                trace.expanded = true
                trace.failedOnly = trace.failedRows.length > 0
            }
        }
        ActionButton {
            id: executionRange
            objectName: "executionRange"
            visible: trace.expanded && !trace.failedOnly && trace.recent.length < trace.records.length
            text: trace.showAll ? qsTr("Show less") : qsTr("Show all · %1").arg(trace.records.length)
            quiet: true
            implicitHeight: Theme.navigationHeight
            Layout.maximumWidth: trace.columnWidth / 2
            font.pointSize: Theme.smallPointSize
            onClicked: trace.showAll = !trace.showAll
        }
        // A disclosure belongs to the status, not the far edge of the window.
        Item { Layout.fillWidth: true }
    }
    ColumnLayout {
        visible: trace.expanded
        Layout.leftMargin: appearance.rightToLeft ? 0 : Theme.spaceMedium
        Layout.rightMargin: appearance.rightToLeft ? Theme.spaceMedium : 0
        Layout.fillWidth: true; spacing: Theme.spaceTiny
        RowLayout {
            visible: trace.failedRows.length > 0
            Layout.fillWidth: true
            spacing: Theme.spaceTiny
            ActionButton {
                id: failureFilter
                objectName: "failedExecutions"
                glyphSize: Theme.iconSize - 2
                glyph: "filter"
                glyphColor: Theme.attention
                clipGlyph: Theme.clipsGlyph(this, trace.viewport)
                text: qsTr("Failed") + " · " + trace.failedRows.length
                font.pointSize: Theme.smallPointSize
                implicitHeight: Theme.navigationHeight
                Layout.minimumWidth: Theme.rowHeight
                Layout.fillWidth: true
                Layout.maximumWidth: implicitWidth
                checked: trace.failedOnly
                hint: checked ? qsTr("Clear filter") : qsTr("Show failed calls only")
                onClicked: trace.failedOnly = !trace.failedOnly
            }
            Item { Layout.fillWidth: true }
            ActionButton {
                objectName: "copyFailedExecutions"
                glyphSize: Theme.iconSize - 2
                readonly property bool done: trace.copied === "failures"
                glyph: done ? "check" : "copy"
                glyphColor: done ? Theme.resultInk : commandInk
                clipGlyph: Theme.clipsGlyph(this, trace.viewport)
                readonly property string label: qsTr("Copy failed calls")
                hint: done ? qsTranslate("ChatTranscript", "Copied") : label
                text: failureFilter.implicitWidth + Theme.baseMetrics.advanceWidth(label) + Theme.iconSize
                      + 2 * Theme.spaceLarge + Theme.spaceMedium <= trace.columnWidth ? label : ""
                font.pointSize: Theme.smallPointSize
                implicitHeight: Theme.navigationHeight
                onClicked: trace.copyCall("failures", trace.failedRows.map(trace.callInfo))
            }
        }
        Repeater {
            model: trace.shownRows.length
            ColumnLayout {
                id: row
                required property int index
                readonly property var modelData: trace.shownRows[index] || ({})
                readonly property bool detail: !!trace.detailId && trace.detailId === modelData.id
                readonly property bool advisor: modelData.name === "ask_advisor"
                readonly property var worker: modelData.state === "running"
                    && (modelData.tool === "spawn_subagent" || modelData.tool === "followup_subagent")
                    ? trace.pendingByName?.get(modelData.arguments?.task_name) : null
                readonly property string taskName: modelData.taskName || worker?.taskName || ""
                Layout.fillWidth: true; spacing: Theme.spaceTiny
                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.spaceTiny
                    ActionButton {
                        objectName: "executionRow:" + row.modelData.id
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        implicitHeight: Theme.navigationHeight
                        clipGlyph: Theme.clipsGlyph(this, trace.viewport)
                        glyph: row.detail ? "chevron_down" : "chevron_right"
                        readonly property string command: row.advisor ? qsTranslate("AdvisorDialog", "Advisor")
                            : row.taskName ? qsTranslate("neverd::harness::ResearchRuntime", "Subtask") + " · " + row.taskName
                            : row.modelData.name || row.modelData.tool || ""
                        readonly property string fullName: [row.modelData.label, command, row.modelData.address]
                                                              .filter(Boolean).join(" · ")
                        text: trace.columnWidth < 460 ? command : fullName
                        hint: (row.detail ? qsTr("Hide details") : qsTr("Details")) + " · " + fullName
                        font.pointSize: Theme.smallPointSize
                        onClicked: trace.detailId = row.detail ? "" : row.modelData.id
                    }
                    ActionButton {
                        visible: !!row.modelData.evidenceId
                        clipGlyph: Theme.clipsGlyph(this, trace.viewport)
                        glyph: "link"
                        hint: qsTr("Evidence")
                        implicitHeight: Theme.navigationHeight
                        onClicked: trace.backend.openEvidence(row.modelData.evidenceId)
                    }
                    Label {
                        objectName: "executionState:" + row.modelData.id
                        textFormat: Text.PlainText
                        Layout.maximumWidth: trace.columnWidth * 0.38
                        elide: Text.ElideRight
                        readonly property string stateText: row.worker?.state === "queued" ? qsTr("Queued")
                            : ({running: qsTr("Running"), succeeded: qsTr("Done"), failed: qsTr("Failed"), cancelled: qsTr("Stopped"), skipped: qsTr("Skipped")}[row.modelData.state] || "")
                        readonly property string duration: row.modelData.elapsedMs
                            ? qsTr("%1 s").arg(Number(row.modelData.elapsedMs / 1000).toLocaleString(Qt.locale(), "f", 1)) : ""
                        readonly property string fullLabel: duration ? stateText + " · " + duration : stateText
                        text: Theme.baseMetrics.advanceWidth(fullLabel) <= Layout.maximumWidth ? fullLabel : stateText
                        color: row.modelData.state === "failed" ? Theme.attention : Theme.quiet
                        font.pointSize: Theme.smallPointSize
                        HoverHandler { id: stateHover }
                        ThemedToolTip {
                            visible: stateHover.hovered && (parent.truncated || parent.text !== parent.fullLabel)
                            text: parent.fullLabel
                        }
                    }
                    ActionButton {
                        objectName: "copyExecution:" + row.modelData.id
                        groupedTool: true
                        readonly property bool done: trace.copied === "call:" + row.modelData.id
                        clipGlyph: Theme.clipsGlyph(this, trace.viewport)
                        glyph: done ? "check" : "copy"
                        glyphColor: done ? Theme.resultInk : commandInk
                        hint: done ? qsTranslate("ChatTranscript", "Copied") : qsTr("Copy tool call")
                        implicitHeight: Theme.navigationHeight
                        onClicked: trace.copyCall("call:" + row.modelData.id, trace.callInfo(row.modelData))
                    }
                }
                // Keep the normal list compact. When triaging failed calls,
                // surface the first line of the stored error, not the payload.
                Label {
                    objectName: "executionReason:" + row.modelData.id
                    visible: !!text
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.leftMargin: appearance.rightToLeft ? 0 : Theme.rowHeight
                    Layout.rightMargin: appearance.rightToLeft ? Theme.rowHeight : 0
                    textFormat: Text.PlainText
                    text: {
                        if (!trace.failedOnly || row.detail) return ""
                        const result = row.modelData.result
                        const reason = typeof result?.error === "string"
                            ? result.error : result?.error?.message || result?.message
                        return typeof reason === "string" ? reason.trim().split(/[\r\n]/, 1)[0] : ""
                    }
                    color: Theme.secondary
                    font.pointSize: Theme.smallPointSize
                    elide: Text.ElideRight
                    HoverHandler { id: reasonHover }
                    ThemedToolTip { visible: reasonHover.hovered && parent.truncated; text: parent.text }
                }
                ActionButton {
                    objectName: "followupSubagent:" + row.modelData.id
                    visible: row.detail && !!row.modelData.taskName && trace.backend?.toolAccess === "full"
                        && row.modelData.taskSessionId === trace.sessionId
                    text: qsTr("Follow up in draft")
                    implicitHeight: Theme.navigationHeight
                    Layout.maximumWidth: trace.columnWidth
                    font.pointSize: Theme.smallPointSize
                    onClicked: {
                        const address = 'followup_subagent(task_name="' + row.modelData.taskName + '")'
                        trace.followupRequested(qsTr("Continue with %1:").arg(address) + " ")
                    }
                }
                Loader {
                    objectName: "executionDetail:" + row.modelData.id
                    visible: active
                    Layout.fillWidth: true; Layout.preferredHeight: active ? 180 : 0
                    active: row.detail
                    sourceComponent: ScrollPane {
                        clip: true
                        TextArea {
                            id: callText
                            ContextMenu.menu: EditMenu { editor: callText }
                            textFormat: TextEdit.PlainText
                            text: {
                                const request = row.modelData.arguments || {}
                                const result = row.modelData.result || {}
                                if (row.advisor && request.question && result.advice)
                                    return request.question + "\n\n" + result.model + "\n" + result.advice
                                return JSON.stringify({arguments: request, result: result}, null, 2)
                            }
                            readOnly: true; selectByMouse: true; wrapMode: TextEdit.Wrap
                            color: row.advisor ? Theme.text : Theme.secondary
                            font.family: row.advisor ? appearance.interfaceFont.family : "JetBrains Mono NL"
                            font.pointSize: Theme.codePointSize
                            background: Rectangle {
                                color: Theme.detailPaper; radius: Theme.controlRadius
                                border.width: Theme.highContrast ? 1 : 0
                                border.color: Theme.border
                            }
                        }
                    }
                }
            }
        }
        Label { textFormat: Text.PlainText; visible: trace.records.length === 0; text: qsTr("No tool calls in this round yet."); color: Theme.quiet; font.pointSize: Theme.smallPointSize }
    }
    RunBudgetLabel {
        run: trace.expanded || trace.run?.goal ? trace.run : null
        Layout.fillWidth: true
    }
}
