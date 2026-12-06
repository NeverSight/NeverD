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
| Floating-point arithmetic | 16 | 39 |
| Floating-point comparison | 5 | 14 |
| Floating-point conversion | 6 | 11 |
| Control flow | 6 | 4 |
| Special | 4 | 0 |
| **Total** | **81** | **151** |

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
python3 scripts/ir_help.py run --write     # re-record the examples
python3 scripts/ir_help.py stats
python3 -m unittest scripts.tests.test_ir_help -v
```

`check` also enforces what keeps a translation honest: the 11 languages are all
present, a text is not left in English, each language is in its own script, and
every literal of the English text (an opcode, a register, a number, a mixed
letter-digit word) reappears in each translation. Formulas must show every
input and `{out}` exactly when the operation has an output.

To add an operation, add its entry with all 11 texts, run `format`, `run
--write` and `check --final`. To add a language, add it to
`lib/sdk/capi/InstructionHelpLanguages.def` and the workbench's `Languages.def`
(the validator requires them to agree), then translate every text.

## Limits

- The reference explains operations; it reads no program. It shows what
  `INT_SDIV` does, not whether this `INT_SDIV` faults. It explains the
  operation of a row, and the formula for the row's operands only where the
  source spells them: MedIR window lines and the inspector's rows do; a LowIR
  window line spells its operands as `(space:offset:size)` numbers, so it
  explains the operation alone.
- The examples are computed by the reference evaluator in `scripts/ir_help.py`,
  written from the operation definitions, and the engine's own concrete executor
  replays them (`NeverDIRReferenceExampleTests`): 112 of the 151 agree. The
  executor ends its linear run at a branch, so the examples of `BRANCH`,
  `COND_BR` and `INDIR_BR`, which show only the program counter, are not
  replayed; and it has no model of 14 floating-point operations
  (`FLOAT_CEIL`, `FLOAT_EQUAL`, `FLOAT_FLOAT2FLOAT`, `FLOAT_FLOOR`,
  `FLOAT_ISNAN`, `FLOAT_LESSEQUAL`, `FLOAT_MAX`, `FLOAT_MAXNUM`, `FLOAT_MIN`,
  `FLOAT_MINNUM`, `FLOAT_NOTEQUAL`, `FLOAT_ROUND`, `FLOAT_ROUNDEVEN`,
  `FLOAT_TRUNC`), whose 35 examples rest on the evaluator alone. `CALL`,
  `INDIR_CALL`, `RETURN`, `NOP`, `INTRINSIC`, `CAST` and `PHI` have no example.
  The sizes and flags a particular lifter produces are the lifter's choice; the
  entries say what the operation does for any operands.
- An intrinsic is explained as a kind of operation, not one by one: the
  operations a named intrinsic hides are not described here.
- Translations are written into the data ahead of time; the validator checks
  structure, scripts and preserved literals, not translation quality, so wording
  may need review by native speakers. A text without a translation is returned
  in English and the reply sets `fallback`.

The known defects and the open work are kept with the maintenance guide in
[the IR reference skill](../.agents/skills/neverd-ir-reference/references/state.md).
