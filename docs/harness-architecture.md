**Languages**: [English](harness-architecture.md) | [简体中文](zh-CN/harness-architecture.md) | [繁體中文](zh-TW/harness-architecture.md) | [日本語](ja/harness-architecture.md) | [한국어](ko/harness-architecture.md) | [Français](fr/harness-architecture.md) | [Deutsch](de/harness-architecture.md) | [Español](es/harness-architecture.md) | [Italiano](it/harness-architecture.md) | [Русский](ru/harness-architecture.md) | [العربية](ar/harness-architecture.md)

[← Documentation index](README.md)

# NeverD Harness and Workbench architecture

**Implemented architecture. The default entry point is unchanged.** The desktop package offers two independent entry points. Start in Harness for questions spanning files or sessions. Open the workbench directly to inspect a known location or edit a project. Neither window needs the other to remain open.

## What ships today

| Entry point | Responsibility | Boundary |
|---|---|---|
| `neverd-harness-gui` and `neverd-harness run` | Manage investigations across objects, with goals, conversations, evidence and reviewed proposals. | The [Harness runtime](../tools/neverd-harness/README.md) owns the project. Both use the selected conversation, not a shared live process. |
| `neverd-gui` and `neverd-harness-ui` | Inspect code, graphs, references and types. Ask Harness about the current selection and follow an answer back to an address. | The [plugin](gui-plugins.md) is a client, not the runtime. Its chat is separate. Switching projects cancels the attached request. |
| `neverd`, `neverd-worker` and `libneverd` | Provide command-line analysis, worker sessions and binary semantics. | Harness normally reads through a worker per object. The workbench plugin reads the active session through a local bridge. The model does not define instruction semantics. |

The [desktop package](../tools/neverd-gui/PACKAGING.md) can omit Harness. Both graphical clients start `neverd-harness serve --stdio` with different session modes. Sharing an executable does not share a conversation, writer lock or authorization.

In standalone Harness, [Full access](../tools/neverd-harness/README.md#host-access) is the default. The model can fetch URLs and run commands as your OS account without per-call confirmation, including outside the project. Output can reach the model provider. The workbench chat, subtasks and MCP gateway do not inherit these tools.

Each client restores its own chat. [HarnessProcess](../tools/neverd-harness/client/HarnessProcess.cpp) assembles a large update before displaying any of it; the plugin receives only the public chat fields. The private desktop protocol is not MCP. The gateway and `neverd-mcp` share [version negotiation](../tools/common/transport/McpProtocol.h), not tools or permissions.

**[Background experts](../tools/neverd-harness/README.md#expert-checks).** The standalone runtime owns the queue, named transcripts, usage and per-chat results. A foreground turn can finish while a worker continues. A user-authorized local checker evaluates a staged text file; rejection returns diagnostics to the same expert. Only the runtime can publish that candidate after a pass. Approval is single-use and not restored from a project. The desktop is a client, not a second runner. These assignments are not workbench edits or ToolHub grants.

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

In the main and side chats, look under the reply for the level sent on the latest request and the reason. If the initial decision differed, open the clock to compare. **Provider default** means no explicit level was sent. This display does not measure the model’s internal reasoning.

## Tool sharing is not project sharing

The [Tool Center](harness-tools.md) registers local MCP servers and eligible process plugins once. `ToolHub` selects sources separately for Harness and external clients, using the existing [Tools layer](tools-layer.md). Both grants start off. Installing a workbench plugin does not grant either permission.

External clients use `neverd-harness gateway --stdio` without an open window. They share a catalog, not running providers, credentials or conversations. To inspect a specific input or an explicitly shared workbench session, use [NeverD MCP](../tools/neverd-mcp/README.md) with `--file` or `--attach`. Both registration paths default to the name `neverd`. When using both in one client configuration, give the direct connection a distinct name with `--name`.

The evidence inspector uses the selected worker or MCP provider on the next read. A read already in progress keeps its original source. In plugin chat, an address in a question is not a destination. Following evidence requires a complete, successful read with a resolved address from the same live worker attachment. The workbench checks the project, session and revision again. Older evidence remains readable. An empty disassembly is not a jump target. A function with no cross-references is still navigable if the worker can confirm its address at the same revision.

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
