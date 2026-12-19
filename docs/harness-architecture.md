**Languages**: [English](harness-architecture.md) | [简体中文](zh-CN/harness-architecture.md) | [繁體中文](zh-TW/harness-architecture.md) | [日本語](ja/harness-architecture.md) | [한국어](ko/harness-architecture.md) | [Français](fr/harness-architecture.md) | [Deutsch](de/harness-architecture.md) | [Español](es/harness-architecture.md) | [Italiano](it/harness-architecture.md) | [Русский](ru/harness-architecture.md) | [العربية](ar/harness-architecture.md)

[← Documentation index](README.md)

# NeverD Harness and Workbench architecture

**Proposal, not a change to the defaults.** Keep one desktop distribution with two entry points. Start an investigation in Harness when the question spans files or sessions. Open the workbench directly when the analyst already knows the location or wants to edit a project. Neither route should require the other window to stay open for independent work.

## What ships today

| Entry point | Responsibility | Boundary |
|---|---|---|
| `neverd-harness-gui` and `neverd-harness run` | Manage investigations across objects, with goals, conversations, evidence and reviewed proposals. | The [Harness runtime](../tools/neverd-harness/README.md) owns the project. Both use the selected conversation, not a shared live process. |
| `neverd-gui` and `neverd-harness-ui` | Inspect code, graphs, references and types. Ask Harness about the current selection and follow an answer back to an address. | The [plugin](gui-plugins.md) is a client, not the runtime. Its chat is separate. Switching projects cancels the attached request. |
| `neverd`, `neverd-worker` and `libneverd` | Provide command-line analysis, worker sessions and binary semantics. | Harness normally reads through a worker per object. The workbench plugin reads the active session through a local bridge. The model does not define instruction semantics. |

The [desktop package](../tools/neverd-gui/PACKAGING.md) can omit Harness. Both graphical clients start `neverd-harness serve --stdio` with different session modes. Sharing an executable does not share a conversation, writer lock or authorization.

## Tool sharing is not project sharing

The [Tool Center](harness-tools.md) registers local MCP servers and eligible process plugins once. `ToolHub` selects sources separately for Harness and external clients, using the existing [Tools layer](tools-layer.md). Both grants start off. Installing a workbench plugin does not grant either permission.

External clients use `neverd-harness gateway --stdio` without an open window. They share a catalog, not running providers, credentials or conversations. To inspect a specific input or an explicitly shared workbench session, use [NeverD MCP](../tools/neverd-mcp/README.md) with `--file` or `--attach`. Both registration paths default to the name `neverd`. When using both in one client configuration, give the direct connection a distinct name with `--name`.

## Proposed handoff

1. **Open evidence at its source.** Today the [evidence button](../tools/neverd-harness-gui/ui/EvidenceView.qml) passes only the object ID. Resolve the saved evidence against the intended analysis project. Reuse [workbench links](gui.md) with the input hash, a verified relative address and the requested view. Reject a different build. If the project is ambiguous, ask the analyst. If the location or revision cannot be verified, show the historical record instead of guessing.
2. **Continue in an investigation.** Let the analyst choose a destination and preview the question, selection and evidence to transfer. Preserve origin and scope. Never merge private conversations or grants just because two objects have the same hash. Cancelling must leave the destination unchanged.
3. **Review without closing the workbench.** Today an attached chat cannot use `propose_change`, and a standalone writer needs the workbench to release its lock. Reuse the reviewed rename in [#2206](https://github.com/NeverSight/NeverD/issues/2206). Show both names, rationale and evidence. Do not save unrelated edits. After approval, the current writer rechecks the input, revision and old value, saves once and returns a receipt. Reject stale edits. Do not retry an uncertain write or undo across intervening edits.

For example, a function accepting only byte values 1 and 2 does not establish that the byte means “version”. Keep the observed check separate from the interpretation. A valid citation confirms the source, not the analyst's conclusion.

## Acceptance and product decision

Test the round trip with a renamed input, another build, two projects for identical bytes, an intervening edit and a lost reply. Confirm that a rejected change leaves the project intact, an accepted one can be undone at the matching history head, and a gateway client gains no access to the investigation.

Compare workbench-only analysis, the embedded assistant, an external agent using the same engine and the linked Harness workspace. Measure time to a correct, independently checked answer, incorrect changes accepted, recovery time the next day and model cost. Report single-function and cross-object tasks separately. Change the default entry point only if the results justify it. This proposal does not require a new engine, global daemon, second project writer or separate installer.
