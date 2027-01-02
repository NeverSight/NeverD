pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import NeverD.Harness

// A receipt belongs to one conversation, not the foreground turn. Keep the
// composer available while a worker is generating, checking or retrying.
ActionButton {
    id: team
    required property var backend
    property bool side: false
    readonly property var chat: side ? backend?.sideChat : backend
    readonly property string projectId: backend?.activeId ?? ""
    readonly property string sessionId: (side ? chat?.id : backend?.activeProject?.sessionId) ?? ""
    readonly property var batch: chat?.expertBatch ?? ({})
    readonly property var jobs: {
        const experts = chat?.expertTeam ?? []
        if (!batch.batch_id) return experts
        const receipt = Object.assign({}, batch, {isBatch: true, task_name: batch.name,
                                                   job_id: batch.batch_id, target: batch.publish})
        if (batch.active) return [receipt, ...experts]
        const ended = (job) => (job.started_at_ms ?? 0) + (job.elapsed_ms ?? 0)
        return [receipt, ...experts].sort((a, b) => ended(b) - ended(a))
    }
    readonly property var limits: backend?.expertLimits ?? ({})
    readonly property bool supportsQuestions: limits.questionLength > 0
    readonly property string initialMode: supportsQuestions ? "question" : "delivery"
    readonly property var live: jobs.filter(job => job.active)
    readonly property var latest: live[0] ?? jobs[0]
    property double now: Date.now()
    Timer {
        interval: 1000; repeat: true; triggeredOnStart: true
        running: team.visible && team.live.length > 0
        onTriggered: team.now = Date.now()
    }
    readonly property var command: ({key: "experts", icon: "graph",
                                    label: qsTr("Expert team"), run: () => team.openTeam()})
    readonly property var batchCommand: ({key: "batch", icon: "list_selection",
                                         label: qsTr("Batch scripts"), run: () => team.openBatch()})
    readonly property bool available: !!chat && !!projectId && backend?.toolAccess === "full"
        && backend?.modelSettings?.maxAgents > 1 && backend?.modelSettings?.maxDepth > 0
        && (!chat.running || !arm.checked) && !chat.pendingInputs?.length
        && (side || backend?.goal?.status !== "active")
    objectName: side ? "sideExpertTeam" : "expertTeam"
    visible: jobs.length > 0
    glyph: latest?.status === "passed" ? "check" : "graph"
    glyphColor: latest && problem(latest) ? Theme.attention : Theme.activityInk
    text: latest?.isBatch ? caption(latest)
          : latest ? (live.length > 1 ? qsTr("%1 active").arg(live.length) : command.label)
                   + " · " + caption(latest) : command.label
    hint: text
    onClicked: openTeam()
    onJobsChanged: if (!jobs.length && sheet.opened && !sheet.editing) sheet.close()
    onProjectIdChanged: if (sheet.visible) sheet.close()
    onSessionIdChanged: if (sheet.visible) sheet.close()
    onSideChanged: if (sheet.visible) sheet.close()

    function openBatch() {
        sheet.mode = "batch"
        sheet.editing = !batch.active
        sheet.open()
    }
    function openTeam() {
        sheet.mode = initialMode
        sheet.editing = jobs.length === 0
        sheet.open()
    }
    function problem(job) {
        return ["failed", "blocked", "exhausted", "interrupted"].includes(job.status)
    }
    function progress(job) {
        const info = chat?.expertActivity?.[job.job_id]
        if (!info) return ""
        if (info.lastActivityAtMs && now - info.lastActivityAtMs >= info.quietAfterMs)
            return qsTranslate("ChatTranscript", "No update for %1").arg(Theme.duration(now - info.lastActivityAtMs))
        if (info.modelOutputAtMs !== undefined)
            return info.modelOutputAtMs ? qsTranslate("ExecutionView", "Receiving model output…")
                                        : qsTranslate("ExecutionView", "Waiting for the model…")
        return info.activity === "nd_query" ? qsTranslate("ExecutionView", "Querying NeverD") : info.activity || ""
    }
    function status(job) {
        switch (job.status) {
        case "armed": return qsTr("Awaiting delegation")
        case "queued": return qsTranslate("ExecutionView", "Queued")
        case "working": return job.last_failure ? qsTr("Reworking")
                                  : progress(job) || qsTranslate("ExecutionView", "Running")
        case "preparing": return qsTr("Preparing batch")
        case "scanning": return qsTr("Running scripts")
        case "repairing": return qsTr("Repairing %1").arg(job.pending)
        case "updating": return qsTr("Staging toolchain")
        case "replaying": return qsTr("Rechecking all items")
        case "staged": return qsTr("Item accepted")
        case "stopping": return qsTr("Stopping")
        case "checking": return qsTr("Checking")
        case "publishing": return qsTr("Publishing")
        case "retrying": return qsTranslate("ExecutionView", "Queued")
        case "passed": return job.updated ? qsTr("Toolchain updated") : qsTr("Accepted")
        case "succeeded": return qsTr("Done without a check")
        case "cancelled": return qsTranslate("ExecutionView", "Stopped")
        case "interrupted": return qsTranslate("GoalStrip", "Last run interrupted")
        case "exhausted": return qsTr("Limit reached")
        case "blocked": return qsTranslate("GoalStrip", "Needs attention")
        default: return qsTranslate("ExecutionView", "Failed")
        }
    }
    function caption(job) {
        let label = job.task_name + " · " + status(job)
        if (job.isBatch) {
            if (job.batch_name)
                label += " · " + qsTr("Batch %1").arg(job.batch_index + "/" + job.batch_count)
                         + " · " + job.batch_name
            const position = job.item && job.checked !== undefined ? job.checked + 1 : job.passed
            label += " · " + position + "/" + job.count
            if (job.round > 1) label += " · " + qsTr("Round %1").arg(job.round)
            if (job.item) label += " · " + job.item
        }
        if (job.target && job.attempt)
            label += " · " + qsTr("Attempt %1").arg(job.attempt
                     + (job.attempt_limit ? "/" + job.attempt_limit : ""))
        if (job.status === "working" && job.last_failure && progress(job))
            label += " · " + progress(job)
        if (job.active && job.started_at_ms)
            label += " · " + Theme.duration(Math.max(0, now - job.started_at_ms))
        else if (job.elapsed_ms !== undefined)
            label += " · " + Theme.duration(job.elapsed_ms)
        return label
    }
    function details(job) {
        const lines = []
        const info = chat?.expertActivity?.[job.job_id]
        const used = info?.tokens ?? job.tokens
        if (job.source === "user") lines.push(qsTr("Assigned by you"))
        if (job.source === "agent") lines.push(qsTr("Assigned by the agent"))
        const applied = info?.updatesApplied ?? job.updates_applied
        if (applied) lines.push(qsTr("Updates applied: %1").arg(applied)
                                + " · " + (info?.lastUpdate ?? job.last_update))
        if (info?.pendingUpdates) lines.push(qsTr("Updates pending: %1").arg(info.pendingUpdates))
        if (job.time_limit_seconds) lines.push(qsTr("Time limit (s)") + " · " + job.time_limit_seconds)
        if (job.isBatch && job.checked !== undefined && (job.active || job.checked < job.count))
            lines.push(qsTr("Checked: %1").arg(job.checked + "/" + job.count)
                       + " · " + qsTr("Failed: %1").arg(job.failed))
        if (job.isBatch && job.initial_passed !== undefined) {
            const stats = [qsTr("First pass: %1").arg(job.initial_passed + "/" + job.count)]
            if (job.attempts) stats.push(qsTr("Repair attempts: %1").arg(job.attempts))
            if (job.files) stats.push(qsTr("Files: %1").arg(job.files))
            lines.push(stats.join(" · "))
        }
        if (used || job.token_budget)
            lines.push(qsTr("%1 tokens").arg(((info?.estimated ?? job.estimated) ? "≈ " : "")
                       + Number(used ?? 0).toLocaleString(Qt.locale(), "f", 0)
                       + (job.token_budget ? "/" + Number(job.token_budget).toLocaleString(Qt.locale(), "f", 0) : "")))
        if (job.usage_incomplete) lines.push(qsTr("Some requests have no usage data."))
        if (job.isBatch && job.status === "repairing" && job.queued)
            lines.push(qsTranslate("ExecutionView", "Queued") + " · " + job.queued)
        if (job.issue) lines.push(job.issue)
        if (job.isBatch) {
            if (job.releases?.length)
                lines.push(qsTr("Published: %1").arg(job.releases.map(step => step.batch).join(", ")))
            if (job.release) lines.push(qsTr("Release: %1").arg(job.release))
            if (job.report) lines.push(qsTr("Report: %1").arg(job.report))
        }
        if (job.answer) {
            if (lines.length) lines.push("")
            lines.push(sheet.answerJob === job.job_id && sheet.answer ? sheet.answer : job.answer)
            if (sheet.answerJob === job.job_id && !sheet.answer)
                lines.push(qsTranslate("neverd::harness::HarnessServer", "Full expert answer unavailable."))
        }
        const check = job.check ?? job.last_failure
        const rejection = job.last_failure?.suite === "replay" ? qsTr("Replay check failed") : qsTr("Last rejection")
        if (job.active && job.last_failure) lines.push(rejection)
        if (check?.exit_code !== undefined)
            lines.push(qsTr("Exit code: %1").arg(check.exit_code))
        if (check?.stderr) lines.push(check.stderr)
        if (check?.stdout) lines.push(check.stdout)
        if ((job.status === "passed" || job.status === "staged") && job.last_failure) {
            const failure = job.last_failure
            lines.push(rejection + "\n" + (failure.stderr || failure.stdout
                       || qsTr("Exit code: %1").arg(failure.exit_code)))
        }
        if (!job.active && check?.candidate_sha256) lines.push("SHA-256 · " + check.candidate_sha256)
        return lines.join("\n")
    }

    SheetDialog {
        id: sheet
        objectName: "expertSheet"
        parent: Overlay.overlay
        property bool editing: false
        property string expanded: ""
        property bool rejectedInput: false
        property string mode: team.initialMode
        property string answerJob: ""
        property string answer: ""
        property string updateJob: ""
        readonly property bool updating: mode === "update"
        readonly property bool canUpdate: !!team.chat?.expertActivity?.[updateJob]?.canSteer
        readonly property bool question: mode === "question"
        readonly property bool delivery: mode === "delivery"
        readonly property bool batchMode: mode === "batch"
        readonly property bool editingBatch: editing && batchMode
        property var review: ({})
        readonly property bool series: batchMode && !!review.batches?.length
        readonly property bool singleValid: /^[a-z0-9][a-z0-9_-]*$/.test(taskName.text)
            && taskName.length <= team.limits.nameLength
            && !team.jobs.some(job => job.task_name === taskName.text && (job.active || job.status === "armed"))
        readonly property bool hasText: !!task.text.trim() && task.length <= team.limits.questionLength
        readonly property bool tokensValid: !tokens.length || (question && tokens.text === "0") ||
            (/^[1-9][0-9]*$/.test(tokens.text) && Number.isSafeInteger(Number(tokens.text)))
        readonly property bool reserveValid: !batchMode || !reserve.length || reserve.text === "0"
            || (/^[1-9][0-9]*$/.test(reserve.text) && Number(reserve.text) < Number(tokens.text))
        readonly property bool valid: updating ? canUpdate && hasText
            : question ? team.available && singleValid && hasText && tokensValid
                && (!seconds.length || (/^(0|[1-9][0-9]*)$/.test(seconds.text) && Number(seconds.text) <= team.limits.maxSeconds))
            : team.available && reserveValid && tokensValid
            && (!series || (Number(attempts.text) > 0 && Number(tokens.text) > 0))
            && (batchMode ? !!manifest.text.trim() && !team.batch.active
                          : singleValid && !!script.text.trim() && !!target.text.trim() && (arm.checked || !!task.text.trim()))
            && /^(0|[1-9][0-9]*)$/.test(attempts.text) && Number(attempts.text) <= team.limits.maxAttempts
            && /^[1-9][0-9]*$/.test(timeout.text)
            && Number(timeout.text) >= team.limits.minTimeout && Number(timeout.text) <= team.limits.maxTimeout
        function edit(job, nextMode = team.initialMode) {
            mode = nextMode
            updateJob = updating ? job.job_id : ""
            rejectedInput = false
            review = ({})
            manifest.text = batchMode ? "batch.json" : ""
            taskName.text = job?.task_name ?? ""
            target.text = job?.target ?? ""
            script.clear()
            task.clear()
            attempts.text = String(job?.attempt_limit ?? team.limits.attempts)
            const budget = job?.token_budget ?? team.limits.tokens
            tokens.text = budget ? String(budget) : ""
            const limit = job?.time_limit_seconds ?? team.limits.seconds
            seconds.text = limit ? String(limit) : ""
            reserve.clear()
            timeout.text = String(job?.timeout_ms ?? team.limits.timeout ?? "")
            arm.checked = false
            editing = true
            form.scrollToStart()
            if (batchMode) manifest.forceActiveFocus()
            else if (job && !delivery) task.forceActiveFocus()
            else if (job) script.forceActiveFocus()
            else taskName.forceActiveFocus()
        }
        function submit() {
            if (!valid) return
            const spec = {projectId: team.projectId, sessionId: team.sessionId, tokenBudget: Number(tokens.text)}
            if (updating || question) {
                spec.taskName = taskName.text
                spec.task = task.text.trim()
                spec.timeLimitSeconds = Number(seconds.text)
                const ok = updating ? team.backend.steerExpert(team.side, taskName.text, updateJob, spec.task)
                                    : team.backend.askExpert(team.side, spec)
                if (ok) close()
                else rejectedInput = true
                return
            }
            spec.attempts = Number(attempts.text)
            spec.timeoutMs = Number(timeout.text)
            if (batchMode) {
                spec.manifest = manifest.text.trim()
                if (!review.revision) {
                    review = team.backend.previewBatch(spec.manifest) ?? ({})
                    rejectedInput = !review.revision
                    return
                }
                spec.revision = review.revision
                if (Number(reserve.text)) spec.repairReserveTokens = Number(reserve.text)
                if (team.backend.startBatch(team.side, spec)) close()
                else {
                    review = ({})
                    rejectedInput = true
                }
                return
            }
            spec.taskName = taskName.text
            spec.script = script.text.trim()
            spec.target = target.text.trim()
            if (!arm.checked) spec.task = task.text.trim()
            const ok = arm.checked ? team.backend.armExpertCheck(team.side, spec)
                                   : team.backend.startExpert(team.side, spec)
            if (ok) close()
            else rejectedInput = true
        }
        onOpened: {
            expanded = team.latest?.job_id ?? ""
            form.scrollToStart()
            if (editing) edit(null, mode)
        }
        onClosed: {
            answerJob = ""
            answer = ""
            updateJob = ""
            task.clear()
            script.clear()
            manifest.clear()
            arm.checked = false
        }
        modal: true
        width: Math.min(660, (parent?.width ?? 660) - 40)
        height: Math.min(implicitHeight, (parent?.height ?? 720) - 40)
        horizontalPadding: 0
        topPadding: Theme.spaceSmall
        bottomPadding: Theme.dialogPadding
        Overlay.modal: ModalDim {}
        background: Surface { glass: true; radius: Theme.radius; color: Theme.background }
        header: SheetHeading {
            readonly property var action: sheet.editingBatch ? team.batchCommand : team.command
            glyph: action.icon
            text: action.label
        }
        contentItem: FormScrollView {
            id: form
            ColumnLayout {
                width: parent.width
                spacing: Theme.spaceSmall
                RowLayout {
                    id: modes
                    readonly property real buttonWidth: team.supportsQuestions && !team.batch.active
                        ? Math.max(0, (form.availableWidth - spacing) / 2) : form.availableWidth
                    Layout.fillWidth: true
                    spacing: Theme.spaceSmall
                    visible: (team.supportsQuestions || !team.batch.active)
                             && (!sheet.editing || (!sheet.updating && !sheet.review.revision))
                    ActionButton {
                        objectName: "switchQuestionMode"
                        visible: team.supportsQuestions
                        Layout.maximumWidth: modes.buttonWidth
                        text: sheet.editing && sheet.delivery ? qsTr("Ask an expert") : qsTr("Deliver a file")
                        quiet: true
                        onClicked: {
                            if (sheet.editing && !sheet.batchMode) {
                                sheet.mode = sheet.delivery ? "question" : "delivery"
                                sheet.rejectedInput = false
                                arm.checked = false
                            } else sheet.edit(null, "delivery")
                        }
                    }
                    ActionButton {
                        objectName: "switchExpertMode"
                        Layout.maximumWidth: modes.buttonWidth
                        visible: !team.batch.active
                        text: !sheet.editingBatch ? team.batchCommand.label
                              : team.supportsQuestions ? qsTr("Ask an expert") : qsTr("New assignment")
                        glyph: sheet.editingBatch ? team.command.icon : team.batchCommand.icon
                        quiet: true
                        onClicked: sheet.edit(null, sheet.editingBatch ? team.initialMode : "batch")
                    }
                    Item { Layout.fillWidth: true }
                }
                ColumnLayout {
                    visible: !sheet.editing
                    Layout.fillWidth: true
                    spacing: Theme.spaceSmall
                    Repeater {
                        model: sheet.visible && !sheet.editing ? team.jobs : []
                        delegate: ColumnLayout {
                            id: row
                            required property var modelData
                            readonly property bool pending: modelData.active || modelData.status === "armed"
                            readonly property bool expanded: sheet.expanded === modelData.job_id
                            Layout.fillWidth: true
                            spacing: Theme.spaceTiny
                            RowLayout {
                                Layout.fillWidth: true
                                ActionButton {
                                    Layout.fillWidth: true; Layout.minimumWidth: 0
                                    text: team.caption(row.modelData)
                                    glyph: row.expanded ? "chevron_down" : "chevron_right"
                                    glyphColor: team.problem(row.modelData) ? Theme.attention : Theme.secondary
                                    onClicked: sheet.expanded = row.expanded ? "" : row.modelData.job_id
                                }
                                ActionButton {
                                    objectName: "updateExpert"
                                    visible: row.modelData.active && !!team.chat?.expertActivity?.[row.modelData.job_id]?.canSteer
                                    compactFace: true
                                    text: qsTr("Send update")
                                    onClicked: sheet.edit(row.modelData, "update")
                                }
                                ActionButton {
                                    objectName: row.pending ? "stopExpert" : "resumeExpert"
                                    visible: !row.modelData.batch_id || (row.modelData.isBatch === true && row.pending)
                                    compactFace: true
                                    enabled: row.pending || team.available
                                    text: !row.pending ? qsTranslate("GoalStrip", "Resume")
                                         : row.modelData.status === "armed" ? qsTr("Revoke")
                                         : qsTranslate("ModelSettings", "Cancel")
                                    onClicked: {
                                        if (!row.pending)
                                            sheet.edit(row.modelData, row.modelData.target ? "delivery" : team.initialMode)
                                        else team.backend.cancelExpert(team.side, row.modelData.task_name, row.modelData.job_id)
                                    }
                                }
                            }
                            Label {
                                Layout.fillWidth: true; Layout.minimumWidth: 0
                                visible: !!text
                                text: row.modelData.batch_scope
                                    ? (row.expanded || !row.modelData.active ? ""
                                       : row.modelData.last_failure?.stderr || row.modelData.last_failure?.stdout || "")
                                    : team.chat?.expertActivity?.[row.modelData.job_id]?.assignment ?? row.modelData.assignment ?? ""
                                maximumLineCount: row.expanded ? 8 : 2
                                textFormat: Text.PlainText; wrapMode: Text.Wrap; elide: Text.ElideRight
                                color: Theme.prose
                            }
                            Label {
                                Layout.fillWidth: true; Layout.minimumWidth: 0
                                visible: !!text
                                text: row.modelData.batch_scope ?? row.modelData.target ?? ""
                                color: Theme.secondary
                                textFormat: Text.PlainText; wrapMode: Text.Wrap
                            }
                            TextEdit {
                                id: detail
                                objectName: "expertDetails"
                                visible: row.expanded && !!text
                                Layout.fillWidth: true; Layout.minimumWidth: 0
                                text: row.expanded ? team.details(row.modelData) : ""
                                readOnly: true; selectByMouse: true
                                textFormat: TextEdit.PlainText; wrapMode: TextEdit.Wrap
                                color: Theme.prose
                                ContextMenu.menu: EditMenu { editor: detail }
                            }
                            ActionButton {
                                objectName: "fullExpertAnswer"
                                visible: team.supportsQuestions && row.expanded
                                         && row.modelData.status === "succeeded" && !!row.modelData.truncated
                                         && (sheet.answerJob !== row.modelData.job_id || !sheet.answer)
                                text: qsTr("Read full answer")
                                quiet: true
                                onClicked: {
                                    sheet.answer = team.backend.expertAnswer(team.side, row.modelData.task_name, row.modelData.job_id)
                                    sheet.answerJob = row.modelData.job_id
                                }
                            }
                            Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: Theme.sectionLine }
                        }
                    }
                }
                ColumnLayout {
                    Layout.fillWidth: true
                    visible: sheet.editing
                    spacing: Theme.spaceSmall
                    FormLabel {
                        id: manifestLabel
                        visible: sheet.batchMode
                        text: qsTr("Batch manifest · JSON in this project")
                    }
                    Field {
                        id: manifest
                        objectName: "batchManifest"
                        visible: sheet.batchMode
                        Layout.fillWidth: true
                        Accessible.name: manifestLabel.text
                        onTextChanged: {
                            sheet.review = ({})
                            sheet.rejectedInput = false
                        }
                    }
                    TextEdit {
                        id: reviewText
                        objectName: "batchReview"
                        readOnly: true; selectByMouse: true
                        ContextMenu.menu: EditMenu { editor: reviewText }
                        function relative(path) {
                            const prefix = sheet.review.root + "/"
                            return path?.startsWith(prefix) ? path.slice(prefix.length) : path
                        }
                        visible: sheet.batchMode && !!sheet.review.revision
                        Layout.fillWidth: true; Layout.minimumWidth: 0
                        textFormat: TextEdit.PlainText; wrapMode: TextEdit.Wrap
                        color: Theme.prose
                        text: !visible ? "" : [
                            sheet.review.name + " · " + qsTr("%1 items").arg(sheet.review.count),
                            sheet.series ? qsTr("Batch order: %1").arg(sheet.review.batches.join(", ")) : "",
                            qsTranslate("Main", "Project folder") + " · " + sheet.review.root,
                            qsTr("Toolchain: %1").arg(relative(sheet.review.base)),
                            qsTr("Runner: %1").arg(relative(sheet.review.runner)),
                            qsTr("Checker: %1").arg(relative(sheet.review.checker)),
                            qsTr("Updater: %1").arg(relative(sheet.review.updater)),
                            qsTr("Publish to: %1").arg(relative(sheet.review.publish)),
                        ].filter(Boolean).join("\n")
                    }
                    FormLabel {
                        id: nameLabel
                        visible: !sheet.batchMode
                        text: sheet.updating ? qsTr("Send update") : qsTr("Expert name · reuse a name to continue")
                    }
                    Field {
                        id: taskName
                        objectName: "expertName"
                        visible: !sheet.batchMode
                        readOnly: sheet.updating
                        Layout.fillWidth: true
                        Accessible.name: nameLabel.text
                        placeholderText: qsTr("Lowercase letters, digits, - or _")
                    }
                    CheckField {
                        id: arm
                        objectName: "armNextExpert"
                        visible: sheet.delivery
                        Layout.fillWidth: true
                        text: qsTr("Wait for the next delegation to this name instead")
                    }
                    ScrollPane {
                        visible: !sheet.batchMode && !arm.checked
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.max(90, 4 * Theme.baseMetrics.height)
                        wheelInput.outerWheel: form.wheelInput
                        clip: true
                        NoteField {
                            id: task
                            objectName: "expertAssignment"
                            placeholderText: sheet.updating ? qsTr("What should this expert change?")
                                             : sheet.question ? qsTr("What should this expert investigate?")
                                             : qsTr("Describe the assignment and the expected file…")
                        }
                    }
                    FormLabel { id: targetLabel; visible: sheet.delivery; text: qsTr("Deliver to · UTF-8 path relative to the project") }
                    Field {
                        id: target
                        objectName: "expertTarget"
                        visible: sheet.delivery
                        Layout.fillWidth: true
                        Accessible.name: targetLabel.text
                    }
                    FormLabel { id: scriptLabel; visible: sheet.delivery; text: qsTr("Trusted local checker · absolute path") }
                    Field {
                        id: script
                        objectName: "expertScript"
                        visible: sheet.delivery
                        Layout.fillWidth: true
                        Accessible.name: scriptLabel.text
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        visible: !sheet.updating
                        columns: sheet.question ? 2 : 3
                        uniformCellWidths: true
                        columnSpacing: Theme.spaceMedium; rowSpacing: Theme.spaceSmall
                        FormLabel { id: attemptsLabel; visible: !sheet.question; text: qsTr("Attempts") }
                        FormLabel { id: tokensLabel; text: qsTranslate("GoalEditor", "Total token budget") }
                        FormLabel { id: timeoutLabel; visible: !sheet.question; text: qsTr("Timeout (ms)") }
                        FormLabel { id: secondsLabel; visible: sheet.question; text: qsTr("Time limit (s)") }
                        Field {
                            id: attempts
                            objectName: "expertAttempts"
                            visible: !sheet.question
                            Accessible.name: attemptsLabel.text
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            inputMethodHints: Qt.ImhDigitsOnly
                        }
                        Field {
                            id: tokens
                            objectName: "expertTokens"
                            Accessible.name: tokensLabel.text
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            inputMethodHints: Qt.ImhDigitsOnly
                            placeholderText: sheet.series ? "" : qsTranslate("GoalEditor", "Unlimited")
                        }
                        Field {
                            id: timeout
                            objectName: "expertTimeout"
                            visible: !sheet.question
                            Accessible.name: timeoutLabel.text
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            inputMethodHints: Qt.ImhDigitsOnly
                        }
                        Field {
                            id: seconds
                            objectName: "expertSeconds"
                            visible: sheet.question
                            Accessible.name: secondsLabel.text
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            inputMethodHints: Qt.ImhDigitsOnly
                            placeholderText: qsTranslate("GoalEditor", "Unlimited")
                        }
                        FormLabel {
                            id: reserveLabel
                            visible: sheet.batchMode
                            Layout.columnSpan: 3
                            text: qsTr("Repair reserve (tokens)")
                        }
                        Field {
                            id: reserve
                            objectName: "batchRepairReserve"
                            visible: sheet.batchMode
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            Accessible.name: reserveLabel.text
                            Accessible.description: reserveHint.text
                            inputMethodHints: Qt.ImhDigitsOnly
                            placeholderText: "0"
                        }
                        Label {
                            id: reserveHint
                            objectName: "batchReserveHint"
                            visible: sheet.batchMode
                            Layout.columnSpan: 2
                            Layout.fillWidth: true; Layout.minimumWidth: 0
                            textFormat: Text.PlainText; wrapMode: Text.Wrap
                            color: sheet.reserveValid ? Theme.secondary : Theme.attention
                            text: !sheet.reserveValid ? qsTr("Set a reserve below the total budget.")
                                  : !Number(reserve.text) ? qsTr("Part of the total budget, held until a check fails.")
                                  : qsTr("Initial allowance: %1 tokens").arg(
                                        (Number(tokens.text) - Number(reserve.text)).toLocaleString(Qt.locale(), "f", 0))
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        color: (sheet.updating ? !sheet.canUpdate : !team.available) || sheet.rejectedInput ? Theme.attention : Theme.secondary
                        textFormat: Text.PlainText; wrapMode: Text.Wrap
                        text: sheet.updating ? (!sheet.canUpdate || sheet.rejectedInput
                                  ? qsTr("This job no longer accepts updates. Reopen the team to follow up.")
                                  : qsTr("Only this job receives the update. Its limits stay the same."))
                              : !team.available ? qsTr("Use an idle chat with full access, at least two agents and one level of delegation.")
                              : sheet.question ? (sheet.rejectedInput ? qsTr("Check the expert name, question and limits.")
                                  : qsTr("Receive an answer without a file or check. Time includes the queue. Model charges may apply."))
                              : sheet.batchMode && sheet.rejectedInput ? qsTr("Review the manifest, scripts and limits again.")
                              : sheet.series ? qsTr("Scripts run as you. Model charges may apply. Set positive attempt and token limits per item, shared across batches. Each batch must pass with all earlier inputs before publication.")
                              : sheet.batchMode ? qsTr("Scripts run as you. Only failures go to the model and may incur charges. Limits are per item; 0 attempts means unlimited retries. Nothing is published until every item passes.")
                              : sheet.rejectedInput ? qsTr("Check the expert name, paths and limits.")
                              : qsTr("The script runs as you with the candidate path. Only exit code 0 replaces the file. With 0 attempts, retries continue until accepted or stopped. Model charges apply.")
                    }
                }
            }
        }
        footer: RowLayout {
            spacing: Theme.spaceSmall
            ActionButton {
                Layout.leftMargin: Theme.dialogPadding; Layout.bottomMargin: Theme.dialogPadding - 4
                text: sheet.editing && team.jobs.length ? qsTranslate("PathDialog", "Back")
                                                       : qsTranslate("GoalEditor", "Close")
                compactFace: true
                onClicked: {
                    if (sheet.editing && team.jobs.length) {
                        sheet.editing = false
                        form.scrollToStart()
                    } else sheet.close()
                }
            }
            Item { Layout.fillWidth: true }
            ActionButton {
                objectName: "submitExpert"
                Layout.rightMargin: Theme.dialogPadding; Layout.bottomMargin: Theme.dialogPadding - 4
                Layout.maximumWidth: sheet.width - 2 * Theme.dialogPadding - 90
                text: !sheet.editing ? qsTr("New assignment")
                      : sheet.updating ? qsTr("Send update")
                      : sheet.question ? qsTr("Ask an expert")
                      : sheet.batchMode ? (sheet.review.revision ? qsTr("Run batch") : qsTr("Review scripts"))
                      : arm.checked ? qsTr("Arm check") : qsTr("Start expert")
                compactFace: true; primary: true
                enabled: !sheet.editing || sheet.valid
                onClicked: sheet.editing ? sheet.submit() : sheet.edit(null)
            }
        }
    }
}
