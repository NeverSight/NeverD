---
name: neverd-x64-c-quality
description: >
  Continue NeverD x64 PE/COFF C-quality work: HighC structured C, LLVMC
  (llvm-to-C / `neverd decompile --llvm`) for obfuscated executables,
  Windows SEH/C++ EH readability, unnamed globals, local declarations, and
  Win64 ABI. Use when the user asks to improve x64 exe decompiled C, fix
  HighC/LLVMC output, beat IDA on MSVC EH, or work the windows-eh corpus.
  Use when the user runs /neverd-x64-c-quality.
---

# NeverD x64 C quality

Readable C for Windows x64 (and x86) PE is not finished. HighC is closer to
MSVC source on reducible functions. LLVMC is the route for obfuscated x64
because it keeps goto-form LLVM instead of forcing HighIR structure.

Use `neverd-semantic-invariant-debugging` when the bug is a duplicated
semantic decision (ABI, PHI, provenance) rather than C pretty-print.

## Which emitter

| Input | Emitter |
|---|---|
| Reducible MSVC, EH regions, "looks like source" | HighC (`HighCEmitter`) |
| Obfuscated x64, flattened/junk CFG, later optimization | LLVMC (`LLVMCEmitter`, `neverd decompile --llvm`, `UseLlvmRoute`) |

A HighC-only C-quality fix is incomplete if the same class of output exists
on the LLVM route. Match both unless the change is HighIR structuring that
LLVMC cannot express.

Yardstick (not a private guest binary):

- Binaries: `unittests/corpus/corpus/windows-eh/msvc/...`
- Sources: `unittests/corpus/sources/msvc-exceptions/{seh_probe.c,cxx_eh_probe.cpp}`
- First function to dump: x64 `probe_plain_seh` @ `0x140001050`, x86 @ `0x401040`

Do not start a full-image decompile. Do not spawn a second IDA analysis.
Do not commit guest product or game strings.

## Stack layout

This rule applies to every target, not just x64. Normal F5 (HighC and LLVM C)
shows the typed locals and their uses, not the generated `stack_storage` or
`frame0` wrapper and unused `gap*` padding. **Stack layout** restores the
original declaration and qualifications for inspection. It is a session
display choice, not Fast mode, a source option or a new analysis.

Ordinary `neverd decompile` C text (stdout and `-o`, including `--llvm`)
uses the same `tools/common/reading/StackLayout.cpp` plan. `--stack-layout`
restores just the stack spelling; `--exact` also expands x87. Never apply a
single-function proof across a unit. JSON text and rows, manual stack
policies, exports, Fast and the engine's C remain unprojected. Test the
actual command, not only the pages the SDK returns.

- Respect the engine's object boundaries. `settleFrameRegions`, HighC's
  `splitFrameStorage` and LLVM C's `SplitPrivateFramePass` decide what is
  separate. In `CFrameRecordMembers` a byte run named by its place (e.g.
  `var_m30[24]`) is **not** padding even if no statement names it directly.
  Never drop its bytes or infer a larger source variable from its neighbour.
  The compiler can add implicit padding; don't infer adjacency by counting
  lines in a declaration.
- For independent address-taken locals require the current function's
  `frame_views.objects`, not a familiar field pattern. Match every start,
  extent, type and use. Offsets include any prefix. Drop a prefix only
  when it is an exact, unused generated gap, not a named member.
  For Win64 imports `sourceFrameObjects` checks
  the module and exact slot or executable thunk. Bind the actual operands,
  including the last full register definitions and the outgoing stores at
  the call's SP. Do not carry a register binding across a block or call,
  or use a sibling's initialization. An output handle can be a `void *`,
  a descriptor an `_UNICODE_STRING` and its retained buffer a `wchar_t`
  array. A named byte tail may be **incorporated**, never discarded, when
  this evidence covers it and nothing observes it independently.
- Keep typed pointer outputs typed. For narrow outputs require the exact
  contract and load width; do not narrow a slot observed as a wider value.
  For fixed direct borrowers, `word` starts are a separate result of the
  `sourceFrameAlignment` walk. Require consecutive independently addressed
  words with a full scalar access at **each** start. A copy count is not
  a type. Confine every consumer to its word. Keep partial stores
  in the same word, with their original byte offsets, and keep any unused
  final bytes in the last array. A cross-word copy rules this out.
- **Overlap is a lifetime question, not a naming rule.** In Win64
  `sourceFrameObjects`, match the module and complete call bindings in
  `SourceFrameObject.h`, including register-only call operands backed by
  verified outgoing stores. An explicit user prototype for the current
  function, the borrower or its import slot rules out this automatic split.
  Check the active entry declaration in the local type context, including a
  Set Type preview: call summaries need not cover the displayed function.
  A `guarded_size` is a real 8-byte in/out object.
  Its high 4 bytes may first be borrowed separately only when a fresh
  post-call load of those bytes is tested against zero, the zero edge
  alone enters the whole borrow, and the low write reaches that edge.
  Keep the low 32 bits on **every** write. Elide a re-extension only
  around a single proven low read, never around arithmetic that can wrap.
  Never pass a pointer to a shift or use a 32-bit lvalue over the new
  64-bit scalar. A live pointer mirror, unrelated observer, unknown
  borrower, volatile access, stale test or bypassing path keeps the record.
  `StackLifetime.cpp` is part of the same reversible `StackLayout.cpp`
  plan, not a writer or an IR pass. A 32-bit load may initially live in
  a wider temporary. Reuse its name only after accounting for the
  definition and every old-value copy. Give the early borrow an actual
  Win64 `unsigned long`; equal widths do not prove that a `uint32_t *`
  is compatible with `ULONG *`. Keep independent copies made before
  writeback. Match natural offsets, actual emitted types and every
  argument use. Keep typed records and internal pointer links intact,
  including when expanding nested zeros. Retain unobserved named
  storage. Check the compact text itself, full layout, raw source/rows,
  navigation and both object modes.
- A formatter count bounds writes, not the allocation or a subsequent
  NUL scan. Check the immutable UTF-16 format and the promoted operand.
  `_snwprintf` can fill its count without terminating. When the result
  is not proved strictly shorter, preserve the following contiguous wide
  storage and use an interior pointer (`wide_view`), or keep the record.
  Do not assume two memory loads agree or import one caller's range.
- Prove zero expansion independently of separation. Require both a run
  of ordinary zero stores before optimization (`sourceFrameZeroRuns`)
  and a matching nonvolatile constant LLVM fill in this exact C render
  (`frame_views.zeros`). Expand only a standalone statement covering
  multiple contiguous whole unsigned fields. A nested run of Win64 pointers
  additionally requires the recorder's exact slot, a complete natural local
  type and its consecutive ordinary pointer members (`slot`, `record`,
  `pointers`). Keep the parent record. Never infer a layout from display
  names, expand through a union or padding, match a call by text, or change
  an unbraced conditional.
  Keep the record if needed. Map all resulting lines back to the same
  source row; the layout toggle and full copy restore the original call.
- Optimize the reading view for meaning, not byte-for-byte reproduction.
  Keep it valid C. Never invent syntax such as `frame { ... }`.
  A fixed-width access wholly inside a proven scalar may use the member's
  address plus the residual byte offset. Prove both ends from the emitted
  declarations, not from `var_mNN` names or the nearest field.
- A byte or halfword load at the start of a larger spill is not a copy of
  the spill. Check both the displayed predicate and any temporary forwarded
  before the slot alias is invalidated. Keep the tested bytes zero while
  varying only the other bytes, then invert that control. Compare write
  addresses, widths and values, not just the function result. Repeat with
  the original batch selection as well as a single function.
- Treat `&record.member` and array decay as possible exposure of **other
  bytes**, not just the named member. A copy starting at an eight-byte
  field can cover the next 24 bytes. Where the only use is a type-erased
  address, an aligned byte buffer can show the proven 32-byte backing
  extent if the tail is an unreferenced `gap`, not a named object.
  Keep the original alignment, including within a larger record. Never
  infer size from a call, variable name or guessed argument type.
- An unused gap just before a fixed-width integer can be implicit if the
  object's own explicit alignment on the member produces its **exact**
  offset. Check the whole prefix first. Moving `_Alignas` / `alignas` can
  round up the type's tail: keep the original layout for any whole-record
  or type use, including `sizeof`. Never replace a named reachable run.
- Where an address can reach neighbouring fields, **one array with local
  views is still one object**, not a set of independent variables. Use the
  shared `StackViews` rule for both writers. Prove the
  complete extent including internal gaps and named byte runs, the explicit
  alignment, and every access before removing the record. Keep the first
  integer's element type, use constant pointers at exact element indices,
  and pass the pointer value, **not the address of the pointer**. A contained
  byte offset becomes a subscript only at the matching width and signedness.
  Never turn a signed view of a single unsigned element into another array.
  Keep a named byte run's own pointer if its start is a proven element
  boundary and its only use is its explicitly erased address. One lone
  address does not justify erasing an otherwise unreferenced named member.
  Do not move a load out of a condition. The array bounds describe storage,
  not a recovered source type or the write count of a particular callee.
- **Indexing and separating storage are different decisions.** Prefer
  `p[0]` and `p[1]` over another alias when only `p` is addressed and
  every access has the array's element type. Fold a corresponding signed
  read into an unsigned element only under an immediate conversion to
  that unsigned type. Keep real signed comparisons and distinct addresses.
  Without a separation proof, `p` still points into the **whole** array.
- Split a leading scalar from an aligned array only when the shared
  `sourceFrameSuffix` query proves direct scalar accesses and accounts
  for every derived address, including dynamic reads and **both** sides
  of the call. A parameter count, a gap, an unsigned-looking expression
  or the lack of `&scalar` is not that proof. Consume the optional
  `frame_suffix` on the same complete source page; match total size, scalar
  width, boundary and alignment against the declarations. Keep all bytes
  from the boundary through the original end. Never infer an array bound
  from a write count or change the underlying frame, ABI or IR. Missing
  evidence, a possible backward access, capture or observable address
  difference must leave shared storage. Test those failures and check
  that a subscript still navigates to its original member and instruction.
- **Prove alignment separately from separation.** A record's original
  alignment is not the requirement of a detached array. Use the optional
  `frame_suffix.alignment` only after matching the entire split proof.
  Omit `_Alignas` / `alignas` when the element's natural alignment suffices;
  otherwise show the proved minimum. Missing or invalid alignment evidence
  keeps the original qualifier. Never strip one that places a member, protects
  an escaping pointer or belongs to a global or an analyst's declaration.
  For a bare byte array, check every use: direct element reads and writes
  need no extra alignment, but `&buffer[i]` and array decay expose addresses.
- Keeping the **whole** object needs a different proof. `frame_alignment`
  must match its byte extent and cover every direct access, fixed borrow and
  outgoing argument slot. It permits no split. A byte offset passed as
  an address still pins the layout. Only ignore a narrow register merge
  or an upper slice when `MedByteDemand` proves it unobserved; reject
  anything read or handed back. Join only adjacent plain declarations
  in a retained record; never reorder fields, lose a dimension or let a
  pointer star change owners. A trusted void byte copy
  contributes bounds, not a word width. Re-spell an entire address-only byte
  array as unsigned words only with uniform `element_bytes`, exact capacity
  and immediate pointer erasure at every use. The same rule covers an
  unsigned first scalar plus a named byte tail when the tail has **no**
  independent use. Do not discard that tail. Never change the stride of an
  indexed or observed array. A missing body, capture, unknown call contract,
  overrun or misaligned displacement keeps the original guarantee.
- Account for the accesses in **both generated C functions**, not just the
  machine's tolerance of unaligned loads. Check widths, displacements and
  strides. A cast to a wider pointer can promise more alignment even with
  `-fno-strict-aliasing`. The checked indexed borrower uses the writers'
  exact-width byte copies; never narrow a transaction or move a guarded read.
  Verify the borrower independently of view order. Ordered, observed, special
  or unproven accesses are not candidates for that substitution. Exercise
  `SourceFrameSuffix.*`, `SourceFrameAlignment.*`, `NeverDWorkerStackFrame`,
  `NeverDWorkerCLIStackFrame` and `NeverDGuiLibraryView`.
- If these proofs fail, retain the C `struct`, alignment, `frame.member`
  accesses and offsets. Examples include a typed pointer escape, arithmetic
  before pointer erasure, mixed-width value uses, indexing a named tail,
  user names, or a jump bypassing pointer initialization. For an unresolved base
  use, keep the original fields and all their bytes. Necessary padding may
  share the previous declaration's line; it must still be valid C, not a
  comment or an approximation. Never shrink a record under a live offset.
- Compile the complete projected unit, with includes and normal folds
  expanded, as well as the original C for both backends. Full copy restores
  the source and therefore cannot test the projected spelling. A successful
  compile does not by itself prove layout or alias equivalence. Compare
  compiler layouts, alignment, array capacity, byte ranges behind passed
  addresses and the widths and offsets of loads/stores. Exercise writes
  through one view and reads through another on a synthetic fixture.
- Keep the shared edits in original UTF-8 byte coordinates. The workbench
  adapts these once in `tools/neverd-gui/LibraryCodeView.cpp` and
  `app/CodeView.cpp`. Work in original coordinates for mappings, names, edits,
  search and copying. Preserve the addressed bytes. Do not strip
  names by substring or rewrite strings, comments, user locals or other
  records. Leave ambiguous layouts intact.
- Never remove storage, change offsets or narrow an object in HighC, LLVMC,
  IR or stack recovery to make F5 shorter. Escaped addresses, aliasing,
  partial writes and live bytes still require proof on both routes. Inspect
  the full layout and exported C when judging a semantic fix. Machine codegen
  consumes LLVM IR, not the workbench text. The source replacement editor
  starts with the engine's original C, not the reading projection.
- Check `LibraryCodeViewTests` and `stackLayoutSwitchKeepsBothSourcesAndCursor`
  plus a real function with a frame and one without. Verify navigation, full
  copy/export and an off/on/off round trip. See the [GUI tests](../../../docs/testing.md).

## Settled C policy

Put the decision in one emitter helper and keep HighC/LLVMC consistent.

**Names**

- Unnamed image data: `g_<hex VA>` (`makeSyntheticGlobalName` in
  `lib/backend/c/CIdentifier.h`). Not IDA `byte_`/`dword_`/`qword_` — C
  already prints the type.
- Image objects are `extern` (they already live in the original image).
- Debug/`DataObjectSym`/symbol-table names win over `g_`.
- Ordinary `.rdata` scalar loads fold to immediates (`0xE0421001`). Volatile or
  atomic loads retain their access and use a declared image object.
- Functions without symbols stay `sub_<va>`. An export or image
  function symbol replaces that name when debug info does not
  (`ImageSymbolReplacesSynthesizedFunctionName`).

**Locals**

- Every C identifier that is assigned must be declared.
- HighC: collect `Var` and `Phi`; walk `__except`/`catch` bodies
  (`collectUsedVars` / `collectUsedVarsExpr`). Unused call results print as
  statements (`analyzeUnusedCallResults`); do not declare the dest.
- LLVMC: declare every instruction `writeInstruction` assigns, including
  unused non-calls (obfuscation junk arithmetic). Skip only void/token,
  inlined values, dead frame stores, and calls whose result is omitted.

**Windows EH**

- HighC: structured `SEHTry`/`CxxTry` as `__try`/`__except`/`__finally` and
  C++ `try`/`catch`. Filter as `name(GetExceptionInformation())`.
- LLVMC: goto-form plus recovered EH wraps. A single CatchSwitch uses that
  filter; a sibling CleanupPad+CatchSwitch nest `__try/__finally` inside
  `__except`. CatchSwitch/CatchPad/handler-only blocks print inside the
  matching `__except`/`__finally` (`LLVMCExceptWrapContainsHandlerBody`,
  `CorpusFuncLoadSehProbeLlvmcExceptContainsHandler`). A matched
  `llvm.seh.try.begin` / `try.end` pair per wrap prints the outer
  continuation between `__finally` and `__except`
  (`LLVMCNestedFinallyInsideExceptContainsBothBodies`). Analysis-only C++
  without pads is `try { } /* unwind cleanup */`. HighC structured regions
  remain the readable target.

**ABI / calls**

- Win64 integer/pointer args: `rcx, rdx, r8, r9`, not SysV.
- Compact unused HighC params only when unused count ≥ 4 (do not drop
  `identity(values, 0)`).
- x86 `call dword ptr [IAT]` is an import, not `call eax`.
- Integer wrapping casts stay on values; `HighCIntegerWidths` needs them.
  An ordinary call left as an `ExprStmt` after dropping its dead destination
  is a statement, not a read of the return register. Use `callStatementText`;
  `HighCResultNames.OnlyAReadWidensTheCallResult` checks both cases.

## Linux kernel reprojection

- Check the argument just before the first stack word even when the
  callee never reads that register. Compare the **ordered** arguments
  at the call, not just the final result. For direct amd64 calls verify
  the linked symbol, fixed scalar BTF declaration, stack extent and
  reaching setup on every edge. Test the isolated caller and the pair;
  a variadic declaration, alias or missing write must not authorize a
  register read. See `ExplicitRegisterBeforeAConfirmedStackTail`.

- Compare the linked ELF and the matching source before inferring a
  pointer role. Move code and data independently in two layouts. Compare
  actual named objects, relocations and byte offsets. One object's end
  can equal another's start in the input but not the relinked output.
  An FS/GS cursor and a flat address can also have identical bits.
- Bind `neverd.image-code` at the stated slot to the real linked target.
  Do not synthesize it as the start of a nearby function plus an offset.
  A weak assembly label is not necessarily a function. Verify initial
  fields before executing calls; read name bytes and callback fields
  separately in mixed records.
- Exercise HighC, LLVMC and LLVMC-O0, each recompiled at O0 and O2.
  Check access width and ordered reads and writes, not just final bytes:
  two mask decisions can share one load and a nested counter can return
  to its original value after two observable writes. Record stopping at
  a real callback separately from a complete return. Missing bindings
  or an exhausted runner are not successful executions.

## How to change it

1. Dump the actual C (`neverd export --format decompile --func 0x...` for
   HighC, add `--llvm` for LLVM-to-C, or `neverd decompile --llvm --func 0x...`)
   and diff against the MSVC source. Do not argue from memory of an earlier dump.
2. Own the rule in one layer (loader/ABI/HighIR/emitter). Do not paper over
   a wrong lift with a C special case.
3. Add a regression next to the owner:
   - HighC: `unittests/lift/core/HighCPointerAddressTests.cpp`
   - LLVMC: same file `LLVMCPointerAddresses.*` and
     `unittests/lift/eh/COFFExceptionIRTests.cpp`
   - EH pipeline: `COFFExceptionIR.*`
4. Run the smallest disproof from `build-release`:

```bash
cmake --build build-release --target NeverDLiftTests NeverDHighCStoreForwardingTests -j
./bin/NeverDLiftTests --gtest_filter='HighCPointerAddresses.*:LLVMCPointerAddresses.*:COFFExceptionIR.*'
./bin/NeverDHighCStoreForwardingTests
```

`NeverDHighCStoreForwardingTests` is 17/17. A later slot that stays in
memory cannot drop a producer whose load was not substituted; accepted
slots nest already-forwarded values so `arg0` remains visible. Do not
treat a green `NeverDLiftTests` filter as the only store-forwarding check.

Code owners: HighC `lib/backend/c/HighC/`, LLVMC `lib/backend/c/LLVMC/`,
shared identifiers `lib/backend/c/CIdentifier.h`.

## Remaining work

Read [remaining-work.md](references/remaining-work.md) before starting an
x64 exe pass. Update that file when a gap is closed or a new one is proven.
