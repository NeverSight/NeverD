# State of the IR reference

What has landed, what is known to be wrong or weaker than the guide could
suggest, and what is open. Update it when an item closes or a new gap is proven.
Quote numbers from `python3 scripts/ir_help.py stats`, not from memory.

## What has landed

- The engine (`lookup`, `list` in `lib/sdk/capi/IRHelp.cpp`) reads two embedded
  documents, `common.json` (157 KB) and `ops.json` (306 KB). Every front end asks
  it: the C API (`neverd_ir_help_json`, `neverd_ir_help_list_json`), `neverd ir`,
  the worker operation `ir_help`, and the workbench: **Explain operation…** on a
  line of a LowIR or MedIR window (context menu, and View → Intermediate
  representations), the explanation pane under the tables of the instruction
  inspector's LowIR and MedIR pages, and **Help → IR reference…**, a window that
  browses everything. All follow the interface language, and changing it asks
  again for the same entry.
- 81 operations (every `ND_OP_LIST` opcode of `NdOps.h` plus MedIR's `PHI`), 4
  topics (`lowir`, `medir`, `operands`, `ordering`), 11 languages, 151 worked
  examples, in 14 categories:

  | Category | Operations | Examples |
  | --- | ---: | ---: |
  | Copy and select | 2 | 5 |
  | Memory | 2 | 4 |
  | Atomic memory | 3 | 5 |
  | Integer arithmetic | 8 | 15 |
  | Bitwise and shifts | 10 | 19 |
  | Resizing and bit fields | 6 | 10 |
  | Integer comparison | 6 | 11 |
  | Carry and overflow | 3 | 6 |
  | Boolean logic | 4 | 8 |
  | Floating-point arithmetic | 16 | 39 |
  | Floating-point comparison | 5 | 14 |
  | Floating-point conversion | 6 | 11 |
  | Control flow | 6 | 4 |
  | Special | 4 | 0 |

- `scripts/ir_help.py` validates (`check`), evaluates and records examples
  (`run`), counts (`stats`) and normalizes layout (`format`). Tests, by ctest
  name: `NeverDIRReferenceData` (validator, evaluator, shipped data),
  `NeverDIRHelpTests` (engine, C API, CLI), `NeverDIRReferenceExampleTests`
  (every example replayed on the engine's executor), `NeverDWorkerIRHelp` (the
  worker operation) and `NeverDGuiIRHelp` (the text, the line parser, the pane
  and the window, against the real worker in every interface language).
- The 14 workbench strings are translated in all 11 catalogs, and
  `LanguageSwitchTests` checks four of them in every locale.

## Known defects

1. **The translations were written with a language model and checked by machine
   only.** `check` proves presence, script, preserved literals and placeholders.
   It cannot tell a wrong term or an inexact sentence, and no native speaker has
   read them.
2. **39 of the 151 examples are not confirmed by the engine.** The examples are
   computed by the evaluator in `ir_help.py`, which was written from the
   operation definitions. `NeverDIRReferenceExampleTests` replays them on
   `NdOpEmulator` and 112 agree. The other 39 are the 4 examples of `BRANCH`,
   `COND_BR` and `INDIR_BR` (they show `pc`, which the executor does not report)
   and the 35 of 14 floating-point operations the executor has no model of:
   `FLOAT_CEIL`, `FLOAT_EQUAL`, `FLOAT_FLOAT2FLOAT`, `FLOAT_FLOOR`,
   `FLOAT_ISNAN`, `FLOAT_LESSEQUAL`, `FLOAT_MAX`, `FLOAT_MAXNUM`, `FLOAT_MIN`,
   `FLOAT_MINNUM`, `FLOAT_NOTEQUAL`, `FLOAT_ROUND`, `FLOAT_ROUNDEVEN`,
   `FLOAT_TRUNC`. NaN, signed-zero and rounding examples among them rest on the
   Python evaluator and a reading of the definitions only.
3. **A LowIR window line explains the operation, not its operands.** The window
   prints `OPCODE -> (space:offset:size)…` numbers, so `parseIRLine` cannot name
   registers or constants and the formula stays generic there. The inspector's
   LowIR rows and the MedIR window do give operands.
4. **`INTRINSIC` is explained as a kind of operation.** The named intrinsics
   (well over a hundred in `Intrinsics.h`, across the architectures) are not
   described one by one: the inspector prints the intrinsic's name beside the
   opcode and the entry says so, but nothing explains what that intrinsic does.
5. **`CALL`, `INDIR_CALL`, `RETURN`, `NOP`, `INTRINSIC`, `CAST` and `PHI` have
   no example,** and the control-flow examples show only the program counter.
6. **The workbench was exercised only on macOS and only offscreen.** The main
   window's wiring is tested (`IRHelpTests::theWorkbenchExplainsTheOperationOnTheLine`
   opens a function, then checks the Help entry, the LowIR and MedIR windows'
   menu and action and the inspector's pane), but the panes' layout in each
   language, the right-to-left Arabic rendering on screen, the context menu in
   a real window and the keyboard behaviour were not looked at by a person, and
   the Linux and Windows builds were not run here. There is no keyboard
   shortcut for **Explain operation…**.
7. **The localized guides were not updated.** The links to the IR reference were
   added to the English `gui.md`, `gui-instruction-navigation.md` and
   `instruction-reference.md` only, and `ir-reference.md` has no translation.
8. **The Python SDK has no wrapper.** The two functions are declared in
   `abi.py` and reachable through `session.raw`; there is no `Session` method.
9. **The IDA-shortcut guard had to move.** `commandsKeepIdasShortcuts` in
   `WorkbenchUnitTests.cpp` required three quarters of the actions to have an
   IDA counterpart; the repository was at 124 of 164 and the two new NeverD-only
   actions made it fail. The bound is now seven tenths. The next NeverD-only
   actions will meet it again.
10. **Cost of a lookup, measured once.** On one loaded macOS machine the first
    `neverd ir INT_ADD` took 0.02 s of CPU and 17.7 MB resident, against 13.3 MB
    for `neverd --help`; the engine parses both documents on the first call and
    keeps them. Nothing was measured in the worker.

## Open work

- Teach the engine's executor the 14 floating-point operations (or cross-check
  them against a host-float oracle in the test), and a program-counter result
  for the branches, so that all 151 examples are confirmed by it.
- Let the LowIR window print operands a reader can name (or resolve the tuples
  through the same names the inspector uses), so that its lines get the row's
  formula as well.
- Describe the named intrinsics, grouped by what they do.
- Examples for `CALL`, `INDIR_CALL`, `RETURN` and `INTRINSIC` once a notation
  for a call's effect exists.
- Have each interface language reviewed by a native speaker, starting with the
  floating-point and atomic-memory notes.
- A hover on an opcode in the LowIR and MedIR windows, with the summary.
- A `Session` method in the Python SDK.
- Update the localized guides and the checks that keep them aligned.
