# Immediate search and physical register navigation

The Search menu offers decoded immediate search (`Alt+I`, repeat `Ctrl+I`).
Enter a decimal integer or a `0x` hexadecimal integer; negatives match signed
logical operand values. Leading zeros keep decimal meaning (`010` is ten).
A sign-extended `-1` in a 32-bit operand matches `-1`
or `0xffffffff`, not `0xffffffffffffffff`. Instruction matches retain every
matching operand index and occupy one pagination row. The direction follows
the existing Search direction setting; wraparound is a frontend operation.

Search scans initialized executable ranges in bounded forward-decoded chunks,
including for reverse results. It does not assert reachability. Failed decoding
or unknown instruction modes leave explicit gaps and resume only at known
function or image entries. The UI reports partial coverage. This is not a byte
pattern search, and memory displacements are not immediate operands.
Newly discovered or removed function entries rebuild the search index; name
and extent changes alone preserve cached decoding and matching progress.

In disassembly, select an instruction and a register token. `Shift+Alt+Up`
lists reaching definitions before that instruction; `Shift+Alt+Down` lists
uses of the register value after it. Multiple reaching definitions, partial
register writes, branches and loops are retained. If no register token is
selected, a picker offers the decoded instruction's retained register operands.
These queries stay within the original function; calls and opaque operations
are explicit boundaries rather than inferred ABI clobbers.

`Shift+Alt+V` shows a static value **before** the selected instruction. Only
values agreed on by every ordinary incoming path and supported integer
transfers are reported. Entry/exception values, memory loads, differing paths,
calls, missing undefined-output coverage and architectural undefined outputs
remain unknown. This is not a live debugger register value. Unsupported native
lifting fails clearly. Native x86, x64, ARM and AArch64 use the same query core;
constant display is limited to registers of at most eight bytes.

The SDK owns decoding, matching, paging and register dataflow:
`neverd_search_page` accepts `kind: "immediate"` and returns `building`,
`decoded_bytes`, `coverage`, `undecoded_ranges`, and the ordinary page cursor.
While `building` is true, repeat the same request without changing its cursor.
`neverd_register_flow_json` accepts `kind` (`registers`, `definitions`, `uses`,
`value`) and a decoded `register` name. Both are read-only; they never rewrite
the retained IR or native emission. Limits fail explicitly instead of claiming
complete results.

The CLI consumes those same SDK queries:

```console
neverd search app.exe --immediate 0x1234 --max-results 100 --json
neverd search app.exe --immediate -1 --from 140001000 --backward --json
neverd disasm app.exe --func 140001000 --instruction 140001020 --register-flow registers --json
neverd disasm app.exe --func 140001000 --instruction 140001020 --register-flow definitions --register rax --json
neverd disasm app.exe --func 140001000 --instruction 140001020 --register-flow uses --register rax --json
neverd disasm app.exe --func 140001000 --instruction 140001020 --register-flow value --register rax --json
```

## Instruction sequences

`neverd_search_page` with `kind: "instructions"` finds sequences of
instructions a pattern describes, and `neverd search --insns` asks it:

```console
neverd search app --insns "mov reg64, imm; ...4; call ->malloc"
neverd search app --insns "cmp reg32, -1; j*" --json
neverd search app --insns "mov *, [rbp - 0x10]" --from 401200 --max-results 50
```

A pattern is steps parted by `;`. A step is a mnemonic and its operands
parted by `,`, or `...` for up to eight instructions of any kind, `...N`
for up to N (at most 64). A mnemonic and an operand's text are globs (`*`
any run, `?` one character) over what the listing prints, without regard to
case or spaces. A step without operands takes an instruction whatever its
operands; with operands it takes one of exactly that many.

| Operand | Takes |
| --- | --- |
| `*` | any operand |
| `reg`, `reg8` to `reg512` | a register, of that many bits |
| `imm` | an immediate |
| `42`, `-1`, `0x10` | an immediate of that value within its operand's bits, as the immediate search reads one: `-1` is `0xFF` in a byte |
| `mem` | a memory operand |
| `->NAME` | an address named `NAME`, a glob: the function a transfer goes to, or the import whose slot or stub it names, as `call qword ptr [rip + ...]` reads an import's slot |
| anything else | the operand's text: `rax`, `[rbp - 0x10]`, `[rip + *]`; the size x86 prints before a memory operand (`qword ptr`) may be left out |

A sequence lies within one function: instructions that follow each other
in address order with no known function entry and no undecoded range
between them. A gap takes as few instructions as let the rest match, and
each first instruction is reported once. Code is decoded in address order
from each known function entry, as for immediates, with the same
`building`, `coverage` and `undecoded_ranges`; an item gives the first
instruction's `addr`, the `end` after the last, the `instructions` the
steps took and their texts joined as `context`. Classes, values and names
read typed operands, which x86, x64, ARM and AArch64 images give; on other
architectures a pattern that uses them fails and says so, while mnemonics
and operand text match on every architecture the decoder reads. ARM and
AArch64 operands are typed by how the listing spells them (`#5` an
immediate, a bare number a label, `[x1]` memory, a register by its name).
Without `--json` the command prints each sequence on a line.

The immediate CLI completes bounded index work before printing a page. Its
`next_address` remains exclusive, as in the GUI/worker transport. JSON register
queries preserve unknown/boundary diagnostics in every frontend. Tests cover
branch disagreement, partial writes and zero extension, temporary lifetimes,
independent roots, calls, BSF undefined results, signed immediates, multiple
operands per instruction, reverse paging, long scans and CLI/worker agreement.

## Inspect one instruction

In the desktop workbench, select an instruction in the disassembly listing or
graph and press **Shift+V**, or right-click it and choose **Inspect
instruction…**. The same command is under
**View → Intermediate representations**, and **Help → Explain instruction…**
opens the same window on its first page. The inspector follows the selection in
the view that opened it; clear **Follow the selected instruction** to keep one
instruction on show while you read on. Its heading shows the assembly, and the
line under it the address, bytes and function. It has four pages and opens on
the one you last left it on:

- **Explanation** says what the instruction does, with its forms, flags and
  worked examples, in the interface language
  (see the [instruction reference](instruction-reference.md)). It needs no
  analysis and works for every instruction set, in a function or not.
- **LowIR** lists each step, opcode, output and inputs of the operations the
  instruction lifts to. Hover an operand to see its storage and byte width. A
  delay slot can add a source address column, and instructions recovered in
  several blocks have an expandable group for each occurrence. Select a row
  and the pane under the table explains its operation, with the formula
  written for that row's operands (see the [IR reference](ir-reference.md)).
- **MedIR** lists the operations of the optimized function that descend from
  the instruction. Each row names the LowIR step it descends from and, when the
  operations are in more than one block, the block. The optimizer folds, merges
  and removes operations, so an instruction can have none (the page says so),
  and what it adds, such as phi nodes, belongs to no instruction. The page
  reads the function's MedIR when it first shows, as the MedIR window does, and
  keeps it for the other instructions of the function; a function with a very
  long MedIR is left to that window. Select a row to have its operation
  explained under the table, as on the LowIR page.
- **JSON** shows the complete LowIR report.

**Copy** copies the explanation or the MedIR operations as text. **Copy JSON**
copies the report from the LowIR and JSON pages.

```console
neverd disasm program.elf --func main --instruction 0x401024 --json
```

Supply the address of an instruction in the selected function. The JSON lists
its original bytes, mnemonic and operands alongside the ordered operations in
the recovered LowIR. This includes targets resolved from the surrounding code.
The same query is available as `neverd_instruction_ir_json(session, entry, pc)`
in C and `session.instruction_ir(entry, pc)` in Python.

Each entry in `occurrences` identifies its block, instruction mode and execution
unit. For a MIPS transfer with a delay slot, either instruction start returns
the complete unit. The row's `addr` and `bytes` identify the selected physical
instruction. The slot's `first_op` and `op_count` locate its operations in
execution order, including when the transfer follows the slot.

Operands carry a storage space, byte width and hexadecimal offset or constant
value. Register names, constant address provenance, atomic ordering and
segment overrides appear where the IR records them. A negative operation
sequence denotes a synthetic operation. An empty operation list is valid for a
retained instruction. Unreached padding, interior bytes and unsupported
instructions produce a diagnostic. If recovery rejects the entire function,
the diagnostic includes the recorded reason and failing addresses when available.
The function's `lift_complete` field reports whether all reached instructions
were lifted. `analysis_only` is set when the pipeline marks the recovered
function as tentative.

The cross-target check assembles a small function for 17 target and object
format combinations. It checks its addition, constant operand, instruction
address and encoding size through the CLI. It also queries a PowerPC64 ELFv2
function through both its global and local entries. Run it with a cross-target
`llvm-mc` and `ld.lld` on the path.

```sh
python3 tools/neverd/tests/instruction_ir_matrix.py --neverd build-release/bin/neverd
```
