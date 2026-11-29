# CLAUDE_TODO

Open work left by the jump-table, DWARF and CI campaign, as of 2026-11-28
(dev at `3073bf0bc3`). Items are ordered by what to do next.

## 1. Next action: CI on the current dev head

- CI run `46172069857` was dispatched on `088cf78d1f` and was running when
  this was written; its repository checks passed. It is the first run to
  cover `184d0b09d9` and `1bad7c4d9e` (section 2) and two DWARF-path fixes:
  - `a54c0b3c53`: a call argument typed by its callee's declaration prints
    the frame address its variable names (`placeVarText`), as every other
    use does. It passed a local that nothing assigns: Go's
    `internal_strconv_FormatInt` handed `formatBase10` an unassigned `t16_18`
    for the buffer it had just zeroed.
  - `8f1bb016a4`: a line-tables-only DWARF unit (Rust's `-Cdebuginfo=1`
    standard library, `-gline-tables-only`, `-g1`) states no signature, so its
    functions no longer read as `void f(void)`. The 16 Linux Rust probes fell
    from 87972 to 30206 unknown markers, and every function the change
    touches renders as it does without DWARF, apart from identifier
    spellings.
- When it ends, dispatch once more on the dev head, which adds `218e0c9072` (the
  outlined caller-frame fix, section 4), `86623fc348` and `6a40c168a7` (the
  interpreter return-word fix below), and two LLVM C fixes:
  - `14a742416c`: the integer-slice pass gave a switch join two values for
    one predecessor block; the projection failed verification and 11 corpus
    whole-image LLVM C units printed nothing (all Linux Rust x86-64 probes,
    two Windows Rust DLLs, an LDC D program).
  - `779218e5e2`: a definition whose IR fails verification is left out and
    named, as one whose C throws is; the C API no longer ignores a failed
    emission and prints an empty unit.
- It also adds six LLVM C commits, `f5b2936777`..`3073bf0bc3`: Go's
  goroutine and closure registers read as HighC reads them (`f5b2936777`),
  INVPCID as `_invpcid` with its target feature in both routes
  (`ef7cf14db4`), x86 assembly an MSVC block would print without its
  operands refused (`c878b559ae`), a body whose vectors C cannot write left
  out alone (`d01feed7bf`), AES-NI as the header intrinsics (`b41558663a`),
  and RDRAND/RDSEED into their record fields (`3073bf0bc3`). The 17 amd64 Go
  programs of the corpus print complete LLVM C units where they printed
  nothing.
- The three `NeverDLiftTests` cases that failed on dev since `2f84583e1b`
  (Win64 open-call spellings) pass again since `5fddca2186` (#2779); the
  next run should show only `XCPT4` x3 and the native paging pair failing on
  Linux.
- The run before it, `46127034325` on `9132922fa5`, was the first to cover
  the own-label table work (`f63f4f96f2`, `aa4e382e91`, `b8180a4371`,
  `ccc4482612`, `bdb0414213`; section 5): Linux failed 5 of 56166
  (`XCPT4` x3 and the native-CPU
  `PagingModes/X86PagingNativeTest.OriginalInstructionsMatchPagingFaultsAndCommit/1`
  and `/2`), macOS ran out of runner disk (`ld: write() failed, errno=28`)
  again, and Windows hit the 6 h cap. `46089267845` on `e0f1a7d18a` was the
  first whose Linux job finished within 6 h (11 of 56149 failed, since fixed
  or known), and `46121670615` stopped in the repository checks.
- `86623fc348`: #2662 proved the domain of a live native return word on every edge,
  also after a write that may alias the word without a separation proof, and
  carried the mixture to the RET as seven partially zeroed return addresses.
  `InterpreterMachineRegionSourceTest.BoundedCopyDiscoversPointerAndCountContexts`
  then dispatched to them instead of refining, and failed on the context
  limit; it passes again, with #2662's own test.
- Dispatch with:
  `git push -f origin <head>:refs/heads/ci/return-contracts`, then
  `gh workflow run ci.yml --repo NeverSight/NeverD --ref ci/return-contracts -f use_prebuilt_llvm=true`.
  Run one CI at a time and do not cancel a running one.
- The Lift and Semantic suites do not run the separate unittest binaries.
  Before pushing a change to a pass, also build and run every binary whose
  tests exercise it; `bdb0414213` fixed a case missed that way.
- Find a Windows build error with
  `gh api repos/NeverSight/NeverD/actions/jobs/<job>/logs | grep -E 'FAILED:|error C[0-9]+'`.
  The build runs with `-k 20`, so the step fails only at its end, about 2 h 40 min
  in.
- Never forward `__VA_ARGS__` into another function-like macro that takes more
  than one parameter, and never use `__builtin_*_overflow`: MSVC rejects both.

## 2. Jump tables: unresolved dispatches left

After `1bad7c4d9e` the coverage set (545 items) has 276 unresolved indirect jumps
(`indirect targets not proved` outside a dispatch's default arm): 260
AArch64 and 16 x86-64 Linux Rust. The census (9 binaries) has 3, all in
pcre2.

### 2.1 AArch64 compact tables (260 jumps)

- Shape (LLVM, mostly Rust `match` on an enum discriminant):
  `adrp+add` table base, `adr` anchor label, `ldrb`/`ldrh wN, [base, idx(, lsl #1)]`,
  `add xT, anchor, wN, lsl #2`, `br xT`. Some are guarded (`cmp wI, #K; b.hi`)
  with the base hoisted into a callee-saved register (miniz `decompress`
  0x34794 and 0x580C in the aarch64 Rust probes); most are unguarded.
- LowIR lifts the register-offset byte/halfword load as `INTRINSIC 0x5DD`
  (inputs: base, index, instruction encoding), not as `LOAD`, so
  `recoverOwnLabelTableBranches` (x86-64 only today) cannot read it yet.
- Open design question: every 4-byte-aligned address is an instruction start
  on AArch64, so the x86-64 linear-sweep check that ends an over-read table
  gives nothing. An unguarded byte table has no natural end, and reading past
  it adds dead edges into the function. Options: dispatch only guarded tables,
  capped by the guard bound (sound and precise), or accept dead edges for
  unguarded ones. A dispatch would compare the zero-extended slot with
  `(label - anchor) >> 2`.
- A disassembly survey of the 260 finds a compare-and-branch guard before
  the dispatch for at most about 40 (8 with the base hoisted out of a loop);
  the rest are unguarded enum dispatches (Rust `match`, MSVC ARM64 switches),
  so guarded-only tables would leave most of them unresolved.
- A bound for unguarded tables with almost no dead edges: code names each
  table's start (`adrp+add`), so the next address the code names in the same
  section ends the table, as `dispatchUnprovedBranchesByValue` already does
  for exact-field tables (`Anchors`). Alignment padding before the next
  object reads as zero, which names the anchor label itself. It needs the
  `adrp+add` targets of the whole image; no loader record lists them for a
  position-independent AArch64 image.

### 2.2 Lost-validated tables (pcre2 0x61BDF, 0x61C0C, 0x61D07; Rust x2 per image)

- These jumps published a validated table and lost it in final revalidation,
  so `recoverOwnLabelTableBranches` skips them
  (`LostValidatedJumpTableBranches`). They are all 16 x86-64 Rust jumps left
  (0x16A27 and 0x16BA4 in `rust_eh_probe-x86_64-unknown-linux-gnu-abort-o2`,
  the same pair at other addresses in the other seven images).
- Letting them dispatch by value resolves all of pcre2 (16 dispatches, 0
  unresolved) but breaks
  `JTE_X86_64.SecondMachineBehindAnOpenEntryDispatchStaysUnreachable`, the
  TwoTable cascade test: an entry dispatch that can never close must not make
  the second machine reachable (the leading run reads into the adjacent
  table). It was reverted; this needs a decision, or a resolver fix for why
  the validation is lost.

### 2.3 Absolute 8-byte tables

- The two Go 1.20/1.21 linux-amd64 jumps the coverage set had were no
  dispatch: Go indexes its absolute table with a constant after inlining
  (`mov $5, %ecx; lea table(%rip), %rdx; jmp *(%rdx,%rcx,8)`). `1bad7c4d9e` resolves
  them through exact branch recovery, which now reads the stored address in
  an image that runs at its link address (`readImmutableBranchScalar`).
- No unguarded absolute-table dispatch is left in the corpus. One would need
  the own-label machinery for 8-byte absolute slots (selector: the jump
  value; case keys: the labels' addresses), a non-PIE fixture, and a
  kept-register set that follows Go's ABIInternal instead of System V: Go
  passes integer arguments in RAX, RBX, RCX, RDI, RSI and R8-R11 and keeps
  `g` in R14, so the System V list would drop real Go labels that read
  `%rbx` or `%r14`.

### 2.4 Observation: a case that saves a kept register itself

- A shrink-wrapped prologue inside one case (`push %rbx` after the dispatch)
  reads a kept register before writing it, so unless every label does the
  same, that case loses its edge and traps. A temporary probe that reported
  every dropped edge found none in the corpus, census or coverage set: the
  only register drops were gimli's, now kept. LLVM does not shrink-wrap for
  Windows CFI, and on System V it rarely moves a save below a table dispatch.

## 3. Decisions waiting on the maintainer

- AArch64 compact tables: guarded-only, or also unguarded ones with dead edges
  (2.1).
- Lost-validated tables: keep opaque, or dispatch by value (2.2).
- Undescribed callee arguments: an undescribed external callee gets no
  trailing argument registers that no path set (`936bbbb654`), so
  `ext_real(p, q)` in `krpass.c` renders as `ext_real()`. In newly decoded
  code, registers set on only some paths still become guarded arguments
  (`v_known ? v : trap`); sqlite `parse.o` gained 371 such markers when its
  parser was decoded. gimli `FileEntry::clone` now shows the same guard where
  it stores an unused payload from `%r15` and `%r11`.
- CI infrastructure: Linux and Windows jobs hit GitHub's 6 h job cap before
  the main test profile finishes, and the macOS runner runs out of disk
  (`ld: write() failed, errno=28`) while linking the test binaries.
- Known failures kept as decided earlier: `XCPT4` x3 (documented
  import-binding rule). The `a64cgo0` round trips pass since #2705.

## 4. Wrong code found by the never-assigned-local scan, not fixed yet

A scan of rendered C for locals that a function declares and reads but never
assigns (not counting `eh_exception` and `eh_selector`, which the unwinder
hands over, nor reads that a `v_known ?` flag guards) found these. The
printer fix (`placeVarText`) cleared every temporary of that kind that a
typed call argument printed.

- AArch64 machine-outlined functions read their caller's frame through an
  x29 they never set. `218e0c9072` keeps `frameDisplacement`'s frame-pointer rule
  to EH clause bodies wherever the EH runtime calls no funclets (Itanium,
  compact unwind, ARM EHABI, Go), so `OUTLINED_FUNCTION_52`'s
  `ldur w0, [x29, #-0xa8]` fails closed instead of reading a `var_mA8` that
  nothing assigns, and GCC's cold parts lose a store no instruction makes.
  Left: functions whose prologue the outliner moved into a helper that sets
  x29 (`Cache::with_global` calls `OUTLINED_FUNCTION_39`, which runs
  `mov x29, sp`) now fail closed on 8 reads each where the old names were
  0x60 bytes off. Modeling the helper's write to x29 as part of the call
  would give them their real slots.
- MSVC C++ EH, analysis-only rendering: after `_CxxThrowException` the catch
  continuation's return value prints as a temporary nothing assigns
  (`uint32_t t39; ... return t39;` in `cxx_eh_probe` fh3/fh4 o2 at
  `0x140001100`). The value comes from the catch funclet, which the
  rendering does not model; it should fail closed.
- Go: stack slots read before any write, `var_N` (the incoming stack
  argument area) and `var_mN` (results a callee writes into the caller's
  outgoing area), in about 40 functions of each Go image (41 in
  `eh_probe-go1.26.5-linux-amd64-exe-cgo0-symtab-opt`). Go's stack results
  are the open part of the Go call contract work.
- LLVM C: a global whose initializer holds a code address inside a
  function (`blockaddress`) fails the whole unit; the writer leaves out
  only a function whose body holds one. Go 1.26's linux-amd64 PIE probe
  (`runtime.itabInit`) prints nothing for it. A unit could declare such a
  global and name it, as it does a left-out function.
- LLVM C takes more than 20 minutes on Go 1.16's darwin-arm64 probe (it hit
  the 1200 s limit before and after the series above); profile it.
- x86 renderers on hand-written LLVM: an `rdssp` assembly no owner wrote
  ends the process (`report_fatal_error("unowned shadow stack read C
  projection")`), and a system instruction with a mismatched contract
  throws before the writer's per-function isolation. The LLVM emitter's own
  IR reaches neither.
- LLVM C whole-image units of the Linux Rust x86-64 probes print again
  (`14a742416c`: the cause was a PHI the integer-slice pass broke, not the
  stale-address refusals). Each still leaves out about 30 functions the
  LLVM emitter refuses: "ambiguous reachable read-only table-base
  address", "read-only table address ... has an unproved runtime offset",
  "relocatable code-address value ...".
- After the printer fix, 31 functions of the 608 corpus, census and
  coverage images still read a temporary that nothing assigns (144 before
  it): the MSVC x64 C++ EH probes' catch continuations (16, the `return t39`
  above), gawk (8), `xcpt4` on ARM32 (4: call arguments `t12_3` and
  `t12_10`) and on clang-cl AArch64 (2: `v268 = t20_18`), and pcre2's
  `0x860` (1). Count them with comments stripped as well as strings: the
  exception comment's `encoding=x64-unwind-v1` read as a use of `v1` and
  once inflated the count to 178. The gawk case at `0x20FE6` is no wrong
  code: `writeStmts` drops the reload after a
  call the whole image proves never returns (`sub_84D00`, gawk's fatal
  error), and the `if` after it prints only because its body holds a label
  other paths jump to, so its condition, which reads the reload, is never
  evaluated. Printing such a condition-only path as dead would make it
  read clean; the others still need a cause each.

## 5. Reference: dispatch by value through own-label tables

- `CFGBuilder::recoverOwnLabelTableBranches`
  (`lib/ir/low/jumptable/JumpTableResolverInterior.cpp`) runs once after the
  resolver's fixed point; the resolver is not run again, because that would
  retry proofs whose evidence ran out and drop their incompleteness markers.
- `TableReadState` evaluates a jump's single-predecessor chain
  (`kMaxOwnLabelTableReadBlocks`), seeded by `blockEntryConstants` (forward
  constant propagation of whole registers; a call keeps only what
  `TargetRegInfo::isCallPreserved` keeps under the image's `abiFormat()`, so
  Win64 also keeps `%rsi` and `%rdi`). It finds
  `target = base + sext(load32(base + 4 * i))` in a read-only, non-executable
  section.
- Labels are the leading slots that are linear-sweep instruction starts and
  `isOwnedInteriorTarget`. Rounds continue up to `kMaxOwnLabelTableRounds`;
  after each round every dispatch is re-read on the grown graph and withdrawn
  for good if its table read changed.
- `dispatchUnprovedBranchesByValue` keeps an edge only where every kept
  register the label's code reads before writing was written on every path
  to the jump. A table jump whose every label fails that test keeps its whole
  table, and the registers it read stop counting for the function's table
  jumps (`Own`).
- Exact branch recovery (`CFGBuilder::recoverScalarConstantBranches`) reads
  immutable words through `readImmutableBranchScalar`: in an image that runs
  at its link address it also returns a stored address, since the walk only
  follows values to code. The immutable readers treat
  `BinaryImage::IndirectFunctionSlots` as loader fixups (`184d0b09d9`).
- The selector is the slot's `LOAD` (`OwnLabelTableReads`); case keys are
  `(int32)(label - base)`. That keeps the comparison correct in the recompiled
  program, where the table's address differs. The LLVM `emitValueDispatch`
  takes the selector from the switch selector plan when it is not the jump's
  own value; HighC already did.
- Tests: `JTE_X86_64.AnUnboundedOwnLabelTableDispatchesByValue`
  (`unittests/lift/x86_64/test_jumptable_own_label_dispatch.s`, including
  `jt_own_join`), `JTE_X86_64.AConstantIndexIntoAFixedImageTableBranchesToItsLabel`
  (`test_jumptable_fixed_constant_index.s`, linked as a static executable),
  `ImmutableScalar.IndirectFunctionSlotsHoldWhatTheResolverReturns`,
  `ImmutableScalar.AFixedImageKeepsTheAddressesItStoresForBranches`,
  `JTE_X86_64.AWin64OwnLabelDispatchKeepsRsiAndRdi`
  (`test_jumptable_own_label_win64.s`, a COFF object, so the test hands the
  builder the function entries the way the lift pipeline does), and the round
  trips `x64swx_enumbyte{0,3,5}` and `x64swx_enumload` in
  `NeverDSwitchXformTests`.
