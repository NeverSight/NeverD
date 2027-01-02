# IR reference

NeverD carries a local reference that explains what each operation of its
intermediate representations does: LowIR, which the lifters produce from machine
instructions, and MedIR, which the analysis builds from it. An entry has a
summary, the operation as a formula, what each input and the output are, the
details that trip readers up (wrap-around, sign, NaN, sizes), and worked
examples with the values before and after. Every text is written ahead of time
in the workbench's 11 interface languages (English, 简体中文, 繁體中文, 日本語,
한국어, Français, Deutsch, Español, Italiano, Русский, العربية). A lookup reads an
embedded table: it calls no model, opens no file, needs no network and needs no
loaded binary, because an operation means the same for every instruction set.

It is the companion of the [instruction reference](instruction-reference.md),
which explains the assembly; this one explains the IR that assembly is lifted
to. The same answer reaches every front end, because all of them ask the same
engine function:

| Where | How |
|-------|-----|
| Workbench | Right-click a line of a LowIR or MedIR window and choose **Explain operation…**; select a row on the LowIR or MedIR page of the instruction inspector (**Inspect instruction…**), which explains it below the table; or choose **IR reference…** in the **Help** menu to browse everything |
| CLI | `neverd ir [--lang=<code>] [--json] <operation or topic>...`, and `neverd ir --list` |
| C API | `neverd_ir_help_json`, `neverd_ir_help_list_json` |
| Worker | `ir_help` (see [the worker protocol](../tools/neverd-worker/PROTOCOL.md)) |

## Workbench

**In an IR window.** The LowIR and MedIR windows show one operation a line.
Right-click a line and choose **Explain operation…** (also in **View →
Intermediate representations**): the **IR reference** window opens on the
operation of that line. On a line that holds no operation (a header, a block
label, the successors) it opens on the topic that explains the window's own
notation, `lowir` or `medir`; from any other window it opens on `lowir`.

**In the instruction inspector.** Under the LowIR and MedIR tables, a pane
explains the operation of the selected row, and follows the selection. It also
writes the operation's formula for that row's own operands: for a row
`INT_ADD EAX = EAX, 0x7` it shows `out = a + b` and then `EAX = EAX + 0x7`.
LowIR rows also give the sizes in bytes the engine knows (`out=4, a=4, b=4`).
Each entry is asked of the worker once for a language, so reading down a table
takes the rest from what was kept.

**The IR reference window.** **Help → IR reference…** lists every operation by
category, then the topics, with a filter that reads the name, the category and
the summary. Choosing an entry explains it; the entries an explanation refers
to (its **See also** line) are links; **Copy** puts the explanation on the
clipboard as plain text. A modeless window like the instruction inspector,
reopened on the entry you ask for.

Changing the interface language asks again for the same entry. The code in an
explanation (formulas, operands, examples) stays left to right in the right to
left language (Arabic).

## CLI

```bash
# What INT_ADD does, in Simplified Chinese
neverd ir --lang=zh-CN INT_ADD

# The words after the opcode of a table cell are ignored
neverd ir "ATOMIC_ADD seq_cst"

# The notation itself: lowir, medir, operands, ordering
neverd ir --lang=ja lowir

# The reply the workbench and integrators read
neverd ir --json PHI

# Every documented operation, in teaching order, then the topics
neverd ir --lang=fr --list
```

`--lang` takes a code of the interface languages (`en`, `zh-CN`, `zh-TW`, `ja`,
`ko`, `fr`, `de`, `es`, `it`, `ru`, `ar`); without it the command reads
`LC_ALL`, `LC_MESSAGES` and `LANG`, so `LANG=ja_JP.UTF-8 neverd ir INT_ADD`
answers in Japanese. A language the reference lacks is English. The command
takes no binary. It exits with a non-zero status when the name has no entry, so
a script can tell.

## C API

```c
#include "neverd/sdk/NeverDCAPIIRHelp.h"

neverd_session_t session = neverd_session_create();
const char *reply = neverd_ir_help_json(session, "INT_ADD", "zh-CN");
/* ... parse reply ... */
neverd_free_string(reply);
neverd_session_destroy(session);
```

The reply is a JSON object with `schema_version` 1. `found` says whether the name
has an entry; when it does not, `reason` is `no_entry` or `data_error`, and
`message` says so in the language. A found reply carries the headings
(`labels`), the `kind` (`operation` or `topic`) and the `entry`:

- an operation: `opcode`, `group` and `group_name`, `levels` (`low` and `med`),
  `summary`, `operation` (the formula, with `{out}` and one `{name}` for each
  input), `inputs` (each `name`, `text` and, for the last of a variable list,
  `variadic`), `output` (absent when the operation writes nothing), `notes`,
  `examples` (each with `op`, the values `before` and `after`, and a `note`),
  `see` and `fallback`, which is true when a text had no translation and English
  stood in;
- a topic: `topic`, `title`, `paragraphs`, `items` (each `term` and `text`),
  `see` and `fallback`.

`neverd_ir_help_list_json` lists the operations (`opcode`, `group`,
`group_name`, `levels`, `summary`) and the topics.

## How a name is read

A table writes an operation with more than its name, so the engine reads the
first word: the case does not matter, a leading `NdOp::` is dropped, and what
follows is ignored (`ATOMIC_ADD seq_cst`, `LOAD gs`). A name that is not an
operation is looked up as a topic: `lowir`, `medir`, `operands` or `ordering`.

## What is documented

Every opcode the lifters can emit has an entry: `python3 scripts/ir_help.py
check` compares the entries with `include/neverd/ir/NdOps.h`, so an operation
added there without an entry fails the check. MedIR's `PHI`, a node of its SSA
form rather than an opcode, is documented too. `python3 scripts/ir_help.py
stats` prints what each category holds:

| Category | Operations | Examples |
|----------|-----------:|---------:|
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
| **Total** | **81** | **154** |

The four topics explain the notation: `lowir` and `medir` say what each level
is and how it is made; `operands` how an operand is written in the CLI dump, in
the LowIR window, in the inspector tables, in the MedIR window and in this
reference's examples; and `ordering` the memory orderings and the `fs`/`gs`
tags a row can carry, which only the instruction inspector shows next to the
opcode (the CLI dump and the IR windows leave them out). `medir` also decodes
what a MedIR window line adds: flag versions such as `ZF.9` and the
`; prologue save` and `; return address` notes.

## The data

The reference is data, not code. `resources/ir/common.json` holds the shared
headings, the categories, the operand vocabulary and notes that several entries
share, and the topics; `resources/ir/ops.json` holds one entry for each
operation. `cmake/NeverDEmbedBytes.cmake` embeds both into `libneverd`, so the
CLI, the worker and the C API cannot disagree.

An entry has a `summary` (a text in every language), an `operation` (the
formula, in which each input is written `{name}` and the output `{out}`), the
`inputs`, an `output`, the `levels` that hold the operation, `notes` (by key
into the shared notes, or in place), `see`-also keys and `examples`. An example
gives the operation as a LowIR row spells it, `OPCODE out:size = in:size …`,
and the values before and after:

```json
{
  "op": "INT_ADD eax:4 = ecx:4 edx:4",
  "before": [["ecx", "0xffffffff"], ["edx", "0x1"]],
  "after": [["eax", "0x0"]],
  "note": {"en": "The carry out of the top bit is dropped: the sum wraps to 0."}
}
```

The `after` of an example is never typed in: `scripts/ir_help.py run --write`
executes the example with a small reference evaluator of the operations
(`scripts/ir_help.py` carries it; it needs nothing but Python) and records what
it reached. `check` fails when a recorded state does not follow from the example,
so an edited example cannot keep a stale result, and the C++ test
`NeverDIRReferenceExampleTests` repeats the examples on the engine's executor and
requires the same answer wherever the executor models the operation (see
[Limits](#limits)). Memory is written
`[0x1000]:4`, little-endian, and `pc` is the address after the instruction;
floating-point values are decimal numbers or raw bits.

```bash
python3 scripts/ir_help.py check --final   # schema, languages, formulas, references, every NdOps.h opcode
python3 scripts/ir_help.py run             # compare without rewriting; skips are not passes
python3 scripts/ir_help.py run --write     # re-record the examples
python3 scripts/ir_help.py stats
python3 -m unittest scripts.tests.test_ir_help -v
```

`check --final` also rejects a missing result. Both `check` and `run` fail
if an example cannot be evaluated. To update only one operation, use
`run --entry FLOAT_FMA --write`. An unknown selection, a failed example or
an unsupported format in the selection leaves the file unchanged.

`check` also enforces what keeps a translation honest: the 11 languages are all
present, a text is not left in English, each language is in its own script, and
every literal of the English text (an opcode, a register, a number, a mixed
letter-digit word) reappears in each translation. Formulas must show every
input and `{out}` exactly when the operation has an output.

To add an operation, add its entry with all 11 texts, run `format`, `run
--write` and `check --final`. To add a language, add it to
`lib/sdk/capi/InstructionHelpLanguages.def` and the workbench's `Languages.def`
(the validator requires them to agree), then translate every text.

## Scalar example contracts

These are the rules the **example evaluator** checks, not a promise that
every target, optimizer or back end accepts all these shapes. Sizes are in
bytes, from 1 to 16. An integer is a bit pattern of its declared width.
Every named input needs a value in `before`, even if the operation overwrites
it. The observation for the following operations is the output alone. A flag
is one byte, either 0 or 1. Malformed widths and out-of-domain operands give
no result; they are not a zero, a simulated processor fault or a successful
comparison.

| Operation | Inputs, output and boundary behavior |
| --- | --- |
| `COPY` | Keep the low bytes on narrowing, zero-fill on widening. |
| `INT_ZEXT`, `INT_SEXT` | The output must be wider. Fill with zero or copies of the input sign bit, respectively. |
| `CONCAT`, `SUBBYTES` | Join high then low, with exactly the sum of their sizes. Slice from the low end at an unsigned byte offset; offset plus result size must fit. A slice can cross the join. |
| `INT_LEFT`, `INT_RIGHT`, `INT_ASHR` | Shift at the **left** width using the full unsigned count. At or past that width in bits, logical shifts give zero; arithmetic right shift gives copies of the sign bit. Only then truncate or zero-extend the bit pattern to the output. |
| `INT_CARRY`, `INT_SOVF`, `INT_SBOR` | Equal-width operands. Flag unsigned addition carry, signed addition overflow, or signed subtraction overflow, respectively. The last is not unsigned borrow. |
| `INT_DIV`, `INT_REM`, `INT_SDIV`, `INT_SREM` | Inputs and result have the same width. The first pair is unsigned. Signed division truncates toward zero and the remainder is dividend minus quotient times divisor. Refuse zero divisors and, for both signed operations, minimum signed value divided by −1. |
| `FLOAT_EQUAL`, `FLOAT_NOTEQUAL`, `FLOAT_LESS`, `FLOAT_LESSEQUAL`, `FLOAT_ISNAN` | Flag result. Compare equal-width floats; the two zeros compare equal. An unordered pair makes only `FLOAT_NOTEQUAL` true. The unary `FLOAT_ISNAN` recognizes either kind of NaN. |
| `FLOAT_FMA`, `FLOAT_INT2FLOAT`, `FLOAT_UINT2FLOAT` | FMA inputs and result have one format. Round the exact product plus addend once. The conversions round a signed or unsigned integer directly to the output format. |

**Floating-point profile.** The examples use IEEE binary16, binary32 or
binary64, nearest with ties to even, gradual underflow and signed zeros.
Decimal inputs are rounded to their declared format; hex inputs are raw bits.
Overflow rounds to infinity at the overflow threshold. Invalid FMA operations
such as zero times infinity produce NaN. Compare numeric result bits (including
the sign of zero) but only the NaN class for a recorded `nan`. This does not
validate NaN payloads, exception flags, dynamic rounding modes, flush-to-zero
settings, x87 formats or other operations' rounding algorithms.

For example, the product of binary32 `0x3fc00000` and `0x3f800001` is
exactly halfway between `0x3fc00001` and `0x3fc00002`. Adding −2⁻⁶⁰ makes
the lower neighbor nearer. Rounding the sum to binary64 first would erase
the addend and incorrectly choose the even upper neighbor.

**Different domains.** A refusal by the [strict LowIR executor](../lib/ir/low/NdOpEmulatorScalar.cpp)
is not a machine fault. The [symbolic evaluator](../lib/symbolic/expr/SymExprEval.cpp)
uses total bitvectors. The [AArch64 lifter](../lib/lift/AArch64/AArch64LiftShiftMulDiv.cpp)
guards the divisor to implement the architecture's result. Here are signed
quotients for 32- or 64-bit operands (`MIN` is the signed minimum; the x64
dividend is sign-extended into the register pair):

| Input | Example evaluator and strict `INT_SDIV` | Symbolic `SDiv` | AArch64 `SDIV` | x64 `IDIV` |
| --- | --- | --- | --- | --- |
| −7 / 3 | −2 | −2 | −2 | −2 |
| 7 / 0 | Refused | −1 | 0 | Divide error |
| −7 / 0 | Refused | 1 | 0 | Divide error |
| `MIN` / −1 | Refused | `MIN` | `MIN` | Divide error |

The symbolic signed remainder by zero is the dividend; for `MIN` and −1
it is zero. Neither result licenses replacing a faulting operation.

Likewise, [restricted scalar consumers](../include/neverd/ir/med/MedScalarShapes.h)
require a constant slice offset and a shift count no wider than the value.
Those restrictions are not a general rule for all SSA operations. For
example, a byte shifted by a 64-bit count can survive normal SSA conversion.
`0x81` shifted left by one and stored in two bytes gives `0x0002`, not
`0x0102`. An arithmetic right shift by one gives `0x00c0`, not `0x0040`
or `0xffc0`. A count of 256 is out of range, not a shift by zero.

The [MedIR folder](../lib/ir/med/pass/MedPropagation.cpp) and
[constant branch evaluation](../lib/backend/llvm/resolve/MedLLVMAddrResolve.cpp)
share [one rule](../lib/ir/med/pass/MedConstantPropagation.cpp) for scalar
shifts. It reads each operand at its own width and leaves operands wider
than 64 bits to a wider evaluator. Bit 63 is not the sign of a 128-bit
literal. [LLVM emission](../lib/backend/llvm/emit/MedLLVMOpEmitter.cpp)
checks a wide dynamic count before narrowing it to LLVM's shift type.

[`NeverDMedLLVMShiftTests`](../unittests/lift/core/MedLLVMShiftTests.cpp)
starts with synthetic LowIR, checks constant folds separately from dynamic
SSA values, and compiles both HighC and LLVMC with Clang. The C test uses
an x64 ELF calling convention for the model and executes the generated C
on the host. Each route checks all byte values at 22 counts with undefined
behavior checks at `-O0` and `-O2`. This checks projections of those
operations, not the lifting of any particular machine instruction.

### Checking a MedIR byte projection

For `SUBBYTES(CONCAT(high, low), offset)`, offset zero names the least
significant byte of `low`. If both parts are four bytes, reading four bytes
at offset two needs two bytes from **each** part. A copy of the join must
still read its original SSA definition after a later write.

[`NeverDMedProjectionTests`](../unittests/lift/core/MedProjectionTests.cpp)
checks more than the shape of the simplified expression. It snapshots a
synthetic block before and after MedIR propagation and also checks the
return from ordinary LowIR conversion. Each SSA definition gets a fresh
bitvector, so the symbolic expression builder cannot simplify the join and
the slice together before they are compared. The reference indexes bytes
individually. The byte cases replay all 65,536 input pairs at each offset;
the wider cases use the built-in solver over both 64-bit input words.

Only a feasible entry and no counterexample in **either** direction count
as equality. For example, replacing `1` by partial integer `x / x` loses the
input zero even though both give one wherever the division is defined.
A visible fault is an observation. An unsupported body, timeout or unknown
answer does not establish equality. This is a test of straight-line scalar
operations, not a check run during decompilation or a proof about memory,
calls, arbitrary control flow or the original instruction stream.

## Reading the test results

The reference evaluator runs **154** examples. The engine test uses a
different executor (`NdOpEmulator`, strict x64, default floating-point
environment). It accounts for every row, including those it cannot check:

| Outcome | Examples | What the test observed |
| --- | ---: | --- |
| Compared | 126 | All recorded results matched, including the six `FLOAT_EQUAL` and `FLOAT_NOTEQUAL` rows. |
| Declined | 24 | The engine refused 19 rows without a strict handler and 5 in the conversion handler that excludes x86 targets. |
| Skipped | 4 | The linear executor does not report the program counter needed by `BRANCH`, `COND_BR` and `INDIR_BR`. |
| Failed | 0 | A disagreement, unexpected refusal or stale expectation fails the test. |

Run `NeverDIRReferenceExampleTests --gtest_output=xml:ir-examples.xml` to
see the profile, counts and an `example_<opcode>_<index>` property for each
row. It gives the outcome, a reason when not compared, and the operation
with its widths. `examples_run` counts executions, not matches; use
`examples_compared` for matches.

The five `FLOAT_FLOAT2FLOAT` and `FLOAT_ROUNDEVEN` rows refused on x64
match in a separate strict AArch64 test. A separate audit checked all 67
floating-point rows with equivalent LLVM operations at `-O0` and `-O2`,
and the four branch results with single AArch64 instructions in Unicorn.
None of these changes the x64 counts.

## Limits

- The reference explains operations; it reads no program. It shows what
  `INT_SDIV` does, not whether this `INT_SDIV` faults. It explains the
  operation of a row, and the formula for the row's operands only where the
  source spells them: MedIR window lines and the inspector's rows do; a LowIR
  window line spells its operands as `(space:offset:size)` numbers, so it
  explains the operation alone.
- `CALL`, `INDIR_CALL`, `RETURN`, `NOP`, `INTRINSIC`, `CAST` and
  `PHI` still need examples.
- An intrinsic is explained as a kind of operation, not one by one: the
  operations a named intrinsic hides are not described here.
- Translations are written into the data ahead of time; the validator checks
  structure, scripts and preserved literals, not translation quality, so wording
  may need review by native speakers. A text without a translation is returned
  in English and the reply sets `fallback`.

The known defects and the open work are kept with the maintenance guide in
[the IR reference skill](../.agents/skills/neverd-ir-reference/references/state.md).
