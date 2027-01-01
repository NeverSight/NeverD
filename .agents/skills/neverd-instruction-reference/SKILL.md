---
name: neverd-instruction-reference
description: >
  Maintain NeverD's built-in instruction reference: the local, model-free
  database in resources/isa that explains what a machine instruction does in
  the 11 interface languages, with machine-verified worked examples, and its
  front ends (`neverd isa`, the C API `neverd_instruction_help_json`, the
  worker `instruction_help` operation, the workbench instruction inspector's
  Explanation page). Use when adding or fixing an instruction entry, example,
  translation or language; when `neverd isa` answers `no_entry`, a wrong
  explanation or the wrong language; when `scripts/isa_help.py check` or `run`
  fails; or when changing the reply, the mnemonic spellings the engine reads,
  or the inspector.
---

# NeverD instruction reference

The reference answers "what does this instruction do?" from data written ahead
of time: a summary, the operation, the assembler forms, the flags, tips and
worked examples, every text in all 11 interface languages. A lookup reads an
embedded table. It calls no model, opens no file and needs no loaded binary.
One engine function answers every front end, so a fix to the data or to the
engine reaches the CLI, the C API, the worker and the workbench together.
[The guide](../../../docs/instruction-reference.md) describes it for users;
this skill is how to change it without breaking what keeps it honest.

## Working rules

1. **Data, not code, never a model.** An entry exists in every language before
   it ships. Do not add a path that composes, translates or looks up text at
   run time.
2. **Never type an `after`.** `isa_help.py run --write` records it from a run.
   An example without a `report` shows no state; a result its note states was
   worked out by hand, and the note says so in every language.
3. **No entry beats a guessed one.** An instruction without an entry answers
   `no_entry`. Do not alias a mnemonic to a look-alike, and do not copy a
   neighbour's text for an instruction whose behavior you have not checked
   against the architecture manual.
4. **Fix at the owning layer.** A wrong explanation is fixed in
   `resources/isa/<family>.json`. A spelling the listing prints and the engine
   does not read is fixed in the family's reading rules in `InstructionHelp.cpp`
   (or by an alias entry), never in the CLI or the inspector.
5. **Look up what the listing prints.** The workbench hands Capstone's mnemonic
   text to the engine. Check `neverd isa --arch=<arch> <text>` with the
   spelling a listing shows (`jz`, `retn`, `b.eq`, `ldaddalb`, `rep movsb`),
   not only the entry key.
6. **The languages move together.** The engine's list
   (`lib/sdk/capi/InstructionHelpLanguages.def`) must equal the workbench's
   (`tools/neverd-gui/app/Languages.def`); `check` fails when they differ.

## Where things live

| Concern | Owner |
| --- | --- |
| Shared headings, the 25 categories, notes on mnemonic spellings | `resources/isa/common.json` |
| One family's entries (`x86`, `arm64`, `arm`, `mips`, `riscv`, `ppc`, `evm`, `sbf`, `jvm`, `dex`, `python`, `lua`, `luajit`, `luau`, `luastack`, `wasm`, `cil`, `avr`, `m68k`, `sparc`, `xtensa`, `spu`) | `resources/isa/<family>.json`, embedded by the list `NEVERD_ISA_HELP_DOCUMENTS` in [lib/sdk/CMakeLists.txt](../../../lib/sdk/CMakeLists.txt) |
| Architecture to family, mnemonic spellings, language fallback, the reply | [InstructionHelp.cpp](../../../lib/sdk/capi/InstructionHelp.cpp): `familyOf`, `canonicalLanguage`, the `*Candidates` functions, `lookup`, `list` |
| C API | [NeverDCAPIInstructionHelp.h](../../../include/neverd/sdk/NeverDCAPIInstructionHelp.h), [NeverDCAPIInstructionHelp.cpp](../../../lib/sdk/capi/NeverDCAPIInstructionHelp.cpp) |
| CLI | [NeverDCmdIsa.cpp](../../../tools/neverd/cmd/NeverDCmdIsa.cpp) |
| Worker operation | `instruction_help` in [tools/neverd-worker](../../../tools/neverd-worker/PROTOCOL.md); the workbench side routes it in `QueryService.cpp` |
| Workbench | the Explanation page of `InstructionInspectorDialog.*` (which also shows the instruction's LowIR and MedIR) and `InstructionHelpText.*` (reply to text) in [tools/neverd-gui/app](../../../tools/neverd-gui/app); actions `ViewInstructionIR` ("Inspect instruction…", Shift+V, the context menu) and `HelpInstruction` ("Explain instruction…", Help menu, opens the Explanation page) in `Actions.def` and `Menus.def`; `currentInstruction()` of the listing, graph and disassembly views |
| Validator and example runners | [scripts/isa_help.py](../../../scripts/isa_help.py), tested by [test_isa_help.py](../../../scripts/tests/test_isa_help.py) |
| Capability ledger | entry `analysis.instruction-reference` in [docs/capabilities.json](../../../docs/capabilities.json), mirrored by the expected statuses and surfaces in [test_check_capabilities.py](../../../scripts/tests/test_check_capabilities.py) |
| Python SDK | the two `_declare` entries in [abi.py](../../../pluginsdk/python/neverd_plugin/abi.py); `session.raw` reaches them, there is no wrapper method yet |

## Add or fix an entry

1. Ask the engine first: `neverd isa --arch=<arch> <mnemonic>`. A spelling that
   only adds a condition, an ordering, a size, a `.w`/`.n` qualifier or a
   vector prefix is read by the family's `*Candidates` rules and explained in
   the reply's `notes`. A prefix word such as `rep` or `lock` is an entry with
   `"kind": "prefix"`. Add an entry only for an instruction the engine cannot
   reach, and an alias (`{"alias": "<entry>"}`) for another spelling of one.
   Keys are lower-case letters, digits, `_` and `.`.
2. Write the entry: `group` (a key of `common.json` `groups`), `summary`,
   `operation`, `forms`, `flags` (`writes`, `reads`, `undefined`), `tips`,
   `see` (entries of the same family) and `examples`. Copy the notation from
   neighbouring entries of the family. Take the semantics from the
   architecture manual, and state a flag the manual leaves undefined as
   undefined instead of showing a value. On PowerPC the `group` also selects
   the note that explains a trailing dot: CR1 for `float` (decimal
   floating point included), CR6 for `simd` (vector compares), CR0 for any
   other group. An instruction whose dot records elsewhere or differently
   (`vstribl.`, `vcmpbfp.`, `tlbsx.`) lists its dotted spellings as alias
   rows, which an exact spelling needs no note for; `check` enforces it for
   entries whose `flags.writes` name another CR field than the group's note.
3. Give every text in all 11 languages. `check` rejects a text that is missing,
   that equals the English, that is not in its language's script, that loses a
   register, flag, number, mixed letter-digit word or capitalised word of the
   English (except AND, OR, NOT, XOR, NAND, NOR, MOD, NOP, CPU, ID), or that
   uses a placeholder other than `{n}`, `{target}`, `{mnemonic}`, `{family}`,
   `{architecture}`. Write a batch of entries with a throwaway script around a
   helper that takes the 11 texts in the order of the language list and
   writes through `scripts/isa_help.py`'s `dumps`; keep the script out of the
   repository.
4. Give the entry an example whose result shows the instruction's effect: the
   operands that make it visible (carry, overflow, sign, zero) and, for an
   instruction that sets flags, a second example for the edge. Write `asm`,
   `before` and `report` only; the state conventions are in
   [examples.md](references/examples.md).
5. `python3 scripts/isa_help.py format`, then
   `python3 scripts/isa_help.py run --family <family> --entry <key> --write`,
   then `python3 scripts/isa_help.py check --final`. Read the recorded `after`
   against the manual: a run proves the emulator agrees with the example, not
   that the note describes it.
6. When an entry or an example is added, refresh the counts in the guide's
   "What is documented" table from `isa_help.py stats`. Leave the "Coverage of
   real code" table alone: it is a measurement, and `check` does not keep it
   true.

## Add a language or a family

- A language is a workbench language first. Add it to
  `tools/neverd-gui/app/Languages.def` and the locale matrix that
  `scripts/check_gui_i18n.py` enforces, then to `InstructionHelpLanguages.def`
  (its position sets the order of the keys in every text). Extend
  `canonicalLanguage` if the locale code needs a mapping, and translate every
  text: `check --limit 100000` lists what is missing. Extend the guide's
  language list and the tests that name the languages.
- A family needs a `Family` value, rows in `familyOf` and the family table, a
  `*Candidates` function, the embedded array in `InstructionHelp.cpp`, an entry
  in `NEVERD_ISA_HELP_DOCUMENTS`, a name in `FAMILIES` of `isa_help.py` and a
  runner there (without one the `report` of an example can never be recorded),
  and the guide's tables. Add it to the ledger's `targets`.

## Change the reply or a front end

The reply has `schema_version` 1. A change of its shape touches the engine, the
C API header comments, `PROTOCOL.md`, the CLI's text output, the inspector's
`InstructionHelpText.cpp` and the tests of each; keep old fields unless every
reader changes in the same commit. A new workbench string needs its translation
in each of the 11 `tools/neverd-gui/i18n/neverd_*.ts` files, checked by
`python3 scripts/check_gui_i18n.py --check-sources`.

A new or re-typed exported function (`NEVERD_API`) is also declared in three
other places, or the repository checks fail and CI builds nothing after it:
`_declare` in `pluginsdk/python/neverd_plugin/abi.py` (the C types spelled as
the header spells them), the ledger entry's surfaces, and the expected
statuses and surfaces in `scripts/tests/test_check_capabilities.py`.

## Verify

```bash
python3 scripts/isa_help.py check --final
python3 -m unittest scripts.tests.test_isa_help -v
python3 scripts/build.py <build-dir> --target NeverDInstructionHelpTests neverd neverd-worker --parallel 4
ctest --test-dir <build-dir> -R "InstructionHelp|InstructionReference" --output-on-failure
python3 scripts/check_capabilities.py
python3 -m unittest scripts.tests.test_check_capabilities
PYTHONPATH=pluginsdk/python python3 scripts/check_python_plugin_sdk.py
PYTHONPATH=pluginsdk/python python3 -m unittest discover -s pluginsdk/python/tests
git diff --check
```

For the workbench also build `neverd-gui` and `neverd-gui-instruction-help-tests`
and run `check_gui_i18n.py --check-sources`. `check` needs nothing installed.
`run` needs `pip install keystone-engine unicorn`, and for AArch64, ARM, MIPS,
RISC-V and PowerPC an LLVM `llvm-mc` (on `PATH`, in a Homebrew or distribution
LLVM, or in NeverD's LLVM cache). The EVM, SBF, bytecode and CPU evaluators need no tool.
After any change to a runner, run all of `run` without `--write`: it must end
with `0 failed`.

## References

- [examples.md](references/examples.md): how the state of an example is
  written and run for each family, and the oracles' limits.
- [state.md](references/state.md): what has landed, the known defects and the
  open work. Update it when an item closes or a new gap is proven.

## Before saying done

- `check --final`, the unit tests and the ctest filter above pass; every
  example the change touches was run, not only checked.
- The lookup was tried through the CLI with the spelling a listing prints, in
  at least two languages, one of them not written in Latin letters.
- The guide, the ledger entry and `state.md` match the new counts and limits.
- Nothing from `/tmp`, no corpus and no generated output was added.
