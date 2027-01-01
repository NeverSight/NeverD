# State of the IR reference

What has landed, what is known to be wrong or weaker than the guide could
suggest, and what is open. Update it when an item closes or a new gap is proven.
Quote numbers from `python3 scripts/ir_help.py stats`, not from memory.

## What has landed

- The engine (`lookup`, `list` in `lib/sdk/capi/IRHelp.cpp`) reads two embedded
  documents, `common.json` (175 KB) and `ops.json` (320 KB). Every front end asks
  it: the C API (`neverd_ir_help_json`, `neverd_ir_help_list_json`), `neverd ir`,
  the worker operation `ir_help`, and the workbench: **Explain operation…** on a
  line of a LowIR or MedIR window (context menu, and View → Intermediate
  representations), the explanation pane under the tables of the instruction
  inspector's LowIR and MedIR pages, and **Help → IR reference…**, a window that
  browses everything. All follow the interface language, and changing it asks
  again for the same entry.
- 81 operations (every `ND_OP_LIST` opcode of `NdOps.h` plus MedIR's `PHI`), 4
  topics (`lowir`, `medir`, `operands`, `ordering`), 11 languages, 154 worked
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
  | Floating-point arithmetic | 16 | 40 |
  | Floating-point comparison | 5 | 14 |
  | Floating-point conversion | 6 | 13 |
  | Control flow | 6 | 4 |
  | Special | 4 | 0 |

- `scripts/ir_help.py` validates (`check`), evaluates and records examples
  (`run`), counts (`stats`) and normalizes layout (`format`). Tests, by ctest
  name: `NeverDIRReferenceData` (validator, evaluator, shipped data),
  `NeverDIRHelpTests` (engine, C API, CLI), `NeverDIRReferenceExampleTests`
  (every row accounted for in strict x64 mode), `NeverDWorkerIRHelp` (the
  worker operation) and `NeverDGuiIRHelp` (the text, the line parser, the pane
  and the window, against the real worker in every interface language).
- The 14 workbench strings are translated in all 11 catalogs, and
  `LanguageSwitchTests` checks four of them in every locale.

## Known defects

1. **The translations were written with a language model and checked by machine
   only.** `check` proves presence, script, preserved literals and placeholders.
   It cannot tell a wrong term or an inexact sentence, and no native speaker has
   read them.
2. **The strict x64 executor confirms 126 of 154 examples.**
   `NeverDIRReferenceExampleTests` skips four branches that need a program
   counter. It submits the other 150 to `NdOpEmulator`. Of these, 19 lack a
   strict handler and five (`FLOAT_FLOAT2FLOAT`, `FLOAT_ROUNDEVEN`) reach a
   conversion handler that excludes x86 targets. The latter five match in
   a separate strict AArch64 test. Do not add them to the x64 count.
3. **A LowIR window line explains the operation, not its operands.** The window
   prints `OPCODE -> (space:offset:size)…` numbers, so `parseIRLine` cannot name
   registers or constants and the formula stays generic there. The inspector's
   LowIR rows and the MedIR window do give operands. The `operands` topic now
   teaches the reader to decode the tuples by hand (space 0 register, 1
   temporary, 2 constant), which is a remedy for the reader, not for the pane.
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

## Audit of the data

### Scalar contracts and execution accounting (#3326)

The strict x64 test compared 123 of the original 151 examples, including all
six `FLOAT_EQUAL` and `FLOAT_NOTEQUAL` rows despite their stale refusal entries.
The three new examples expose double rounding in binary32 FMA and signed and
unsigned integer conversions. Use the [scalar example contracts](../../../../docs/ir-reference.md#scalar-example-contracts)
and the test's XML properties to reproduce the counts above. Independent
LLVM 22 runs at `-O0` and `-O2` matched all 67 floating-point examples (result
bits or NaN class). The branch PC checks below were repeated separately.

### Earlier audit (151 examples)

`resources/ir/` was read against the engine, not against itself. What was
checked, so that the next audit can repeat it:

- **Coverage.** The 81 entries are `ND_OP_LIST` plus `PHI`. Real LowIR and
  MedIR dumps (CLI and worker; x86-64 and AArch64; `-O0` and `-O2`) use 69
  distinct operations each, none outside the reference, and the operand counts
  and sizes match each entry's inputs and output. Ten operations appear in no
  dump: `INT_NEGATE`, `INSERT`, `EXTRACT`, `CAST`, `FLOAT_MIN`, `FLOAT_MAX`,
  `FLOAT_NOTEQUAL`, `FLOAT_LESSEQUAL`, `FLOAT_ISNAN` and `FLOAT_TRUNC`. Probes
  assembled for ARM and AArch64 showed `FLOAT_MIN`, `FLOAT_MAX` and
  `FLOAT_TRUNC`; the rest were checked in the lifters' source.
- **Meaning.** Each entry was read against the executor
  (`lib/ir/low/NdOpEmulatorExec.cpp`), the LLVM float emitter
  (`lib/backend/llvm/emit/MedLLVMFloatEmitter.cpp`), the C writers
  (`lib/backend/c/HighC`) and the lifters it names.
- **Which instruction becomes which operation** was checked by lifting probes:
  small objects for x86-64, ARMv8 AArch32 and AArch64 (`clang -target … -c`),
  dumped with `neverd lift --dump-low`.
- **What each place shows** was checked by running it: the CLI dump, the
  worker's `decompile` with `representation` `low` and `med` (the text of the
  windows) and `instruction_ir` (the inspector). Only the inspector prints an
  operation's intrinsic name, memory ordering and `fs`/`gs` tag.

What the audit corrected: the carry flag is the borrow of a subtraction on x86
only (ARM and AArch64 keep its inverse); `NOP` stands for prefetches on ARM and
AArch64 only (x86 prefetches are `INTRINSIC`) and for unlifted instructions
only in the ARM and AArch64 lifters; `SELECT` takes a condition of up to 8
bytes, though lifters give one; the segment tag applies to `ATOMIC_ADD`,
`ATOMIC_CMPXCHG` and `INTRINSIC` as well; ARM's `VMIN`, `VMAX`, `VMINNM`,
`VMAXNM`, `VRINT*` and `VCVT{P,M,A,N}` use the operations the notes named only
for AArch64; `INT_NEGATE`, `INSERT` and `EXTRACT` are emitted by no lifter and
`EXTRACT` shares `INSERT`'s limit to the low 64 bits. Three gaps were filled:
the notation of the LowIR window, the flag versions and the `; prologue save`
and `; return address` notes of the MedIR window, and the LowIR window in the
`lowir` topic.

The follow-up audited all 39 examples outside the in-tree executor test.
The 35 floating-point examples matched equivalent LLVM 22 operations at
`-O0` and `-O2`, comparing exact result bits for numbers and zero signs,
and checking the NaN class for NaN results. The four control-flow examples
matched the program counter after the equivalent `b`, `cbnz` and `br`
instructions in Unicorn 2.1.4. The oracle programs ran from an ignored build
directory.

Two more probes passed a quiet or signaling NaN and a number into LLVM
`minnum` and `maxnum` on arm64 macOS. Both returned the number with the
quiet NaN and a quieted NaN with the signaling NaN. The `FLOAT_MINNUM` and
`FLOAT_MAXNUM` summaries now describe the distinction in all 11 languages
and allow for backend behavior on signaling inputs.
[LLVM floating-point min/max intrinsics](https://llvm.org/docs/LangRef.html#floating-point-min-max-intrinsics-comparison)

The final Release build passed all 16 IR reference CTest cases and all
48 Python unit tests. The float, branch and NaN receipts are
`ir-oracle.log` and `ir-nan-oracle.log` under the local
`build-gui-lowir-dev/isaaudit/resume12.mPDSUO/` directory.

Native-speaker review and the operation mappings of the MIPS, PowerPC and
RISC-V lifters are open. Those lifters were read for the claims that concern
all architectures, including `NOP` and the operations they do not emit.

## Open work

- Where a note says which instruction becomes an operation, add the MIPS,
  PowerPC and RISC-V mappings; today it names x86, x87, ARM and AArch64
  instructions only.
- Extend coverage for the ten operations declined by this profile, respecting
  the target's floating-point environment. Check the four branch results with
  an executor that observes the program counter.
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
