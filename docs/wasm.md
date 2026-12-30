**Languages**: [English](wasm.md) | [简体中文](zh-CN/wasm.md)

# WebAssembly decompilation

`neverd wasm` decompiles the functions of a WebAssembly binary module to C.
They go through the same pipeline as native code: they are read and validated,
lowered to LowIR, then go through MedIR, HighIR and HighC.

```sh
python3 scripts/build.py build-release --target neverd
build-release/bin/neverd wasm module.wasm --inventory
build-release/bin/neverd wasm module.wasm --inspect='{"part":"flow","function_index":0}'
build-release/bin/neverd wasm module.wasm --function=add --function=1 --json
build-release/bin/neverd wasm module.wasm --function=2 --infer-fields
build-release/bin/neverd wasm module.wasm -o module.c
```

`--inventory` lists functions and data as JSON without reading bodies.
For recovery, repeat `--function` with C names or decimal indexes from the
inventory. It cannot be combined with `--inventory`. `--json` emits the SDK
report below. A function with `selected: false` was not requested; a function
with a `refusal` could not be recovered. Check these even on exit 0.

Without a session, `neverd_wasm_recover_json_v1` (in
`neverd/sdk/NeverDCAPISession.h`) returns the same C as a JSON report: the
source, each function the module defines with its index, name, file offsets
and any `refusal`, and each data segment with where its bytes lie in the file
and, for an active one, the memory address they are placed at. Its options
read only some functions, named by C name or index, or name the functions
without reading any code. Its cancel probe is polled between functions.

The [workbench](gui.md) and Harness also offer a paired instruction and
source view. For a bounded document use `neverd_vm_document_json_v1` with
format `"wasm"`. The function ID is its actual module index, not a row
number in the list of defined functions. An instruction PC is relative
to its body. Release the report with `neverd_free_string`.

A standalone worker session for the original module also offers two
Wasm-specific tools. `list_wasm_module` pages the functions, filtered by name, or the data
segments, showing the bytes of a small one; `read_file_bytes` reads a larger
one. `read_wasm_source` pages the C of the whole module, or of one function by
`function` (name) or `function_index` (exact module index). Supply at most
one selector. A module with more functions than one read covers
(`kToolsWasmWholeSourceMaxFunctions` in
`tools/common/binary/ResourceLimits.h`) is read a function at a time.

### Inspecting one module from Tools, MCP or Harness

Use `list_wasm_module` on an opened module. Pass the same JSON object to
`neverd wasm module.wasm --inspect` for JSON output. Use this option on
its own without `--function` or `--inventory`. The SDK also accepts these
queries as the sole `inspect` option of `neverd_wasm_recover_json_v1`, for
example `{"inspect":{"part":"calls","function_index":42,"limit":10}}`.
Inspection reads the definitions needed by the query. It does not generate C
or require the whole module to fit in a VM document.

| part | Input and result |
| --- | --- |
| `summary` | Imported and defined function counts, tables, tags and other module counts |
| `imports`, `exports`, `types`, `tables`, `elements`, `tags` | A page of the corresponding records. Function indices include the imported prefix. |
| `slot` | Supply `slot` and optional `table` (default 0). A successful query gives the initial function index and signature. |
| `instructions`, `calls`, `exceptions` | Supply `function_index`. Instruction PCs are relative to the first instruction, while each row's offset is a file offset. Indirect calls retain the runtime table and type index. |
| `callers` | Scan definitions for direct calls to `function_index`, including imports. Each site retains the caller, callee, signature index, PC and file offset. |
| `path` | Find a shortest known direct route from `function_index` to `target_index`. Inspect `found`. Equal endpoints have a zero-edge route. |
| `flow` | Follow actual arguments and normal returns from a definition by `function_index`. Includes operand, call and fixed-width memory evidence. |
| `fields` | Show only the fixed-width memory accesses from the same trace. |

For example, `{"part":"fields","function_index":2,"max_depth":2}` follows
two direct calls down. The default `max_depth` is 1 for flow and fields,
16 for paths, with a range of 1 to 64. `via` gives the chain of call-site
file offsets. Parameters in origins refer to the root signature. A load
in `address.steps` reads a new base. A load at 8 followed by a read at 16
describes two accesses, not one at 24. Integer transformations record the
constant's operand index and bits. Arithmetic wraps at its own width.
The memory instruction's `displacement` is applied separately. When an
i32 address has one scaled operand, the memory row can include `indexed`.
Its `base`, `index` and byte `stride` describe the computation before
`displacement`. `may_wrap` is true unless unsigned bounds exclude overflow
of the multiply and add. This is address arithmetic evidence even when the
element width differs from the stride. Match a
`computed` value to operand rows by producing function, offset and call
context. These are candidate fields. No structure name, alias relationship
or value across a store is inferred. Bulk memory instructions remain in
`instructions`.

`complete` describes pagination. Check `analysis_complete` for traversal
coverage and `unresolved_address_roots` for accesses whose base could not be
traced to a parameter, global read or integer. Control joins may lose a
value. Long chains report `truncated`. Calls through tables count toward
`indirect_sites` and never create direct edges. In flow, imports, indirect
calls, recursion, depth and work limits stop expansion at the site. The
trace keeps the caller and identifies unresolved results by call site.
An unreadable child contributes a diagnostic and no inferred accesses.
A negative path result applies only to the direct edges examined.
The analysis treats branches and catch handlers as possibilities and
does not predict which instructions execute.

Flow and field queries reuse a function summary within one request.
`summaries_built` counts successful builds, `summary_hits` counts replays
from the cache, and `bodies_read` counts activations including replays.
Use `"reuse_summaries":false` for a diagnostic comparison. Each call binds
its own arguments and instantiates fresh loads and results. Repeated calls
still consume replay work. The same workload may reach a different limit
with reuse disabled. At a branch join only agreeing reachable inputs survive.
A loop preserves an entry value only if every backedge carries it unchanged.
A separate load of the same mutable location does not establish agreement.

The bounds `base_max` and `index_max` are inclusive unsigned upper limits
at the arithmetic instructions. `scale_may_wrap` describes multiplication
alone. `may_wrap` covers multiplication and addition. Masks, shifts,
unsigned comparisons, explicit loop bounds and direct-call bindings can
supply limits. A maximum of 4294967295 provides no narrowing for an i32.
Argument and return rows can include a narrower `unsigned_max`. A range is
independent of the object's identity and does not prove an allocation size.

An indirect call in `flow` keeps `resolution: runtime`. For a constant
slot or an interval of at most 32 slots, `initial_candidates` lists initial
entries compatible with the call signature. Masks can exclude slots inside
the interval. Check `initial_issues` for null, unknown or incompatible slots.
`initial_lookup` indicates a constant slot, bounded search, excessive range
or exhausted lookup budget. An imported or modified table can differ at
runtime. This query never adds these candidates to the direct call graph.

Page with `offset` and `limit` in rows of the requested view. Continue at
`next_offset`. For `slot`, `elements` or `flow`, supply `table_base` when the
value of the immutable i32 import `env.tableBase` is known. An unresolved
slot is never mapped to a neighboring function. Inspecting an import as a
body fails explicitly. The existing `functions` and `data` views use the
ordinary inventory. Workbench attachments retain their document permissions.

## Components

| Part | Owner | Role |
|---|---|---|
| Module reader | `lib/loader/Wasm/WasmModule.cpp` | Reads every section of a version 1 module, its constant expressions and its name section |
| Code reader | `lib/loader/Wasm/WasmCode.cpp` | Validates each function body with the specification's algorithm. It records each instruction's operand height, its block, and its branch targets |
| Inspection | `lib/pipeline/WasmAnalysis.cpp` | Finds direct call paths and traces typed operands and memory accesses per call site |
| Lowering | `lib/lift/Wasm/WasmLowering.cpp` | Lowers one validated function to LowIR |
| Recovery | `lib/pipeline/WasmRecovery.cpp` | Builds the module's image, lowers each function and writes the C |

The readers fail clearly on a malformed module. They do the same for a
proposal they do not read. The message says where the problem is and why.
The limits they apply are in `neverd/loader/Limits.h`, and the image's
limits are in `neverd/pipeline/Limits.h`.

## What the readers accept

- The WebAssembly 1.0 binary format.
- Sign-extension instructions.
- Non-trapping float-to-integer conversions.
- Multi-value block types.
- Bulk-memory data counts and passive segments.
- Imported and exported mutable globals.
- Reference-typed tables and element segments of function indices.
- 64-bit memories.
- Extended constant expressions: integer arithmetic on constants, and one
  global plus or minus a constant.
- Exception tags with result-free signatures, imported or defined.

The readers refuse the following, with a message:

- Garbage-collected types.
- A table with an initializer.
- An extended constant that multiplies a global, combines two globals or
  subtracts a global.
- Function bodies that use unlisted SIMD, atomic or exception instructions,
  tail calls, typed function references, reference or table instructions.

## Initial function table slots

The module reader's `initialTableFunction` returns a function index for an
initial funcref table slot. Active segments apply in module order. An
unresolved offset that might cover the slot, a null reference or a missing
target yields a diagnostic. A caller can supply a known imported i32 global
for the base of a segment. This describes initialization only. An indirect
call still reads the runtime table and checks its signature.

## How the C reads

### Optional field views

Use `neverd wasm module.wasm --function=2 --infer-fields`. In
`read_wasm_source` or the SDK source request, set `"infer_fields":true`.
The default keeps ordinary scalar addresses. The option is separate from
inventory and inspection. Use `fields` with `max_depth` 2 to inspect the
corresponding access evidence.

For eligible wasm32 accesses, the recovery binds a display record to the
exact widened address use in HighIR. Names encode the function index, root
parameter and any intervening load offsets. For example `nd_record_f2_p0_at8`
views a value read at offset 8 through parameter 0 of function 2. Member
`field_16` is at byte 16 of that view. These are sparse candidate layouts,
not source class names or evidence of allocation size. Gaps stay opaque.
When recovering several functions together, the same candidate layout can
appear in a caller and its direct callees. Every observed direct binding
in that selection must identify the same caller parameter and dereference
path. The caller's layout must already cover each callee field at its exact
width. Different object paths, unknown arguments or overlapping widths
prevent that association. Sharing a layout does not assert runtime identity.
Selecting a function alone uses its own view.

An unchanged address can use a named local. An adjacent single-use read
can initialize it directly. An integer address needed elsewhere remains
a separate value. For example, to compare two views of a helper and a
caller, use `neverd wasm module.wasm --function=0 --function=2 --infer-fields`.
The original
integer ABI and 32-bit address loads are preserved. Unknown roots,
unsupported address computations, conflicting widths, overlapping fields,
and atomic accesses retain raw memory operations. Limited evidence may
leave part or all of a function in the default form.

### Indexed memory

Field mode can display a constant-base, width-matched load or store as a C
subscript. An index previously saved in a temporary must still identify
the same scalar. A masked index such as `i & 255` can prove that adding its
scaled value to a constant base stays in 32 bits. When only the scale wraps
and the base is the later memory displacement, the index retains a width
mask. For example a four-byte scale keeps the low 30 bits. If the addition
itself might wrap, the code retains the original arithmetic. Inspect
`fields` for the base, stride and index even in that case.

When the stride exceeds the access width, a non-wrapping access to a
constant-base table can use an element record. Its size matches the
stride, with opaque bytes between members and at the end. Separate
displacements on a shared product can name members of one element when
they fit its stride. Conflicts or a possible wrap preserve scalar accesses.

### SIMD subset

Vector parameters, locals and block values use four i32 words in low-to-high
order. Both direct and indirect calls pass those words in order. Indirect
calls still check the original WebAssembly type. A single v128 result uses
an unsigned 128-bit integer in the generated C, with the low 64 bits in x0
and the high 64 bits in x1 on the analysis carrier. Compiling this output
requires a compiler with `unsigned __int128`. Vector globals are unsupported.

The reader and lowering handle v128 constants, loads, stores, load32_zero,
load64_zero, splat loads and lane loads and stores at 8, 16, 32 and 64 bits,
bitwise NOT, AND, ANDNOT, OR, XOR,
bitselect and i8x16.shuffle. Both i32x4 and f32x4 support splat, extract and
replace lane, addition, subtraction and multiplication. Integer lanes also
support equality, shifts and bitmask extraction. Floating lanes also support
division, square root, absolute value, sign reversal, ordered less/greater comparisons
and conversion from i32x4. Saturating f32x4 conversions to signed or unsigned
i32x4 apply the scalar range and NaN checks to each lane. The reader also
supports i64x2 equality and extraction and promotion of the low two f32
lanes to f64x2. Integer widening supports the low and high halves of
i8x16 to i16x8 and i16x8 to i32x4 with either sign or zero extension.

Vector memory operations require unshared wasm32 memory 0. A bounds check
covers the full access before writing. Zero-extending loads check only the
four or eight bytes read. Alignment is a hint. Other SIMD instructions
produce a diagnostic.

### Function names

Functions take the names the module gives them, in this order:

1. The name section.
2. An export.
3. For an import, its field name. A module other than `env` is added as a
   prefix: `wasi_snapshot_preview1_fd_write`.
4. Otherwise `funcN`.

An imported function whose name is a C library routine's takes its module's
prefix too: `env.puts` is `env_puts`, declared with its WebAssembly type
(`int32_t env_puts(int32_t)`), because it is the host's function and not the
C library's. Globals take their export or import names, or `globalN`. A
defined function or global whose name is a C keyword, or that a C library
header declares, steps aside in the same way as a native image's name. A
`main` whose signature C rejects becomes `main_<address>`.

Calls to a module definition named like a C library routine use a distinct
C identifier even when only the caller is selected. The inventory and
`--function` keep the module's original selection name.

Types and values:

- `i32`, `i64`, `f32` and `f64` are `int32_t`, `int64_t`, `float` and
  `double`.
- A function's parameters are `a0`, `a1`, and so on, in the module's order.
- Integer operations wrap. Comparisons and divisions take the signedness of
  their instruction.
- Shift and rotate counts are masked as WebAssembly masks them.

Traps:

- A division by zero, `INT_MIN / -1`, and a float-to-integer conversion of
  NaN or of a value out of range each trap as WebAssembly does, at
  `__builtin_trap()`. `INT_MIN % -1` is 0.
- `unreachable` is `__builtin_trap()`.
- The saturating conversions clamp, and send NaN to 0.

Floating-point:

- `min` and `max` propagate NaN and order -0 below +0.
- `nearest` rounds half to even.

Integer atomic memory operations:

- For wasm32 memory 0 the reader and lowering support atomic loads, stores,
  add, subtract, AND, OR, XOR, exchange and compare-exchange. A read-modify-write returns
  the old value. Narrow accesses truncate inputs and zero-extend the result.
- The encoded alignment must be natural. Misaligned or out-of-range effective
  addresses trap before the sequentially consistent operation. The instruction
  view includes the access width and memory order.
- Wait, notify and fence remain unsupported.

Linear memory and globals:

- Memory 0 is plain memory at address 0. An access reads the 32-bit address
  zero-extended, plus the instruction's offset.
- The C's data is memory 0 as instantiation leaves it. A memory the module
  defines starts zero, so its first pages are zeros under the active data
  segments with constant offsets, a later segment over an earlier one: its
  static storage (`.bss`) is C objects of value zero. An imported memory's
  only known bytes are the segments'; the rest is the host's and has no
  value in the C.
- The memory's size in pages is a C variable (`memory_pages`, after the
  memory's export or import name, else `memory0_pages`). `memory.size`
  reads it. `memory.grow` adds the pages asked for when they fit below the
  memory's maximum and returns the old size, else returns -1. An engine may
  also refuse pages that fit; the C never does.
- `memory.copy` is the C library's `memmove`, overlapping regions included,
  and `memory.fill` its `memset`, of the addresses as loads and stores take
  them.
- A global with a constant initial value is a C global with that value.
- An imported global is declared `extern`, as another module's storage.
- A global whose first value is an imported global's has no value in the C.
  The C reads it at its address.

Tables and indirect calls:

- Each table is three C objects: its slots (`table0`), each slot's type
  identity (`table0_types`) and its size (`table0_size`). A type's identity
  is the index of the first type equal to it.
- A defined table starts as its active element segments fill it, a slot
  holding `&function`. If a segment's offset is not a constant, the table
  has no value in the C. An imported table's three objects are declared
  `extern`, as another module's storage.
- `call_indirect` traps, as WebAssembly does, when the index is not below
  the table's size, or when the slot's type identity is not the call's (a
  null slot has none). Then it calls the slot's function as a pointer of
  the call's type. It reads all three objects at the call, so a host that
  changes the table changes what the call reaches.

Each function's `neverd.entry` comment gives the address the carrier gave it:
2^32 plus its first instruction's file offset shifted left by 16.

## Legacy exceptions

The reader validates legacy `try`, `catch`, `catch_all`, `throw`, `rethrow` and
`delegate`. A local throw transfers scalar payloads to a known handler. A
catch-all discards the payload. A trap never enters a catch.

Protected calls use an analysis ABI. Executing their C requires a compatible
host. After saving the ordinary result, `__nd_wasm_take_exception` consumes
the call's exception token. Zero takes the normal edge. Otherwise
`__nd_wasm_matches` tests tags in order and `__nd_wasm_payload_*` reads the
matching payload. Rethrow uses the original token across nested calls.
Delegation skips the specified handlers. The non-returning
`__nd_wasm_resume` propagates an unmatched token out of the function.

An escaping throw creates a token with `__nd_wasm_new_exception(tag)`.
`__nd_wasm_set_payload_bits(token, ordinal, bits)` stores each scalar as its
raw bits, zero-extended to 64 bits. A rethrow preserves the same token.
The selected definitions reachable from a protected call can relay an
exception through intermediate frames. Indirect edges use compatible
module type identities. They do not assume that a table is immutable.

On the exceptional edge `__nd_wasm_publish(token)` hands the token to the
caller. The normal result register is initialized to zero on this edge
only for the carrier ABI. The caller must consume the pending token before
using any result. The host must keep tokens per execution context, clear
pending state on consumption, and retain the payload through nested calls.
An unmatched exception at the outer boundary uses `__nd_wasm_resume`.
For a partial export, any omitted callee is provided by the host under
this contract. Uncertain imported tag aliases or a missing original token
produce a refusal with a file offset. Modern `try_table` and `throw_ref`
are still unsupported.

## Functions left out

A function the lowering cannot read is left out of the C. The rest of the
module is still decompiled. `neverd wasm` names each function it leaves out
at the head of the unit, with its index, its code's file offset and the
reason:

```c
/* neverd.not-decompiled: init (function 7, code at file offset 0x1A3): WebAssembly lowering: memory.init (FC08) is not lowered yet */
```

## Limitations

- These are not lowered yet: functions with more than one result,
  `memory.init` and `data.drop`,
  accesses to a memory other than memory 0 or to a 64-bit memory, v128
  globals, and reference values in locals, globals and block types.
- For `memory.copy` and `memory.fill` on wasm32 memory 0, the C checks the
  full ranges before writing. Zero length still checks each endpoint but
  skips the C library call. Ordinary scalar loads and stores still omit
  WebAssembly's bounds check. An access that would trap is undefined in C.
- Linear memory is at address 0, so the C's pointers are the module's 32-bit
  addresses. The C is meant to be read; it can run only where those
  addresses are mapped. Functions that do not touch memory compile and run
  as they are. The tests run them against the values the specification
  gives, and check that each trap stops the program at an illegal
  instruction or breakpoint.
- Local, label and type names in the name section are not read.
- The image maps at most 64 MiB of memory, run by run in address order
  (`kMaxWasmMappedDataBytes`). Later runs have no value in the C.
- A table holds as many slots as its minimum size, and no more than
  `kMaxWasmMappedTableElements` of them are mapped; a host that grows a
  table past them is not modeled.
