---
name: neverd-ir-reference
description: >
  Maintain NeverD's built-in IR reference: the local, model-free database in
  resources/ir that explains what each LowIR and MedIR operation does in the
  11 interface languages, with machine-computed worked examples, and its front
  ends (`neverd ir`, the C API `neverd_ir_help_json`, the worker `ir_help`
  operation, the workbench's Explain operation action, IR reference window and
  the instruction inspector's explanation pane). Use when adding or fixing an
  operation entry, example, translation or language; when a new opcode is added
  to include/neverd/ir/NdOps.h; when `neverd ir` answers `no_entry`, a wrong
  explanation or the wrong language; when `scripts/ir_help.py check` or `run`
  fails; or when changing the reply, the way a table line is read, or the
  workbench panes.
---

# NeverD IR reference

The reference answers "what does this LowIR or MedIR operation do?" from data
written ahead of time: a summary, the operation as a formula, what each input
and the output are, notes on the details that trip readers up, and worked
examples, every text in all 11 interface languages. A lookup reads an embedded
table. It calls no model, opens no file and needs no loaded binary. One engine
function answers every front end, so a fix to the data or to the engine reaches
the CLI, the C API, the worker and the workbench together.
[The guide](../../../docs/ir-reference.md) describes it for users; this skill is
how to change it without breaking what keeps it honest. It is the companion of
the [instruction reference](../neverd-instruction-reference/SKILL.md), which
explains the assembly, and shares its language list and its fallback rules.

## Working rules

1. **Data, not code, never a model.** An entry exists in every language before
   it ships. Do not add a path that composes, translates or looks up text at run
   time.
2. **Never type an `after`.** `ir_help.py run --write` records it from a run of
   the evaluator, and the engine's executor must agree with it (see Verify). An
   example the evaluator cannot run has no result; do not write one by hand.
3. **Every opcode has an entry.** `check` compares the entries with
   `include/neverd/ir/NdOps.h`, plus `PHI` for MedIR. A new `NdOp` without an
   entry fails the check, which is the point: write the entry in the same
   change.
4. **Fix at the owning layer.** A wrong explanation is fixed in
   `resources/ir/ops.json` (or the shared text in `common.json`). A way a table
   writes an operation that the lookup does not read is fixed in `firstWord` or
   the lookup in `IRHelp.cpp`, never in the CLI or the workbench. A workbench
   line the pane cannot parse is fixed in `IRHelpText.cpp` (`parseIRLine`).
5. **Look up what the table prints.** The workbench hands the engine the first
   word of a table cell or window line. Check `neverd ir "<cell text>"` with
   the spelling a window shows (`ATOMIC_ADD seq_cst`, `NdOp::LOAD`, `phi`), not
   only the key.
6. **The languages move together.** The engine's list
   (`lib/sdk/capi/InstructionHelpLanguages.def`, shared with the instruction
   reference) must equal the workbench's (`tools/neverd-gui/app/Languages.def`);
   `check` fails when they differ.
7. **A request issued from a `stateChanged` handler needs a guard.** The
   session emits `stateChanged` while any request goes in flight or finishes,
   so a pane that asks the worker from that signal loops forever and starves
   its own replies unless it remembers what it asked (`pending_`,
   `listRequested_`). Keep that guard when changing `IRHelpView` or
   `IRReferenceDialog`.

## Where things live

| Concern | Owner |
| --- | --- |
| Shared headings, the 14 categories, operand vocabulary, shared notes, the four topics (`lowir`, `medir`, `operands`, `ordering`) | `resources/ir/common.json` |
| One entry per operation (81: every `ND_OP_LIST` opcode and `PHI`) | `resources/ir/ops.json`, embedded by the list `NEVERD_IR_HELP_DOCUMENTS` in [lib/sdk/CMakeLists.txt](../../../lib/sdk/CMakeLists.txt) |
| Lookup, list, the first-word reading, the reply | [IRHelp.cpp](../../../lib/sdk/capi/IRHelp.cpp): `firstWord`, `lookup`, `list`; the language mapping is the instruction reference's `canonicalLanguage` |
| C API | [NeverDCAPIIRHelp.h](../../../include/neverd/sdk/NeverDCAPIIRHelp.h), [NeverDCAPIIRHelp.cpp](../../../lib/sdk/capi/NeverDCAPIIRHelp.cpp) |
| CLI | [NeverDCmdIr.cpp](../../../tools/neverd/cmd/NeverDCmdIr.cpp) |
| Worker operation | `ir_help` and the capability `ir_help` in [tools/neverd-worker](../../../tools/neverd-worker/PROTOCOL.md); the workbench side lists it as readable in `QueryService.cpp` |
| Workbench | `IRHelpText.*` (reply to text, `parseIRLine`), `IRHelpView.*` (the pane), `IRReferenceDialog.*` (the browsing window), the LowIR and MedIR pages of `InstructionInspectorDialog.*`, actions `ViewExplainOperation` and `HelpIRReference` in `Actions.def` and `Menus.def`, `explainOperation` in `MainWindow.cpp`, `CodeText::cursorLineText()` in [tools/neverd-gui/app](../../../tools/neverd-gui/app) |
| Validator and example evaluator | [scripts/ir_help.py](../../../scripts/ir_help.py), tested by [test_ir_help.py](../../../scripts/tests/test_ir_help.py) |
| Capability ledger | entry `analysis.ir-reference` in [docs/capabilities.json](../../../docs/capabilities.json), mirrored by the expected statuses and surfaces in [test_check_capabilities.py](../../../scripts/tests/test_check_capabilities.py) |
| Python SDK | the two `_declare` entries in [abi.py](../../../pluginsdk/python/neverd_plugin/abi.py); `session.raw` reaches them, there is no wrapper method yet |

## Add or fix an entry

1. Ask the engine first: `neverd ir <operation>`. An entry's key is the opcode
   as `NdOps.h` spells it (upper case), and a name that is no operation is a
   topic.
2. Write the entry: `group` (a key of `common.json` `groups`), `levels` (`low`,
   `med`; only `PHI` is MedIR alone), `summary`, `operation` (the formula; every
   input appears as `{name}` and `{out}` appears exactly when the operation has
   an output), `inputs` (each `name`, `text`, and `variadic` on the last of a
   variable list), `output`, `notes` (a key of the shared notes or a text in
   place), `see` (keys of other entries or topics) and `examples`. Copy the
   notation of the neighbouring entries of the group. Take the semantics from
   the operation's definition in the engine and, for a flag or an edge case,
   from how the lifters and the emulator treat it.
3. Give every text in all 11 languages. `check` rejects a text that is missing,
   that equals the English, that is not in its language's script, that loses a
   register, flag, number, mixed letter-digit word or capitalised word of the
   English, or that uses a placeholder the entry does not define. Write a batch
   of entries with a throwaway script around a helper that takes the 11 texts
   in the order of the language list and writes through `scripts/ir_help.py`'s
   `dumps`; keep the script out of the repository.
4. Give the entry examples whose result shows the operation's effect and its
   edge: wrap-around, sign, a NaN, a size that truncates. Write `op`, `before`
   and the optional `note` only. The row is `OPCODE out:size = in:size …`
   (a constant is `0x7:4`), memory is `[0x1000]:4`, and a floating-point value is
   a decimal number or raw `0x` bits.
5. `python3 scripts/ir_help.py format`, then
   `python3 scripts/ir_help.py run --entry <KEY> --write`, then
   `python3 scripts/ir_help.py check --final`. Read the recorded `after`
   against the operation's definition: a run proves the evaluator and the
   examples agree, and the engine test below proves the engine agrees with
   both, but only a reader can tell that the note describes the result.
6. When an entry or an example is added, refresh the counts in the guide's
   "What is documented" table from `ir_help.py stats`.

## Add a language or a topic

- A language is a workbench language first: add it to
  `tools/neverd-gui/app/Languages.def` and the locale matrix that
  `scripts/check_gui_i18n.py` enforces, then to `InstructionHelpLanguages.def`
  (its position sets the order of the keys in every text), then translate every
  text; `check --limit 100000` lists what is missing.
- A topic is an entry of `common.json` `topics`: a `title`, a `body` (a list of
  paragraphs), optional `items` (`term`, `text`) and `see`, every text in 11
  languages. Its key must not be an operation's name. The workbench opens
  `lowir` and `medir` (the windows' own notation) by name, so keep those two.

## Change the reply or a front end

The reply has `schema_version` 1. A change of its shape touches the engine, the
C API header comments, `PROTOCOL.md`, the CLI's text output, the workbench's
`IRHelpText.cpp` and the tests of each; keep old fields unless every reader
changes in the same commit. A new workbench string needs its translation in each
of the 11 `tools/neverd-gui/i18n/neverd_*.ts` files, checked by
`python3 scripts/check_gui_i18n.py --check-sources`; the QtTest executables that
read translated strings (`neverd-gui-ir-help-tests`, `neverd-gui-language-tests`)
embed the catalogs with `qt_add_resources(... PREFIX /i18n ...)`, and a new one
that needs them must do the same.

A new or re-typed exported function (`NEVERD_API`) is also declared in three
other places, or the repository checks fail and CI builds nothing after it:
`_declare` in `pluginsdk/python/neverd_plugin/abi.py` (the C types spelled as
the header spells them), the ledger entry's surfaces, and the expected statuses
and surfaces in `scripts/tests/test_check_capabilities.py`.

## Verify

```bash
python3 scripts/ir_help.py check --final
python3 scripts/ir_help.py run
python3 -m unittest scripts.tests.test_ir_help -v
python3 scripts/build.py <build-dir> --target NeverDIRHelpTests NeverDIRReferenceExampleTests neverd neverd-worker neverd-worker-test-server --parallel 4
ctest --test-dir <build-dir> -R "IRHelp|IRReference" --output-on-failure
python3 scripts/check_capabilities.py
python3 -m unittest scripts.tests.test_check_capabilities
PYTHONPATH=pluginsdk/python python3 scripts/check_python_plugin_sdk.py
PYTHONPATH=pluginsdk/python python3 -m unittest discover -s pluginsdk/python/tests
git diff --check
```

`ctest -R "IRHelp|IRReference"` runs the engine, C API and CLI tests, the
validator's data test, the worker test and, where the workbench is built, its
IR tests. For the workbench also build `neverd-gui`, `neverd-gui-ir-help-tests`
and `neverd-gui-language-tests` and run `check_gui_i18n.py --check-sources`.
`check` and `run` need nothing installed beyond Python.

`NeverDIRReferenceExampleTests` submits all non-branch examples to the
engine's own executor (`NdOpEmulator`). Run it with `--gtest_output=xml:ir-examples.xml`
to read the profile, row outcomes and separate counts. A disagreement means either the
evaluator in `ir_help.py` or the data is wrong, or the engine is: decide which
from the operation's definition, never by adjusting the expected value to pass.
An unexpected refusal fails the test; list an operation there only with a
reason that holds for every example of it. A listed operation that starts
running must leave the list.

## References

- [state.md](references/state.md): what has landed, the known defects and the
  open work. Update it when an item closes or a new gap is proven.

## Before saying done

- `check --final`, `run`, the unit tests and the ctest filter above pass.
- The lookup was tried through the CLI with the spelling a window prints, in at
  least two languages, one of them not written in Latin letters.
- The guide, the ledger entry and `state.md` match the new counts and limits.
- Nothing from `/tmp`, no throwaway script and no generated output was added.
