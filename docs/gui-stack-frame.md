# Stack frame corrections

To inspect the generated storage without changing the analysis, turn on
**Stack layout** in the full C pseudocode window. That [display choice](gui.md#views)
is separate from the project corrections below. In the compact view a local
pointer can refer into a shared array. Its element type and the array's
length describe a way to access the storage, not a new project type.
Subscripts may replace adjacent member names. A separate scalar before
the array requires proof that neither caller nor callee can use the array
to reach it. The alignment of the original stack slot can be stronger than
the accesses require. F5 omits a redundant `_Alignas` or shows the smaller
proven requirement. Turn on the layout to see the original member names
and alignment.

A fixed-size byte buffer may appear as an array of naturally aligned
words when every use is through an untyped address and the proven word
accesses agree. Its byte capacity does not change. A byte-copy length
alone is not a word size. If an address escapes to an unknown consumer,
the original alignment stays visible.

**Stack layout** is not a request to split every member into a separate
object. For example, a single 16-byte initialization may cover two 8-byte
members. The compact view can print `uint64_t var_m60, var_m58;` in the
same structure. The two names, their order, the combined range and the
original accesses are preserved. The expanded view shows the two declarations
on separate lines.

In a native x64 or AArch64 function, **Edit → Stack variables** (`Ctrl+K`)
lists observed stack accesses by their signed offset from SP at function entry.
Enter a name and, optionally, an exact-width integer or pointer C type. An empty
name leaves the slot automatic. The same record names its disassembly operand
and both C representations. `K` starts from accesses at the current instruction.

**Edit → Change stack pointer** (`Alt+K`) records the entry-relative SP after
the selected instruction. When SP before the instruction is known, the dialog
also accepts the net SP change made by that instruction. A correction can
therefore recover a known SP after a dynamic adjustment; unknown is never zero.
An unknown value leaves the correction field blank until you enter an offset.
It does not move any machine instruction or change the loaded bytes.

The disassembly's context menu also offers **Stack variables** anywhere in a
function and **Change stack pointer** on an instruction. A code window's
context menu offers **Functions → Stack variables** for the function it
shows, even when the disassembly is elsewhere.

Stack offsets, widths and SP corrections use decimal by default, including
leading zeros. A `0x` or `0X` prefix selects hexadecimal: `-016` and `-0x10`
both mean minus sixteen bytes.

Corrections are analyst interpretations for source analysis. LowIR, ordinary
MedIR/LLVM views, lifting and patching keep the original machine semantics.
The private source variant has a marker rejected by ordinary LLVM emission.
When a physical stack object is named, LLVM C keeps that function's frame
storage and pauses its LLVM optimizations so scalar replacement cannot discard
the selected object. Reset restores automatic source analysis and optimization.

SP assertions require a retained non-branch instruction and a single ordinary
entry without incoming edges. A loop back to the entry would capture a new SP
basis on each iteration and is refused. Independently rooted and exceptional
graphs are refused rather than given an invented dominating entry SP. Corrections currently support native
64-bit x86 and AArch64; i386 callee-pop integration is not qualified. All
offsets are bounded to one MiB and queries have block/operation/work limits.

Manual variables bind observed negative entry-SP offsets with the exact access
width. They cannot redirect an unknown address, redefine the return address or
change the parameter ABI. Overlapping accesses retain shared backing storage;
an escaped, ambiguous or optimized object without independent storage in both
C routes is refused. Larger aggregates and floating-point reinterpretation
are not supported by this operation. Existing source type actions remain
available for their separately supported cases.

The input image digest and graph snapshot bind saved policies to the original
analysis. Graph identity includes ordinary/exception roots, edges, instruction
modes and function temporary lifetimes. Obsolete policies can be inspected and
reset. Edits use project history, replicas and the existing database/sidecar
ownership; rejected changes publish no history or partial policy.

## Command line

Ordinary C text uses the same compact locals as F5, both on stdout and
with `-o`. To compare the reading view with the generated storage:

```sh
neverd decompile program.exe --func 0x140001000 -o compact.c
neverd decompile program.exe --func 0x140001000 --stack-layout -o layout.c
neverd decompile program.exe --func 0x140001000 --llvm -o llvm.c
neverd decompile program.exe --func 0x140001000 --llvm --stack-layout -o llvm-layout.c
```

`--stack-layout` affects only C text. `--exact` additionally expands x87
operations. Neither changes the analysis. In a multi-function unit, an
array may retain a pointer into shared storage when the proof needed to
separate one function's locals is unavailable. `--json` always contains
the original text and its source mappings; do not pass `--stack-layout`.
A manual `--stack-frame` policy already preserves the explicit storage.

For one function, use `--stack-offset-names` to compare a C local with a
displacement from the **entry** stack pointer. For example:

```sh
neverd decompile program.exe --func 0x140001000 --stack-offset-names
```

`local_C` names the slot 12 bytes below entry SP; `entry_10` names the
slot 16 bytes above it. The suffix is hexadecimal. These names describe
storage, not whether a value came from a caller. A local must have a
matching source-variable offset and an unambiguous standalone declaration.
Record members and conflicting names stay unchanged. This display option
works with compact C or `--stack-layout`, including `--llvm`. Omit it for
`--json`, `--exact`, `--callees`, `--no-opt` and manual frame policies.

A standalone word holding a declared `char *` result can retain that type
through a null check. If the compiler saved it once and the reads have
already been replaced by the result, HighC can show the call under the
slot's name without emitting a second copy. An escaped address, a partial
access or another value stored there prevents this projection. Explicit
variable types and frame names take precedence.

On GNU/Linux x86-64, compact C can show a local `struct stat` when the
import, output argument, layout and field reads all agree. For example,
a four-byte owner comparison can read `local_E8.st_uid`. The record uses
its natural alignment; unused trailing bytes remain visible. A separately
proved stack protector word immediately after the record is named
`stack_guard_m50` at SP − 80 with `--stack-offset-names`. Use
`--stack-layout` to inspect the original storage.

In a protected x86-64 ELF function, HighC can show several early void
returns with one GNU C `cleanup` attribute. The attribute holds the address
of the saved frame word, not its initial value. On each return, including
fallthrough, the cleanup reloads that word and the thread guard before
checking them. This spelling requires a single shared check, a frame member
and a straight sequence of nested choices. Other exits keep explicit checks.

To inspect the stack **analysis** and save an editable JSON policy:

```sh
neverd decompile program.exe --func 0x140001000 --stack-frame-info --json -o frame.json
```

The result includes `instructions`, `accesses`, and a `policy` object containing
the graph snapshot, input SHA-256, `points`, and `variables`. Edit the policy's
arrays using the same entry-SP coordinates as the GUI:

```json
{
  "points": [{"address": "0x140001000", "after": -40}],
  "variables": [{"offset": -16, "bytes": 8, "name": "saved_context", "type": "uint64_t"}]
}
```

Keep the returned `snapshot` and `input_sha256` fields. Apply the saved policy
to either C route, or inspect the corrected offsets:

```sh
neverd decompile program.exe --func 0x140001000 --stack-frame frame.json -o high.c
neverd decompile program.exe --func 0x140001000 --stack-frame frame.json --llvm -o llvm.c
neverd decompile program.exe --func 0x140001000 --stack-frame frame.json --stack-frame-info --json
```

`--stack-frame` accepts the full inspection result or a bare policy, including
the `stack_frame` object extracted from the GUI project's `code.json`. Both C
routes must retain every requested name and exact-width object. The SDK owns
this check for both frontends; stale graphs, mismatched images and unsupported
storage fail before an output file is opened.

These options require one `--func` and C output. They cannot combine with
`--no-opt` or `--devirtualize`. Source optimization flags remain available when
emitting C, but do not apply to `--stack-frame-info`. CLI policies are explicit
inputs to that invocation; the command does not save GUI project edits. Omit the
policy, or pass an empty `{}` policy, to return to automatic CLI analysis.

Regression coverage: `NeverDSourceStackFrameTests`, `NeverDWorkerStackFrame`,
`SourceVariableTypesTests::stackFrameDialogs` and
`SourceVariableTypesTests::unknownStackPointerRequiresAnExplicitValue`.
`NeverDWorkerCLIStackFrame`
compares CLI and worker offsets/names, executes both C routes against an
independent call-count oracle, and covers dynamic SP recovery, stale policies,
invalid input, lost storage and preservation of existing output files.
The worker regression checks
both C routes, compiles and executes their C with an independent call-count
oracle, checks listing names, native isolation, rejected edits, undo/redo,
reopen and a read-only replica.
