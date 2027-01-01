**Languages**: [English](harness-architecture.md) | [简体中文](zh-CN/harness-architecture.md) | [繁體中文](zh-TW/harness-architecture.md) | [日本語](ja/harness-architecture.md) | [한국어](ko/harness-architecture.md) | [Français](fr/harness-architecture.md) | [Deutsch](de/harness-architecture.md) | [Español](es/harness-architecture.md) | [Italiano](it/harness-architecture.md) | [Русский](ru/harness-architecture.md) | [العربية](ar/harness-architecture.md)

[← Documentation index](README.md)

# NeverD Harness and Workbench architecture

**Implemented architecture. The default entry point is unchanged.** The desktop package offers two independent entry points. Start in Harness for questions spanning files or sessions. Open the workbench directly to inspect a known location or edit a project. Neither window needs the other to remain open.

## What ships today

| Entry point | Responsibility | Boundary |
|---|---|---|
| `neverd-harness-gui` and `neverd-harness run` | Manage investigations across objects, with goals, conversations, evidence and reviewed proposals. | The [Harness runtime](../tools/neverd-harness/README.md) owns the project. Both use the selected conversation, not a shared live process. |
| [`neverd-harness-tui`](../tools/neverd-harness-tui/README.md) (`ndh-tui`) | Resume a saved conversation in a terminal, switch answer versions and use `F4` to inspect evidence for the selected turn. | The Harness runtime keeps each answer with its follow-ups. Press `A` to attach a record to the draft and `F5` to send. |
| `neverd-gui` and `neverd-harness-ui` | Inspect code, graphs, references and types. Ask Harness about the current selection and follow an answer back to an address. | The [plugin](gui-plugins.md) is a client, not the runtime. Its chat is separate. Switching projects cancels the attached request. |
| `neverd`, `neverd-worker` and `libneverd` | Provide command-line analysis, worker sessions and binary semantics. | Harness normally reads through a worker per object. The workbench plugin reads the active session through a local bridge. The model does not define instruction semantics. |

The [desktop package](../tools/neverd-gui/PACKAGING.md) can omit Harness. Both graphical clients start `neverd-harness serve --stdio` with different session modes. Sharing an executable does not share a conversation, writer lock or authorization.

The terminal and both graphical clients share a Qt image decoder. The
standalone composers upload normalized PNGs to their workspace drafts.
The GUI and terminal verify the saved size, dimensions and digest under
the active project's image root before displaying an attachment. The
terminal draws the preview in character cells. An explicit clipboard paste
starts a short-lived Qt GUI process so ordinary sessions work headlessly.
The workbench keeps local
drafts in memory and checks the CLI's `imageInputs` capability. On send it
stages one PNG per frame and commits the ordered batch with the question,
session and selection. The CLI rejects stale, interrupted or incomplete
batches. It accepts uploads only for a new turn or a queued follow-up.
The GUI session binding never carries image bytes.

The runtime stores each PNG by content hash under the owning project.
Durable queues, messages and native history hold references. The workbench
receives temporary handles to the displayed images and fetches one PNG at a
time for thumbnails or preview. The HTTP boundary verifies saved bytes before
encoding Responses, Messages or Chat Completions image blocks.
Read [image input and retention](../tools/neverd-harness/README.md)
for limits and model settings.

In standalone Harness, [Full access](../tools/neverd-harness/README.md#host-access) is the default. The model can fetch URLs and run commands as your OS account without per-call confirmation, including outside the project. Output can reach the model provider. The workbench chat, subtasks and MCP gateway do not inherit these tools.

Each client restores its own chat. The runtime resolves [per-chat model and effort choices](../tools/neverd-harness/README.md#model-configuration-and-execution) at dispatch, including queued turns. Only a model ID and effort can be overridden, and only on the configured provider. Workbench history actions are scoped to the current file binding; clearing requires the exact set the user confirmed.

For custom API connections, optional automatic protocol selection belongs to
`ModelProfile`. The configured protocol remains the fallback and the effective
profile carries the concrete wire format. The CLI resolves gateway metadata,
confirmed choices and model-family preferences for both clients. A catalog
can constrain the supported formats without supplying a destination URL.
The resolved protocol and endpoint remain part of history and preview identity.

**Source and VM documents.** Drop a local file onto a project in Harness
or open it directly in the workbench. Both clients use the same worker
readers for Lua, Java, Python, Web source, WebAssembly and .NET CIL.
A project hint selects controls, not file access. Each read stays bound to
the selected object. A document citation identifies a member, function,
view and row, never a native address. The receiving workbench verifies
the binding before navigating. Preview does not change the workbench.
[Reader tools](../tools/neverd-harness/README.md#tool-discovery).

In the evidence panel, filter member or function names, or find literal
text in source or instructions. Matching ignores case. Opening a result
reads the corresponding row in context. Back returns to the saved results.
Only a verified read can navigate the workbench, not the list of hits.
In workbench chat, copy a selection or the entire preview without changing
the draft. Click the magnifying glass or press `Ctrl+F` in the preview to
search the current page without changing the chat search. Use Enter and
Shift+Enter to move between matches. Esc closes this search; press it
again to dismiss the preview.

The workbench can show saved model choices without contacting a provider.
Opening the model list explicitly asks the runtime to read the saved
connection and fetch its catalog. The plugin gets IDs, local family labels
and supported effort choices, not credentials or raw responses. A catalog
request does not prepare analysis or acquire a project writer. The editor
stages both choices until the user applies them.

In the standalone workspace, open `/model` and choose Grok or OpenCode Go
from the [subscription selector](../tools/neverd-harness/README.md#subscription-sign-in).
The equivalent shell commands are `neverd-harness grok login` and
`neverd-harness opencode-go login`. The runtime owns device authorization,
credential storage and token renewal. The workbench plugin receives no
tokens. **Custom API** remains the default for entering a protocol, URL
and key. Switch back to it in the same menu or run `neverd-harness api use`
without signing out of either subscription. A failed subscription request
never falls back to a saved API key. Signing out of the active subscription
restores the previous API settings.

The [workbench chat](../tools/neverd-harness/README.md#chat-in-neverd-gui)
and standalone chat share a Qt text document for Markdown, not a QML
workspace or a session. Detaching reuses the panel and its process. The
workbench owns the mount throughout. The current chat window presents
its dialogs, including the host's selection preview. An external approval
belongs to the workbench workspace, not to the chat plugin.
The runtime owns the queue, chat history and counters. The workbench picker
works on the displayed messages; queue and branch actions use temporary
row keys, not caller-supplied message offsets. Branches start with public
text, not execution records or previous attachments. Archived rows are
outside the visible clear-history set. Moving a queued question into a
running turn requires the published queue key and the same live run.
A late click cannot steer the next answer. The client displays a temporary
user row, then reconciles it with the runtime transcript or restores the
draft. Neither client commits this preview to history. A live update
preempts an in-flight answer request, not its run. The same model receives
the new input as a user message. Neither client classifies free text as a
stop command, and the runtime starts no separate acknowledgement request.
Automatic effort still recognizes multilingual reasoning cues in each
message. Those cues select an effort level, never a cancellation.

An accepted update stays with its original turn. Storage keeps the question
and answer together, followed by the updates; both desktops display the
updates before the answer. In an idle chat, edit an update by its message
ID (a temporary edit handle in the workbench), never its displayed position
or text. An update is not an independent reply or workbench rewind point.
Saving preserves the draft and the original execution record. Future
context uses only retained inputs: a live turn groups them by run, while
restored reply versions can have a separate public record per input.

**Send from here** replaces the suffix at the owning question, keeping the
original continuation as another answer version in the same chat. Rebuild
the preceding completed turns from public messages. For a correction, send
the original question and accepted updates through that correction as
ordered user messages in one request. Retrying the answer keeps all accepted
updates. Do not replay tools, restore a later checkpoint, recall project
memory for this request or consume the current draft. A version switch is
local and restores that version's continuation without starting a run.

With `replyControls`, the workbench sees `canResend` on eligible inputs and
one-based `replyVersion` and `replyVersionCount` on versioned replies. Use
the current chat and temporary edit handle for both operations. Sending
requires a prepared workbench with the original object; switching requires
only the local writer lock. Opening an unchanged preview must preserve
handles, while replacing a prefix invalidates its affected tail.

An ordinary final answer ends a chat turn. Where ongoing
research requires a checked result, the first response to a live update can
instead use `end_turn` alone to cancel without certifying findings or
completing plan steps. Stop and `/stop` cancel directly, without asking
the model. The client sees public updates, elapsed time and selected usage
fields, not request bodies or private traces.

The plugin swaps unsent drafts in memory. With `localDraftControls`, a
confirmed save stores only text and cursor in the selected workbench
conversation. Opening history reports whether a copy exists, not the text.
Only an explicit load requests it. Saving and deleting use the same writer
lock as other chat changes and reject a stale preview or a different chat.

File and chat instructions for a workbench binding live under
`workbench-prompts/` in the private Harness home. The client receives only
the selected file and chat layers, not global instructions. A context
menu may target an inactive chat of the same file without activating it.
The writer checks the active chat, target and layers as read before saving. Opening an
editor does not start analysis, change the standalone selection or grant
access to investigation data.

[HarnessProcess](../tools/neverd-harness/client/HarnessProcess.cpp) assembles a large update before displaying any of it; the plugin receives only the public chat fields. The private desktop protocol is not MCP. The gateway and `neverd-mcp` share [version negotiation](../tools/common/transport/McpProtocol.h), not tools or permissions.

**[Background experts](../tools/neverd-harness/README.md#expert-checks).** The standalone runtime owns the queue, named transcripts, usage and per-chat results. A foreground turn can finish while a worker continues. A user-authorized local checker evaluates a staged text file; rejection returns diagnostics to the same expert. Only the runtime can publish that candidate after a pass. Approval is single-use and not restored from a project. The desktop is a client, not a second runner. These assignments are not workbench edits or ToolHub grants.

Use `/experts` in the GUI or TUI, or `run --ask-expert` on the CLI, for a named question without a checker. The runtime records who assigned it. An update targets one queued or active job by `job_id`, not a reusable name alone. A parent can use `read_subagent` with `wait=true` to collect that result without polling. Interrupting the wait leaves the worker running. An answer is not a verified delivery.

**[Batch scripts](../tools/neverd-harness/README.md#batch-scripts).** In standalone main or side chat, `/batch` reviews a project manifest before the runtime runs it. Headless `run --batch` uses the same pipeline. Only failed items go to named, data-only workers. A successful item trial authorizes neither publication nor code execution. For items with declared check counts, the runtime also requires an exact receipt from the approved checker on every path. The [Fast example](../tools/neverd-harness/examples/fast-acceptance/README.md) uses this for type and target-execution coverage. The approved updater builds a private toolchain; every item must pass again without trial proposals. An item can require additional replay counts from the same checker. A rejection of that suite also makes it mandatory for subsequent trials, with the exact proposal, optional reviewed vocabulary and failure evidence available to the same named worker. Both `/batch` and the CLI can reserve part of the existing per-item token limit for this work; neither retry nor replay resets the ledger. Only the runtime switches the versioned project release pointer. The next batch reads that pointer, and explicit rollback checks its current ID and the previous version's digests.

**[Batch series](../tools/neverd-harness/README.md#continue-across-batches).** Version 2 keeps a single approved plan, foreground slot, name reservations and per-item budgets until completion. All inputs are pinned at the start. A step takes the toolchain from its verified predecessor and checks the cumulative input set. The original worker can inspect its last published correction separately from a pending proposal. A sole successful proposal write hands off to local testing without asking the provider for an acknowledgement. One repair per logical item enters an update; a full replay decides whether more work is needed. Every step has its own receipt and atomic publication. A failed step stops the series without undoing earlier releases. Neither reopening a conversation nor reading a receipt authorizes another step.

The optional [CLI restart boundary](../tools/neverd-harness/README.md#restart-before-another-repair) is a completed scan with no work in flight. A fresh invocation must supply the previous process's checkpoint digest. The runtime checks the plan, working tree, original native transcripts, profile and limits before claiming the checkpoint. It restores the repair ledger and rechecks each transcript when its worker acquires a slot. It does not replay tool side effects or resume an ambiguous write.

[Supervised CLI series](../tools/neverd-harness/README.md#recover-a-worker-during-a-check) instead keep one local trial or staging update alive in the caller. The worker owns the model, expert audit and publication. The caller retains the continuation and local result in memory until the worker consumes them. A replacement must match the interrupted receipt, transcript, audit and approved plan. Only the CLI can opt into this single-flight path. No outstanding operation means no automatic restart.

**[Independent chat forks](../tools/neverd-harness/README.md#independent-chat-forks).** A fork copies completed public history into a new conversation without starting a model turn. Files remain shared within the project. Workers, pending commands and approvals stay with the source.

**Automatic reasoning effort.** In Auto, start a chat prompt with `ultrathink` or “Think carefully” to request the highest confirmed level for this turn. A quoted phrase is not a command. Otherwise Harness checks the task, linked context and tool results locally. Multiple constraints can justify high effort without an extra request; even a long translation can use low.

Only unclear tasks with at least two usable levels may incur **one extra, potentially billable check per turn**. The current model judges by default. To use a different model on the same server, open `/advisor`, select **Use advisor for Auto effort checks** and save. This is independent of automatic consultation. The main model still answers. Manual levels skip the check; retries and tools never repeat it.

The model sees only excerpts of the current and, when available, preceding user prompt. The check has no tools, at most 128 output tokens and an eight-second deadline. An invalid label falls back to local rules. The clock shows the check’s time and tokens, already included in the totals. Start with `NEVERD_HARNESS_LOCAL_EFFORT_ONLY=1` to keep selection local.

If the first step explicitly names `read_project_file` and both the tool and the usual conversation level are available, an otherwise unclear request starts at the usual conversation level without a separate check. The GUI shows why. The runtime still adjusts to actual results and failures.

For a known file path, Harness recommends reading the file directly rather than searching for it in parallel. In ordinary chat, if all tool calls for the request were successful project file reads, Harness asks the model to answer directly when the results suffice. It can still look up missing facts or perform requested checks. This is guidance, not a call limit: discovery and retries stay available. For a paid comparison of two hybrid Auto builds, add `--baseline-cli PATH --paired-rounds 3` to the live study below. The builds alternate order; `toolSteps` records tool categories by model step, without arguments.

The optional, billable [`ChatEffort.py --study`](../tools/neverd-harness/README.md#opt-in-text-quality-trials) comparison runs local-only Auto, hybrid Auto and four fixed levels on reasoning problems and read-only file chains. It verifies answers, file contents and read order, and counts the assessment time and tokens. The score uses the reply as displayed. The model is asked not to append calculations as notes to a value-only answer. Any notes it still supplies remain visible.

For paired runs, compare the displayed answer and the verified read chain before speed. Inspect `judgeMs`, `answerMs` and `toolMs` separately. Skipping a check need not save tokens or improve tail latency: higher effort can lengthen the answer phase.

Compare `p90Ms` and `p95Ms` as well as the median. `atOrAboveP90` includes all turns tied at the cutoff. `answerAfterProgressMs` includes generation and transmission, not just reasoning. Paired reports split text and file turns under `byWorkload`. Never add `p90AnswerQueueMs` and `p90AnswerAfterProgressMs`: their cutoffs can come from different turns.

In `auto.vsBaseline`, check both lost and gained answers. A positive `tokenDelta` means higher usage.

**Historical effort budget (off by default).** [`EffortBudget.py`](../tools/neverd-harness/README.md#historical-effort-budget) compares scored runs offline, not private chats. Only an ambiguous first question without tools can reuse `medium` or `high` instead of a model assessment. The model, endpoint and cap must match; manual effort, an enabled effort advisor, explicit depth and tool chains are unchanged. The desktop shows the level and reason. The paired `--history-budget` study is billable. Reject a candidate if any answer or required read fails, or if P90 latency and total tokens do not both decrease. To opt in, pass the validated JSON in `NEVERD_HARNESS_EFFORT_BUDGET` for one process; restart without it to disable.

Four paired rounds on `morph-dsv41flash-1214` scored 20/20 on both sides for the turns that actually changed. Their P90 fell 20.1% and tokens fell 16.2%. Across all 80 pairs, tokens fell 4.1% but P90 rose 7.4%. Both strict score differences (78/80 vs 80/80) were on unchanged tool turns. The experiment stays off.

**High-effort latency study.** [`--high-budget`](../tools/neverd-harness/README.md#high-effort-latency-study) tests a soft reasoning target derived offline from earlier successful runs. It preserves `high`, the answer cap and all checks. Only the isolated text trial receives it; normal chats and tool chains do not. Freeze the slow tasks from the old reference before comparing the same tasks again.

Four rounds on `morph-dsv41flash-1214` gave 7/8 in both arms on the previously slow tasks, but one correct answer was lost and a different one gained. P90 (the maximum at this sample size) rose from 17.730 to 37.861 s and total tokens from 18,584 to 24,669. The trial failed; ordinary Auto is unchanged.

**Native effort and calculation checks (off by default).** The billable [`--budget-trials`](../tools/neverd-harness/README.md#native-effort-and-calculation-trials) study compares hybrid Auto with two separate alternatives on complex opening questions. One requests `reasoning.effort=low` instead of `high` without reducing the answer limit. This is a level, not a token ceiling. The other keeps `high` and offers only `verify_calculation` in an isolated project. Two fresh Monty runs must agree, the model must receive the result and the displayed answer must match both that result and an independent reference. Compare correctness before P90 and total tokens, including all tool follow-ups. Neither trial changes ordinary chats or file permissions.

Three rounds yielded 82 complete triples out of 84. Two baseline assessments lacked measured usage or an answer. All three arms displayed the right answer on all 39 affected questions. Native `low` increased P90 there. Verification reduced P90 but used more tokens and matched only 38 answers. Neither alternative passed.

**Selective calculation verification (off by default).** The billable [`--selective-verification`](../tools/neverd-harness/README.md#selective-calculation-verification) study offers the calculator only for a first `high` counting question with linked constraints in an isolated project. Estimated output savings must exceed the cost of resending context and any extra opening input. This decision needs no model call. The shorter instructions omit unavailable workbench actions, not the question, code or results. Compare the same selected questions in both arms. Fewer repeated bytes alone do not prove lower token use or faster answers.

**Decision: keep hybrid Auto.** Four rounds on `morph-dsv41flash-1214` yielded 127 complete pairs. One baseline turn failed the request-count check; the pair was excluded without retrying. Compared with hybrid Auto, correct displayed answers rose from 124 to 126, but strict passes fell from 124 to 120. P90 latency fell 31.54% and total tokens fell only 0.18%. On the 39 selected turns, 33 trial answers matched the last calculation returned to the model. The trial failed the quality gate.

**Bounded calculation review (off by default).** Add [`--guard-calculation`](../tools/neverd-harness/README.md#bounded-calculation-review) to the paid selective study. Once two runs print the same single count, the model reviews the method without a tool. A failed run, unusable output or disagreement with the draft allows just one correction in total. The draft is held back. The calculator never replaces the answer; a remaining mismatch fails verification.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** Of 256 attempts, 126 pairs had complete measurements. Both policies passed 123 strict checks. Bounded review reduced overall P90 by 38.98% and total tokens by 7.40%. All 40 selected turns passed both the answer and evidence checks with one tool call each. Two incomplete pairs and a higher overall P90 in round three rule out enabling it by default.

**Forecasting verification gains (off by default).** Add [`--calculation-history`](../tools/neverd-harness/README.md#forecasting-verification-gains) to the bounded review study. Before billing, fit separate estimates for constrained counts involving arithmetic and for other eligible counts. Each class needs at least three distinct tasks, correct verified answers and positive median time and token savings for every task. The conservative estimate must exceed the current replay cost. Otherwise the model receives the unchanged hybrid Auto request. Forecasting makes no provider call.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** The forecast admitted 12 of 40 candidates. Of 256 attempts, two pairs had incomplete accounting. Across 126 complete pairs, both policies passed 120 strict checks. Forecasting reduced overall P90 by 19.82% and total tokens by 10.09%. One admitted answer matched a repeatable but wrong calculation. P90 rose in round three and token use rose in round four.

**Blind cross-check (off by default).** Add [`--cross-check-calculation`](../tools/neverd-harness/README.md#blind-calculation-cross-check) to the forecast study. On admitted tasks the same model first counts valid cases, then starts again with only the original question and counts exclusions from a larger finite set. The runtime subtracts the exclusions and shows both methods to the model for a final answer without tools. Agreement can still be wrong: the study checks the answer against an independent reference. All 32 evaluation turns are separate from calibration.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** Over 256 attempts, correct answers fell from 120/128 to 119/128. Three baseline turns had unexpected request counts and two experimental turns returned no answer. Across the 123 complete pairs, strict passes fell from 117 to 110. P90 fell 7.42%, but token use rose 7.49%. Of the 27 complete pairs selected for verification, 24 produced two usable results. The extra input cost exceeded the output savings.

**Local cross-check in one request (off by default).** Use [`--local-cross-check`](../tools/neverd-harness/README.md#single-request-local-cross-check) instead of the blind check. On selected turns the same model submits a direct counting program, a separate program that counts exclusions, and its final answer together. Each program runs twice in fresh local interpreters. The runtime checks both results against the declared answer without asking the model again. Neither result replaces the answer. A shared generation can still repeat a mistake, so the 32 new turns use independent reference answers and never enter calibration.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** Across 256 attempts, correct answers fell from 119/128 to 105/128. In 122 complete pairs, P90 rose 15.75% and tokens rose 5.89%. The 32 selected experimental turns each used one model request. Five returned no usable answer. On ten more, the two counts agreed but the model had committed a different, incorrect answer.

**Certified counts (off by default).** [`--certified-count`](../tools/neverd-harness/README.md#certified-count-delivery) accepts only fully specified, bounded integer counts in a small English or Chinese notation. Otherwise hybrid Auto handles the request unchanged. The model supplies two programs in one request, not the answer. The runtime enumerates the original domain independently. It returns its own integer only if both programs repeat reliably and confirm the full population, exclusions and solution count. A missing check is not a pass; there is no second model request.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** Across 256 attempts, correct answers rose from 98/128 to 108/128. Six pairs lacked comparable usage. On the 122 complete pairs, P90 fell 59.56% and tokens fell 19.28%. The experiment delivered 27 correct counts in 32 selected turns. Five returned no number, including one where the baseline was correct. The quality and accounting checks did not pass. The comparison used hybrid Auto at `f9a982c5bb`, before the later tool-free prompt change.

**One fallback to hybrid Auto (off by default).** In [`--count-fallback`](../tools/neverd-harness/README.md#hybrid-auto-after-an-inconclusive-count), if a completed request fails the two-program check, Auto receives only the original question, without tools, programs or candidate answers. Return a number only if the plain decimal reply matches independent enumeration. A correct fallback is not a certificate. Count the time and tokens of both calls. Do not retry communication failures.

**Four rounds, measurement only. Keep hybrid Auto.** The 32 calibration turns yielded a zero budget. In the separate 256-turn experiment on `morph-dsv41flash-1214`, correct answers rose from 108/128 to 124/128. Across 124 complete pairs, P90 fell 55.52% and tokens fell 14.40%. All 32 selected turns passed the first check. No fallback ran, so these gains do not measure its benefit. Live base: `870579dfc8`. After integration the opening cost changed and the preflight rejected those receipts.

**Sequential file reads (off by default).** [`--serial-read-study`](../tools/neverd-harness/README.md#serial-project-reads-in-hybrid-auto) replays ten earlier file turns offline before comparing hybrid Auto on new tasks. In read-only chat, an explicit request to use `read_project_file` lets the experimental arm offer just that tool, without lowering effort. A failed read restores discovery. Both arms must read dependencies in order and send each exact result with its call ID on the next model step. An extra search or a correct guess without evidence fails the strict score.

**Four rounds on `morph-dsv41flash-1214`: keep hybrid Auto.** Over 256 attempts, correct replies changed from 105/128 to 115/128. On the 96 file pairs, complete evidence chains went from 92 to 96 and strict passes from 70 to 83. File P90: -11.78%; tokens: -40.92%. In 4 file pairs the baseline alone was correct. One text attempt lacked an answer and comparable usage. No automatic rollout.

**Answer checks after file reads (off by default).** [`--read-review-study`](../tools/neverd-harness/README.md#checking-answers-after-project-reads) compares the earlier serial reader with the same reader plus a check in the existing model request. Harness checks one exact excerpt per read in order, checks claimed literal values against the files and withholds the answer on disagreement. Agreement is not proof: the visible answer and the full evidence chain are scored separately. After five seconds without model progress, Harness shows that it is waiting and shortens only the extra guidance for later steps. It does not resend the request, replay tools, lower effort or drop evidence.

**Four new rounds: keep the experiment off.** Across 256 attempts, correct visible answers fell from 119/128 to 73/128 and strict passes from 117/128 to 70/128. File P90 rose 8.60%; file tokens rose 10.46%. The most common failure was a malformed check packet. A waiting notice is not a speedup.

**Local checks without a required format (off by default).** [`--local-read-study`](../tools/neverd-harness/README.md#local-checks-without-changing-the-answer-format) keeps the serial reader’s normal answers. Only whole, unambiguous requests for an integer aggregate or a JSON field can be checked against the actual ordered file results. If the evidence or answer is inconclusive, Harness leaves the reply alone. Only a clear contradiction permits one billable recheck without tools. The model gets neither the draft nor the expected value. If the recheck fails, Harness reports that it could not verify the answer. The strict evidence criteria still apply.

**Four rounds, 256 attempts: keep off.** Visible answers correct rose from 114/128 to 118/128 and strict passes from 112/128 to 115/128. Of 52 local checks, 51 matched and one was inconclusive. No live reply was corrected, so the gain cannot be credited to rechecking. Seven previously correct answers were lost. One baseline turn lacked usage; across 127 metered pairs, P90 rose 3.66% and tokens rose 0.47%.

**Follow-ups and tables (off by default).** [`--relational-read-study`](../tools/neverd-harness/README.md#checking-follow-ups-filters-order-and-lookups) compares serial reads alone against the same reader with local checks for arithmetic on the last displayed answer, conditional aggregates, numeric ordering and unique column lookups. A previous answer is an operand, not proof. A tie, ambiguous mapping, missing link or unsupported request leaves the reply unchanged. Only a proven conflict permits one paid, tool-free recheck. The model need not supply a verification packet.

**Four rounds, 256 attempts: keep off.** Correct visible answers rose from 102/128 to 110/128 and strict passes from 102/128 to 106/128, but five previously correct answers were lost. No live recheck occurred, so the gain cannot be attributed to correction. One baseline turn lacked usage. Across 127 metered pairs, P90 rose 1.98% and tokens rose 1.84%.

**Conclusions in ordinary replies (off by default).** [`--conclusion-read-study`](../tools/neverd-harness/README.md#checking-conclusions-in-ordinary-replies) checks the complete claim against the file evidence. It preserves formatting and does not require structured output. For a lookup, the row, column and direction must agree. Only a clear contradiction permits one paid recheck. Ambiguous replies stay unchanged; a local match never raises the score. [Four-round comparison with serial reads and decision](https://github.com/NeverSight/NeverD/pull/3125).

**Linking sentences to file evidence (off by default).** [`--discourse-read-study`](../tools/neverd-harness/README.md#linking-evidence-across-sentences) binds a claim to the requested row and column, even if another row is mentioned last. It checks supporting facts and compares the claimed values, not keywords. Ambiguous references and competing conclusions keep the original reply. Only a clear contradiction permits one paid recheck. No structured reply or scoring change. Four rounds: 255 receipts for 256 attempts. Across 127 recorded pairs, visible correct 111 → 113, strict passes 105 → 109, P90 9.263 → 8.257 s. Tokens fell 2.30% on 124 metered pairs. Direct lookups remained 26/32 in both arms. All ten multi-clause drafts were indeterminate; no live recheck.

**Independent statement reader (off by default).** [`--semantic-read-study`](../tools/neverd-harness/README.md#independent-reading-of-file-claims) asks the same model once in isolation only if an unresolved multi-sentence reply contains one locally verifiable claim. The reader sees the question and draft, not the evidence files or answer key. It must identify the same statement, source and value as the local check. Only a proven conflict permits one recheck; uncertainty preserves the original reply. Both requests count toward cost. Across 256 attempts, all 21 multi-clause cases stayed unresolved. The reader and recheck were never called. Direct lookups: 21/32 → 22/32, not evidence of a reader benefit.

**Extract first, verify locally (off by default).** [`--candidate-read-study`](../tools/neverd-harness/README.md#extracting-a-candidate-before-local-proof) lets a separate, tool-free reader quote one candidate from an unresolved multi-sentence reply without a local nomination. It shares the single assessment slot with effort routing. The local checker must prove the statement, literal value and mapping direction against the original evidence. A bare arrow between overlapping domains is not enough. Only a proven conflict allows one answer recheck. Neither extraction nor agreement earns credit. In 256 turns (127 fully metered pairs), 13 extractions used 3,926 tokens. All 11 lookup selections failed the private format check and two other candidates lacked proof. None triggered a recheck. Direct lookups: 17/32 → 15/32.

**Locate by fragment ID (off by default).** [`--locator-read-study`](../tools/neverd-harness/README.md#locating-answers-by-fragment-id) asks the private reader for a fragment number or a directed pair `[sourceID,targetID]`, never a value. `[2,2]` names both roles in one statement; `[2,3]` links an explicit topic to its next property. Local code checks the complete answer and ordered file evidence. Ambiguity preserves the reply. Only a proven conflict permits one paid recheck. Four rounds, 256 turns: all 14 lookup selections parsed, but none passed local proof. No recheck. On 125 comparable pairs, visible correct 94 → 97, strict passes 88 → 91, P90 +2.60%, tokens +1.48%.

**Select a verified candidate (off by default).** [`--choice-read-study`](../tools/neverd-harness/README.md#selecting-locally-verified-candidate-ids) checks all complete claims and adjacent topic–property pairs against the entire answer and ordered file evidence. No qualifying candidate means no extra request. Otherwise a private reader may return only a listed ID such as `C1`, or `?` to abstain. Only a proven conflict allows one paid recheck. Selecting a candidate does not earn credit. All 18 candidate sets were empty (15 lookups, three filters). No reader call or recheck. Four rounds, 128 fully metered pairs: correct 103 → 102, strict passes 98 → 95, P90 +7.02%, tokens +1.46%.

**Directed evidence from file reads (off by default).** [`--graph-read-study`](../tools/neverd-harness/README.md#building-a-directed-evidence-graph-during-reads) records the ordered call and file chain, field roles, column positions and record numbers while reading a lookup table. Roles follow the query, not the column order. Only an explicit binding supported by the whole draft can go to the private ID selector. Ambiguous sources or directions do not trigger a recheck. Only a proven conflict permits one paid recheck. In four rounds (256 attempts), direct lookups went from 20/32 to 25/32 correct. Seven remained ambiguous; there were no rechecks. On 127 fully metered pairs, correct answers rose from 106 to 111 and strict passes from 100 to 105. P90 fell 11.85% and token use fell 3.42%. These changes cannot be attributed to the graph. After dev changed the system instructions, both arms were checked again offline. The live figures refer to the frozen build.

**Binding answers to read evidence (off by default).** [`--binding-read-study`](../tools/neverd-harness/README.md#binding-natural-answers-to-directed-evidence) checks a named property and its subject against the directed graph. Every supporting row must hold and repeated answers must agree. A lone value with overlapping roles needs an explicit one-field request and a distinct, witnessed reverse edge to establish a conflict. Unclear direction or an unsupported claim does not justify a recheck. No public answer format or extra classifier is required. Four rounds, 256 attempts: direct lookups stayed at 22/32. Ten replies were unresolved; no private selections or rechecks occurred. On 126 comparable pairs, exact answers fell from 108 to 105 and strict passes from 103 to 101. P90 rose 7.91% and tokens 0.84%.

**Generation-time references (off by default).** [`--citation-read-study`](../tools/neverd-harness/README.md#citing-a-file-record-during-answer-generation) invites one optional, private reference to the final table record in the same response. Harness checks the key, field direction, public conclusion and every supporting claim against ordered read receipts. The user sees only the answer. A missing or invalid reference is not itself a contradiction. Only a proven conflict permits one tool-free recheck. The 10 unresolved historical answers were simulated at their recorded clause counts; their original text was unavailable.

**Four rounds, 256 turns (serial reads → references).** No turn was replayed. Before the audit fix (5 pairs): 4 → 5 exact answers, 4 → 3 strict passes, P90 5.643 → 4.341 s and 10,556 → 10,772 tokens. After the fix (123 pairs): 104 → 116 exact answers, 98 → 104 strict passes, P90 12.784 → 13.880 s and 370,043 → 388,597 tokens. On 30 direct lookups after the fix, strict passes fell from 23 to 22. The experiment stays off by default.

**Query-based references (off by default).** [`--anchor-read-study`](../tools/neverd-harness/README.md#building-a-citation-from-the-query) copies the two field names and the exact key from the question. The model must find the record and provide the value. Harness checks all five fields and the public answer. An invalid reference still fails strict scoring; only a proven contradiction allows a recheck.

**New tasks, 4 rounds (serial reads → template).** Across 128 pairs, exact answers rose from 109 to 111, strict passes stayed at 106, P90 rose from 9.726 to 10.013 s and tokens from 355,694 to 361,934. On 32 direct lookups, strict passes fell from 26 to 25. Two correct answers cited the wrong record. This is not a replay of the five historical failures.

**Lookups with shared IDs (off by default).** When the same ID occurs in both lookup columns, [`--role-read-study`](../tools/neverd-harness/README.md#separating-overlapping-lookup-roles) shows the columns in file order and identifies where to match the key and where to read the answer on the same row. The citation still runs from key to value. The model supplies the record number and value. A bad citation still fails strict scoring, and only a proven contradiction allows a recheck.

**New tasks, 4 rounds (serial reads → column cues).** Over 256 turns: exact answers 106/128 → 115/128; strict passes 101/128 → 108/128; P90 12.311 → 11.209 s; 373,016 → 384,383 tokens across 126 comparable pairs. On shared IDs, strict passes 14/20 → 18/20. The experiment stays off: six paired strict losses and higher token use.

**Step-specific file guidance (off by default).** [`--lean-read-study`](../tools/neverd-harness/README.md#step-specific-guidance-for-read-only-files) shortens the instructions for each read, not the evidence. It keeps discovery available for unknown paths. After the last verified read it reminds the model about filters, separators or the direction of a lookup. A correct answer cannot rescue an invalid citation. Only a proven conflict allows a recheck.

**New tasks, 4 rounds (serial reads → step guidance).** In 256 turns: exact answers 107/128 → 120/128; strict passes 102/128 → 118/128 (21 gains, 5 losses); P90 11500 → 11629 ms; 362300 → 341452 tokens across 128 comparable pairs. Shared IDs: strict passes 16/20 → 17/20, P90 7247 → 7739 ms, 62032 → 60093 tokens. The adoption criteria were not met.

**Reading and answering separately (off by default).** [`--phase-read-study`](../tools/neverd-harness/README.md#independent-reading-and-answer-prompts) keeps a serial-only control and crosses two reading prompts with two answer prompts under identical evidence checks. Only a uniquely resolved lookup gets the new instruction: take the record number and target value in one pass, without reversing the fields. An invalid citation still fails strict grading. Only a proven conflict permits a recheck. If the gateway rejects the pinned endpoint, the read trial fails without switching protocols. Ordinary chats keep automatic fallback.

**Four rounds, 256 turns; serial → combined.** Exact 38/56 → 55/56, strict 35/56 → 51/56, P90 11857 → 13535 ms. One control lacked complete usage; 55 metered pairs used 184932 → 159843 tokens. Shared IDs: strict 12/20 → 17/20, P90 7365 → 6836 ms. With short reads fixed, the new answer prompt reduced draft reasoning from 5676 to 4500 tokens. Three correct replies cited the wrong record. Four strict regressions and higher overall P90 rule out enabling it.

**CSV record numbers and read latency (off by default).** [`--record-read-study`](../tools/neverd-harness/README.md#csv-record-numbers-and-read-latency) tests two changes separately and together. A local index pairs every source key with its original CSV record number, counting the header as 1. It neither singles out a match nor supplies the result column. When the next read is unambiguous, Auto can request `low` for that step alone. The model still requests each file in order. The answer and any recheck keep their usual effort. A wrong record still fails strict grading; only a proven conflict permits a recheck.

**Offline calibration.** Both controls reproduced all 88 requests from the earlier file tasks. Only the effort changed on 28 pending reads. Seven drafts received a full index. In separate tests, all 48 valid references passed and all 384 damaged or unsupported references failed. These are not live-model speed or accuracy measurements.

**New questions, four rounds, 256 turns; serial → combined.** Exact answers 47/56 → 54/56, strict passes 45/56 → 53/56, end-to-end P90 11639 → 11402 ms, tokens across 56 comparable pairs 197633 → 194197. With overlapping IDs, strict passes were 17/20 → 19/20. File P90 rose from 5234 to 6521 ms. Both overall P90s came from untreated text questions. Correct answers citing the wrong record fell from 3 to 0 when only the index was added to the one-pass control.

**Diagnostic only.** Turn 214 had a wrong public answer and an internal citation marker in the response log. We counted it as a failure, kept its cost and time, and never repeated it. Only 255 turns have full grades. The subsequent isolation fix was tested offline only. One strict regression and slower file tasks rule out enabling this by default.

**Indexed answer effort (off by default).** [`--indexed-draft-study`](../tools/neverd-harness/README.md#reasoning-effort-for-indexed-answers) keeps the full local CSV index. Only when an explicit key identifies one record and Auto chose `high` solely because several reads were needed may the first answer request use `low`. If the index does not fit, the level stays unchanged. Only a proven contradiction triggers a fresh check at `high`. An incorrect citation still fails strict grading.

**Offline check on earlier questions.** All 184 control requests matched the original build. Compared with the previous combination, only the effort on 7 indexed answer requests changed. Of 432 separate citation tests, all 48 valid references passed and all 384 invalid or unsupported references failed.

**4 rounds, 256 live turns on new tasks (sequential reads → candidate).** Exact answers: 46/56 → 49/56; strict passes: 43/56 → 48/56. End-to-end P90: 12749 → 13776 ms. Total tokens across 52 metered pairs: 175690 → 162896. On file tasks, strict passes were 39/48 → 44/48 and P90 was 9631 → 9050 ms. For overlapping IDs, strict passes were 17/20 → 18/20 and P90 was 9631 → 8806 ms.

**Diagnostic only.** With the read policy and local index fixed, the indexed answer requests used 6623 → 5566 reasoning tokens and their P90 was 1862 → 1638 ms (previous combination → candidate). Strict passes for shared IDs: 19/20 → 18/20. Only 17/20 candidate citations could be tied to the requested record and fields. Across all files, however, the last drafts used more reasoning tokens than sequential reads (6336 → 8510, sequential → candidate).

The candidate had 2 strict regressions against sequential reads. Turn 10 delivered no text on a follow-up without an index. It counts as a failure, including time and tokens, with no retry. The other regression had both a wrong answer and a wrong record number. The scorer recorded 255/256 turns. Extra requests on 8 text turns failed the request check. They remain in the pass rates and P90, not in paired costs. The feature stays off by default.

**Waiting for sequential reads (off by default).** In the previous trial’s three slowest turns with overlapping IDs, reads took 79.89% of total time. The first request alone took 16613 ms to show progress across those turns. [`--read-wait-study`](../tools/neverd-harness/README.md#waiting-for-sequential-file-reads) tests whether Qt can load its local TLS defaults while opening a read-only HTTPS workspace. This step makes no connection and requests no key. The model must still read one file at a time. The candidate keeps the full source index, field direction and citation checks without reducing reasoning effort. Compare P90 both from submission and including startup.

Across 4 rounds (256 turns), the sequential control and the candidate each ran 56 turns. Exact answers rose from 41/56 to 50/56 and strict passes from 40/56 to 48/56. Overall P90 fell from 27615 to 25960 ms. Seven text turns used automatic recovery; all counted toward quality and time, but six pairs lacked comparable request sequences. The 50 comparable pairs used 173482 vs 164940 tokens.

File strict passes rose from 36/48 to 43/48, and those with overlapping IDs from 15/20 to 17/20. Yet P90 rose by 4.88% and 7.48% respectively. The index alone passed 20/20 in the overlap group. Adding preparation lost two answers and one correct answer cited the wrong record. Preparation stays off.

In the main and side chats, look under the reply for the level sent on the latest request and the reason. If the initial decision differed, open the clock to compare. **Provider default** means no explicit level was sent. This display does not measure the model’s internal reasoning.

## Optional cross-machine channels

The standalone desktop, CLI and terminal can explicitly connect one open project to an
independently deployed [NeverD Collab](../tools/neverd-collab/README.md)
server. This does not start a server, join local peer coordination or
change the default entry point. The runtime owns the in-memory token and
HTTP requests. A disabled project creates no network client. The server
owns accounts, channel history, thread links and question receipts, not
investigation state. Ordinary incoming text is shown in a separate plain-text
inbox, never dispatched as a model or tool action. Workbench attachments
and restricted access cannot connect.

A second, default-off [agent grant](../tools/neverd-harness/README.md#agent-collaboration-separate-opt-in)
binds one main chat, one remote agent, one model and a local round limit
(default 4). There is no spending limit unless explicitly configured.
It starts at a fresh cursor and verifies the board, channel, sender
and recipient independently of the manual inbox. The server atomically
claims new addressed work before a model call. By default the client
first waits for overlapping, reciprocal peer polls on the same channel.
This ephemeral server hint is separate from the durable claim and final
result. Pickup notifications share the peer poll, not the inbox cursor.
Each handoff must extend an open exchange. Only that thread's contributions
carry forward. Terminal results never wake an idle chat. A foreground
`delegate_to_peer` call can wait directly or join via `collect_peer_result`
in the same run. Results are untrusted advice. The separate automatic
client has no tools or access to chat history. Usage is recorded in the
owning session. Only a capped grant reserves the configured token window
plus capped output before a request and stops on uncertain billing. No
grant or pending call is restored from disk.

## Tool sharing is not project sharing

The [Tool Center](harness-tools.md) registers local MCP servers and eligible process plugins once. `ToolHub` selects sources separately for Harness and external clients, using the existing [Tools layer](tools-layer.md). Both grants start off. Installing a workbench plugin does not grant either permission.

External clients use `neverd-harness gateway --stdio` without an open window. They share a catalog, not running providers, credentials or conversations. To inspect a specific input or an explicitly shared workbench session, use [NeverD MCP](../tools/neverd-mcp/README.md) with `--file` or `--attach`. Both registration paths default to the name `neverd`. When using both in one client configuration, give the direct connection a distinct name with `--name`.

The evidence inspector uses the selected worker or MCP provider on the next read. A read already in progress keeps its original source. In plugin chat, an address in a question is not a destination. When the bridge advertises `evidencePreview`, `previewEvidence` returns the saved text for a run in the displayed conversation, not the arguments or provider metadata. It neither starts a worker nor changes the desktop inspector. `locateEvidence` reads the record again for an explicit jump. Neither call issues a navigation event; the plugin ignores a late response to a superseded or dismissed preview. Following native code evidence requires a complete, successful read with a resolved address from the same live worker attachment. The workbench checks the project, session and revision again. Older evidence remains readable. An empty disassembly is not a jump target. A function with no cross-references is still navigable if the worker can confirm its address at the same revision.

Harness checks that snapshot pages are consecutive and reach the declared end. A gap or an early end leaves only the verified prefix, marked partial. The inspector offers navigation and rename proposals only for a [verified saved location](../tools/neverd-harness/runtime/WorkbenchLink.cpp). The runtime rereads the evidence on use. For an open project, the user approves the change in the matching workbench, which alone performs the edit.

The workbench advertises its `handoff` operations in `get_info` even without the chat plugin. Harness checks the operation and receipt support before recording a write intent. If an offline open returns `project_locked` before any write, a pending rename stays `pending` for review in the workbench. If the reply to a live write is lost, check the receipt; do not repeat the write.

## Linked desktop workflow (no model required)

1. **Locate a saved result.** In the [evidence inspector](../tools/neverd-harness-gui/ui/EvidenceView.qml), read a named function with the native worker and choose **Open in the NeverD workbench**. A [location link](gui.md) uses the resolved RVA and view, not the query. Choose explicitly between projects with identical bytes or after a move. A different build is refused. An unverified location or revision stays historical.
2. **Return one observation.** Select code in the linked window. Enter a question in the plugin and use ↗, not Send. Check the investigation, conversation, address, text and source evidence ID. Confirm to append the observation to that draft, without sending it to a model. Cancelling or changing projects transfers nothing. No private chat, credentials or grants are copied.
3. **Review a rename.** From evidence at a function entry, propose a name. In Changes, select **Review in workbench**. Attached chat still has no `propose_change`. The [reviewed command](https://github.com/NeverSight/NeverD/issues/2206) requires a clean, matching live project backed by the input’s sidecars. Compare both names and the cited evidence before approving. Resolve dirty notes separately and refresh evidence. After a lost reply, **Check receipt** only reads history and the name. Undo requires the matching history head.

For example, a function accepting only byte values 1 and 2 does not establish that the byte means “version”. Keep the observed check separate from the interpretation. A valid citation confirms the source, not the analyst's conclusion.

## Acceptance and product decision

Test the round trip with a renamed input, another build, two projects for identical bytes, an intervening edit and a lost reply. Confirm that a rejected change leaves the project intact, an accepted one can be undone at the matching history head, and a gateway client gains no access to the investigation.

Compare workbench-only analysis, the embedded assistant, an external agent using the same engine and the linked Harness workspace. Measure time to a correct, independently checked answer, incorrect changes accepted, recovery time the next day and model cost. Report single-function and cross-object tasks separately. Change the default entry point only if the results justify it. This architecture does not require a new engine, global daemon, second project writer or separate installer.

Copy the [blank CSV](../tools/neverd-harness/tests/fixtures/handoff-study-template.csv) for each participant and assign a distinct anonymous block number. Use [HandoffStudy.py](../tools/neverd-harness/tests/HandoffStudy.py) to summarize the records. Missing measurements appear as `NA`. No human trial results are included.
