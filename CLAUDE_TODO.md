# CLAUDE_TODO

Open work left by the jump-table, DWARF and CI campaign, as of 2026-11-29
(dev at `9a3c03a644`). Items are ordered by what to do next.

## 1. Next action: CI on the current dev head

- CI run `46210617644` was dispatched on `6a5e5b3ee8` and was still running
  when this was written. It covers the DWARF-path fixes `a54c0b3c53` and
  `8f1bb016a4`, the outlined caller-frame fix `218e0c9072` (section 4), the
  interpreter return-word fix `86623fc348` and `6a40c168a7`, the LLVM C
  verification fixes `14a742416c` and `779218e5e2`, and the LLVM C assembly
  and vector series `f5b2936777`..`3073bf0bc3`; each commit message has the
  details. Its source provenance check failed on CI runner paths in the
  code64 prefix fault evidence, fixed since by `150b5436a3` and `e50521754b`.
- When it ends, read its results and dispatch once more on the dev head, which
  adds:
  - `31f46a1af8` and `ad421d7e4a`: the LLVM emitter keeps one index view per
    emitted function and returns a verified pointer run's mirror at once.
    LLVM C CPU over the 543 corpus images with identical output fell from
    2244 s to 1804 s, and Go 1.16's darwin-arm64 probe prints the same C in
    824 s where it took 2983 s.
  - `09a7a9f265`: an x64 C++ try ends where its catch continuation begins, so
    the MSVC and clang-cl FH3 /O2 probes return the slot the catch wrote
    instead of a temporary nothing sets.
  - `041f598a34`: FH4 catch continuations run in their parent's frame (the FH4 /O2
    probes had invented parameters and a store past the end of the frame),
    and every continuation prints: no return is synthesized after a try that
    never completes, a continuation away from its try keeps a label and its
    code, and if/else structuring keeps the code after a throw.
  - `665485f61d`: a try in a function built for synchronous exceptions ends at its
    continuation when nothing after it calls, so the C++ probes' catch
    funclets that rethrow print a structured try again.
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
- Compile the rendered C. clang `-fsyntax-only` with `-Wuninitialized
  -Wsometimes-uninitialized` (Windows outputs against MinGW headers with
  `-fasm-blocks`, `__try`/`__except` approximated as `if`/`else if` and
  `__ud2()` as a trap) both finds C that does not compile and flags locals
  read where some path leaves them unset; a read a `v_known ?` flag guards is
  the fail-closed form and does not count. It found the `return v4;` after
  the C++ probes' tries (fixed by `041f598a34`) and the faults `118bf2248a`,
  `a4066f0a6f`, `019b495052`, `d076e202e8` (an undeclared `v27`: clang-cl's
  i386 self-linked fs:[0] frames), `0de4cde0b6` (void SEH filters),
  `fe4c4c0888` (D's `clone` stub), `7d6274026a` (MinGW's `(...)` FARPROC),
  `3f80d4533e` (gawk's `re_syntax_options`) and `cac145665f`/`f893aa6595`
  (gawk's sscanf stub) fixed; the DCE half of `0de4cde0b6` also corrected the
  returned value of 35 images' functions whose newest return-register write
  sat two blocks above the return (Ada's `return 3`, Rust's `write_fmt`
  error, Go's `internal/abi.Name.Name` pointer), and `9a3c03a644` keeps the
  code after gawk's own `err` calls in HighC and LLVM C. Of the 608 images,
  538 outputs compile; 63 of the 70 others are the check's environment.
  Windows ARM outputs compile against the x86-64
  MinGW headers with `--target=aarch64-w64-windows-gnu` or
  `thumbv7-w64-windows-gnu` (`-isystem` the x86-64 include directory; select
  those targets only for ARM images). What still
  does not compile, by first error:
  - A call casts its argument to the pointer type the callee's DWARF
    parameter has, a C++ class (`(CxxEhSharedError*)`, `(CleanupCounter*)`),
    while nothing declares the record (MinGW C++ probes and
    `libcxx_eh_shared`, o0 and o2).
  - An Itanium try's body code still lands after its region (the region now
    prints empty there, with no jump; `019b495052`): the clang -O0 C++
    probes' `cxx_eh_probe_return_from_try`.
  - A record member named like an object macro a header the unit includes
    defines: Go's `runtime.sigactiont.sa_handler` against <signal.h>'s
    `#define sa_handler __sigaction_handler.sa_handler` (Go cgo1, 1 image).
    `errno`, `h_errno`, `st_atime`, `linux` and the `si_*` fields are the same
    kind; members need renaming against a table of such macros per header.
  - A register-pair result merged with integers: bash's `imaxdiv_t` local
    that integers are assigned to; gawk's `__int128` local assigned a
    `struct nd_record_r2_u64_d_e` call result; sqlite's `expr.o` casting a
    two-register record to `int64_t` in a return (read its low member).
  The rest are the check's environment: 32 missing headers (macOS), 13 Darwin
  records compiled for Linux, 12 `_setjmp3` (MinGW declares it with two
  parameters, MSVC variadic) and 6 armv7 Linux units read against x86-64
  glibc headers (no armhf ones are installed).
- MSVC's ARM32 `xframe_eh_dll` SEH filters (4 images) return a placeholder:
  the filter sets r0 to EXCEPTION_EXECUTE_HANDLER and calls a counter that
  leaves r0 alone, and only x64 summarizes which registers a callee writes
  (`computeCallRegisterEffects`), so the value after the call is unknown.
- A System V variadic call's arguments past the registers reach MedIR only
  where a format describes them: a routine with no summary gets them from
  HighC's setup collector, but MedIR's binding (`VariadicFrom`) covers the
  argument registers alone.
- gawk defines its own `error(const char *, ...)` and
  `err(bool, const char *, const char *, va_list)`, which take glibc's
  prototypes by name: `error_84C20(int32_t __status, ...)` passes a
  truncated pointer as `err`'s message. The body's `va_start` (`gp_offset`
  8, one named parameter) contradicts the three fixed parameters; a
  declaration the body contradicts should not bind. `fe4c4c0888` made `clone`
  a known routine, so a program's own C function named `clone` now takes
  libc's return type and a function-pointer first parameter the same way;
  treat it as the second case. A restricted (`--func`) run that omits the
  program's `err` also declares the call's target as libc's `_Noreturn err`.
- `f893aa6595`'s two restrictions, that a stub's routine name must be one C
  can call as it is (Darwin's `fdopendir$INODE64` is not) and that a listed
  routine (`calloc`) stays the header's to declare, have no failing test:
  the default-route A/B caught both regressions (Go 1.26.5 darwin-amd64,
  MinGW and Darwin C probes). A writer test needs the CLI's header-library
  debug context (`loadDebugInfo`'s `Context`) passed to `Pipeline().run` and
  `emit`; such a helper would serve the other writer tests too.
- Cosmetic: a label on a statement the writer hides prints a lone `;` after
  it even where another statement follows (two D probe images); a return
  whose value is a placeholder declares an unused `v0`; integer objects a
  header declares (`re_syntax_options`) are read through byte casts,
  `*(int64_t *)(&((unsigned char *)&re_syntax_options)[0])`.
- x86 `ud2` ends a path in the CFG (`X86Lifter::isFunctionTerminator`, not
  resumable), but `intrinsicNeverReturns` leaves it out, so a function whose
  every path ends in `ud2` is not proven not to return. Rust's panic stubs
  under `panic=abort` are such functions (`sub_140015E20` in the x86-64
  windows-msvc abort o2 probe), and their callers print dead code after the
  call: `sub_140016A14` returns `var_m20`, which only the callee's result
  write would set. Adding `Ud0`/`Ud1`/`Ud2` there would match the lifter, but
  a Linux kernel `WARN` resumes after its `ud2` (listed in `__bug_table`);
  read that table first so such a `ud2` falls through.
- clang-cl i386 C++ probes (`cxx_eh_probe-clang-cl-x86-native-*-o2`): the
  catch handlers printed inside their parent read an incoming register that
  has no definition (`__builtin_trap(), 0 /* incoming register has no
  definition ... */`); they run with the parent's EBP, which the runtime
  restores.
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
- LLVM C on Go 1.16's darwin-arm64 probe takes 824 s since `ad421d7e4a`
  (2983 s before); what is left is spread over the emitter, with no single
  hot spot.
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
- 15 functions of the 608 corpus, census and coverage images still read a
  temporary that nothing assigns (144 before the printer fix, 31 before
  `09a7a9f265`): gawk (8), `xcpt4` on ARM32 (4: call arguments `t12_3` and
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
