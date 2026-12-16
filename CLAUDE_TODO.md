# CLAUDE_TODO

Open work left by the jump-table, DWARF and CI campaign, as of 2026-11-30.
Items are ordered by what to do next.

## 1. Next action: CI on the current dev head

- CI run `47754065675` (on `973d367992`, dispatched 2026-12-07 05:08 UTC)
  was still in its three build-and-test jobs at 08:00 UTC. When it ends,
  read its failures, then dispatch on the dev head, which now carries the
  LLVM C fixes from `60057ecac4` to `3b966c77fd`.
- CI run `47667391986` (on `0381743778`, 2026-12-06): macOS ran every
  selected test (79,039 passed, none failed), then failed
  `check_capabilities.py` on the 64 MiB CTest inventory limit that
  `9a74a477d1` raised. Linux was cancelled in its test profile and Windows
  in its build, both at the six-hour job limit. `1a32dbcd90` fixed the
  Capstone link failure of `47646343996`. Dispatch once more on the dev head.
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

- LLVM route, indirect-call targets that merge a function entry or null
  with a word loaded at run time (12-10): zlib `inflateInit2_` /
  `deflateInit2_` call `strm->zalloc` or `zcalloc` (`ZALLOC` after
  `if (!strm->zalloc) strm->zalloc = zcalloc`); DMD `runModuleFuncs`
  lambdas call `getfp(m)` only when it is not null (the guard reaches the
  call through a flag PHI that `valueHasNonNullIndirectCallGuards` does not
  read); Rust Windows lazy function-pointer slots call `slot ? slot :
  fallback`, where the slot holds a relocated code address. Each arm is
  built on its own edge, as at ordinary value sinks since `31563ab0ae`,
  but call targets still require every arm callable. Relaxing the zlib
  shape alone emits 3 more functions.
- Guarded calls through a read-only, unrelocated null slot (12-10): MSVC
  ARM `dllmain_dispatch` tests `_pRawDllMain` (a const null in `.rdata`)
  before calling it; accepting such slots in the guarded nullable rule
  emits 8 more functions in six ARM DLLs, but
  `ACallThroughAHookNeedsNoGuard` and
  `NullableRecordCallsAuditEverySelectedSlotAndEveryCallGuard` require
  read-only null slots to refuse.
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
  ARM's 64-bit divmod helpers leave their remainder in R3:R2
  (`modelArmDivModCalls`), so a clang Thumb Lua's `str_rep` passes R3:R2,
  set on one way into its error path and not on the other, to the
  variadic `luaL_error` as guarded arguments, which trap on that path.
  The fixed-arity some-way rule (a call that loads no vector count stops at
  the first register some way leaves holding a call's leftover) covers
  integer registers only. The same rule for vector registers is unsafe as
  it stands: XMM0 is also the floating return register, and an undescribed
  callee's float result need not be modeled as the call's output, so
  `f(c ? g() : 1.0)` would lose its argument (liblzma
  `lzma_index_iter_init` gets XMM0/XMM1 trap arguments on the LLVM route).
- Decided (12-04): unknown values that only fill bytes no one reads take an
  arbitrary instance (0) on the ways that leave them unset, and only where
  that is proven; every other partially set value keeps its trap. Plan:
  a store of a register the code never set on a way stores what the
  compiler held undefined there, so zero refines it, but only where "never
  set" is exact. It is not for an argument register's entry value a missed
  parameter explains (lua's `%d`), a callee's second result the return
  contract does not model (arm64 `u8_value` leaves its payload in X1), a
  register GCC's -fipa-ra keeps across a callee that never writes it, R10
  (a nested function's static chain), or AL in a variadic function. First
  step: what a call to an import whose known prototype returns nothing in
  that register leaves there, stored and never otherwise read. HighIR must
  carry each unset arm's origin (MedToHigh's `findCallClobber`) to the
  writer, which today names every deferred unknown alike; HighExpr has no
  field for it, so it changes HighIR.h. Later: register
  pairs passed by value whose callee reads the payload only past a test of
  the tag (the dual of `proveUnsetRecordFieldsUnread`), and stores proven
  padding by the variant the path stores (DWARF variant parts). Survey of the
  Linux x86-64 Rust probes: 1,355 placeholders, 276 at stores, 718 at call
  arguments, 72 at returns.
  Original question: Rust copies an enum's
  payload whole after a jump table that loads only the chosen variant's
  bytes (`OnceCell::try_init` clones `Lines`, shifting R9 to R11 into one
  word), so the other variants' bytes come from registers no way set, and
  HighC traps on them (`v17_known ? v17 : __builtin_trap()`) where the
  program stores padding. Some of the 150 to 190 placeholders of each
  x86-64 Rust image are of this kind; most are values a way leaves unset
  that only the ways setting them read (a pointer stored through, a flag
  tested), and the extra arguments of `dyn` calls. Keep trapping, or let a
  value that only flows into stored data take an arbitrary instance (0) on
  the ways that leave it unset?
- CI infrastructure: Linux and Windows jobs hit GitHub's 6 h job cap before
  the main test profile finishes, and the macOS runner runs out of disk
  (`ld: write() failed, errno=28`) while linking the test binaries.
- 32-bit ARM SEH callbacks printed alone read their parent's registers as
  unknown values (about 5,500 placeholders in the 30 MSVC ARM images; the
  parent's clause already prints each callback's work with those values).
  Keep printing them so, or leave out of the whole-unit view a callback
  every parent prints inside its clause and nothing else calls, as the
  single-function view of a parent already does?
- Windows CI (47321527882, dev 1e9ebffe7c) fails
  `CallStackRange.OverflowAndUnrepresentableArgumentCountsFailClosed`
  mutation 4 only ("address fits, but the final byte of its load does
  not"): the MSVC build reports no unknown stack read. Mutations 0 to 3,
  which need the same `llvm::AddOverflow` in `StackValue::shifted`, pass
  there, and LLVM's fallback for compilers without
  `__builtin_add_overflow` is correct; reading `ReadRange` and the load's
  `HandedBack` test did not show why. Needs a Windows run that prints the
  load's address range. Linux CI also fails two
  `PagingModes/X86PagingNativeTest` cases on the runner's paging setup
  (`OriginalInstructionsMatchPagingFaultsAndCommit` /1 to /4, varying by
  run): the reserved-bit guest stays at rip=0x1000 until the 20 s bound
  (errno=4): the runners report MAXPHYADDR 48 but their processors do
  not enforce bit 48, so no #PF arrives. Since 513805b102 the test skips
  the rows that set that bit and names it; confirm on the next CI run.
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
- SEH callbacks printed alone named their parent's frame slots as locals of
  their own: `frameDisplacement` took the r7, r11, x19 or x29 an ARM or
  AArch64 callback is entered with, its parent's, for its own frame, so 197
  reads in 10 MSVC images read a `var_N` nothing assigns, and stores to such
  slots vanished as dead (xcpt4's ARM filters lost the exception code their
  parent's `__except` arm reads). Now no slot of an out-of-line callback is
  named through a register it never sets, and an AArch64 callback reads its
  parent through x1, the frame pointer the runtime passes
  (`spellSEHCallbackFrames`): AArch64 placeholders 1,067 to 528, ARM 4,563
  to 5,475 (each a read the machine makes of the parent, now unknown).
  Left:
  - 32-bit ARM callbacks keep every read of their parent's registers
    unknown: MSVC's ARM callbacks never read r1, and the images import
    `__C_specific_handler`, so nothing in them says which frame the runtime
    passes there (Wine passes the entry stack pointer). See section 3.
  - The single-function view of an AArch64 callback (C API, GUI) prints those
    reads unknown: the spelling runs in the whole-unit emitter, where the
    parent and every caller are in the unit; the view would need the
    parent's HighIR and a reference scan of the image.
  - Untested guards: the several-parents check and the AArch64 gate in
    `spellSEHCallbackFrames`, and the image half of
    `collectOutOfLineSEHCallbacks` (`Opts.Image`, which only a view without
    the parent needs).
- A System V function whose one call is an indirect tail call through a
  pointer it loads from an argument register, and which writes no argument
  register, reads at entry what its callers set (`forwarderEntryReads` in
  the call-register solve, `LocalRegisterEffect::ForwardsArguments`):
  sqlite's `sqlite3PagerGet` (`jmpq *0x110(%rdi)`), `sqlite3OsRead` and 20
  more now take their prototypes' counts, where each took only the RDI it
  reads; `btreeGetPage` passes its flags on, its callers pass the ones they
  set, and `var_m48`, read unassigned after `sqlite3PagerGet`, is gone.
  Left:
  - A register a caller sets for its own use counts as set: every call of
    `sqlite3OsSleep` loads RDX for a conditional move into ESI
    (`xor edx,edx; cmovs esi,edx`), so it takes three where its prototype
    names two. The extra value is one the routine never reads; telling it
    apart would need the routine's own reads (the pointer's targets).
  - The evidence reads every forwarded register whole, so a function that
    reads a 32-bit argument itself and passes it on to a forwarder now takes
    it as 64 bits (`btreeGetPage`'s page number, `sqlite3WalReadFrame`'s
    `nOut`). The callers' write widths could narrow it.
  - A forwarder no call of the run reaches keeps the parameter it reads: a
    forwarder decompiled alone, unless the image's prepared call summaries
    hold its callers. A caller decompiled alone shows what its own call sets.
  - Forwarders that set an argument register (sqlite's `sqlite3OsOpen`
    masks its flags in ECX and drops `pFlagsOut`), call anything else, jump
    through a pointer read from a fixed address, or end in a call that is no
    tail call keep what they read; no forwarder passes floating-point or
    stack arguments on.
  - Untested guards: in `localRegisterEffect`'s forwarder shape, the
    partial-write (`LowWrites`) and other-call checks and the
    target-from-argument walk's refusals (a fixed-address target, a join);
    `forwarderEntryReads`'s skip of incomplete bodies; in the MedIR shape
    (`forwardsIndirectly`), the write, phi and second-call checks (later
    stages keep a non-forwarder's own setup either way), the import-stub
    exclusion and the x86-64/ELF/Go gate, and the same ELF/Go gate on
    `forwarderEntryReads` in the LowIR solve (no Mach-O image with such a
    forwarder is in the corpus).
- MSVC x86 C++ catch blocks lie in their parent's code and the runtime
  enters them with the parent's EBP (`_CallSettingFrame`). The decompile
  view rebuilds a frame whose native proof is incomplete in the analysis
  view, where `CFGBuilder::linkExceptionalSuccessors` links no exceptional
  edge of a registration frame, so the catch roots reached SSA as plain
  roots: their EBP printed as an incoming register with no definition and
  their argument pushes as stores to the parent's slots. A direct frame's
  FuncInfo catch entries are runtime roots there now
  (`RegistrationRoots::isCxxCatchEntry`): in the corpus list's nine
  changed `cxx_eh_probe` x86 builds, placeholders 389 to 282 (incoming
  registers 240 to 115; each catch's own stack pointer is an honest unknown
  now). Left:
  - Catch continuations are rooted in the analysis view now
    (`closeAnalysisCxxContinuations`): catch returns printed as `return`
    of an address 70 to 10 on the corpus list. Left:
    - clang-cl's x86 C++ frames (the 10 left) are not direct MSVC frames;
      their catches keep `return <address>;`.
    - A catch's own stack pointer prints as `__neverd_x86_callback_esp`
      now (placeholders 380 to 338 on the changed images). Left: the
      argument pushes of a call inside a catch print as stores through
      that pointer next to the call that takes them (a rethrow's
      `push 0; push 0` shows two stores before `_CxxThrowException(0,
      0)`), since stack slots off a callback's own stack are no outgoing
      argument slots of the function. Untested guards: a nested resume of
      a catch that binds no stack pointer (`hasRegistrationCallbackEntry`
      false), a catch two tries share, and a catch entry with an
      exceptional edge in this view.
    - Returning through the image's `__security_check_cookie`: done
      (the loader records checked cookie checks and their failure
      targets). Left: tail calls into other routines that never return
      keep their `return` (`rewriteAsTailCall`). Ending them all changed
      107 corpus images: libjq's `_Noreturn __int128 sub_94D3` became
      void, but return-contract inference then read the remaining
      returns alone (liblua `luaL_checkstack` turned `int64_t`, returning
      `lua_checkstack`'s result), and in libjq an indirect tail call
      beside one became an unproved indirect target. Fix those readers
      first. Untested guards: a failure `jmp rel8`, a failure target
      inside the check, a relocated failure `jmp`.
    - Untested guards: a return at a depth other than the catch's entry, a
      `ret imm16`, a continuation at a catch handler or outside the
      function's owned code, the parent writing the saved slot twice
      (`SavesOnce`), a catch reaching the parent's code, two catches
      reading one return differently, and the withdrawal of roots a later
      round no longer reads.
  - Unwind actions printed alone read their parent's frame through
    `__neverd_x86_callback_ebp` now. Left: clang-cl's actions (their
    frames are not direct, and the loader attributes their FuncInfo to the
    funclet before the parent: `cxx_eh_probe` clang-cl /O0 hangs the
    FuncInfo of `sub_4013A0` on the catch funclet at 0x401380 of the
    function before it). Untested guards: an action two frames share, an
    action of a frame that is not direct.
  - Untested guard: the no-predecessor check in `isCxxCatchEntry`.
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
  `3f80d4533e` (gawk's `re_syntax_options`) and `67f5dce04c`/`a2d8a69bc1`
  (gawk's sscanf stub) fixed; the DCE half of `0de4cde0b6` also corrected the
  returned value of 35 images' functions whose newest return-register write
  sat two blocks above the return (Ada's `return 3`, Rust's `write_fmt`
  error, Go's `internal/abi.Name.Name` pointer), and `9a3c03a644` keeps the
  code after gawk's own `err` calls in HighC and LLVM C. `cb57f42c32`
  stopped casting arguments of the special members GCC's MinGW C++ probes
  define (`CleanupCounter_ctor`) to the MSVC synthetic `this` record nothing
  declared. Of the 608 images, 541 outputs compile; 63 of the 67 others are
  the check's environment.
  Windows ARM outputs compile against the x86-64
  MinGW headers with `--target=aarch64-w64-windows-gnu` or
  `thumbv7-w64-windows-gnu` (`-isystem` the x86-64 include directory; select
  those targets only for ARM images). What still
  does not compile, by first error:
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
- A `double` function that returns, on one path, what an import call left
  in XMM0 prints that return as unknown since `6113026ba9` (it printed the
  double loaded before the call). The import
  hands its XMM0 back as the function's result, so binding the call's result
  as a double (as `promoteFloatCallResult` does for typed callees) would
  print `return ext();`.
- A caller that reads both fields of a `{RAX, XMM0}` record result (`cvttsd2si
  edx, xmm0; add eax, edx` after the call) is not decompiled: "HighC cannot
  read a slice across register return members", while the callee is declared
  `int64_t`.
- LLVM C passes an address to a defined function's integer parameter with no
  conversion (`CleanupCounter_ctor(&var_m1C, 1)` in the MinGW C++ probes):
  the compile check passes `-Wno-error=int-conversion`, so it is counted as
  compiling.
- Spurious parameters made most of bash's call-argument placeholders:
  alignment pushes (`RegisterStep::SlotRead`) and masked AND inputs
  (`maskedAndInputBytes`) took bash from 400 placeholders to 85; ANDs that
  HighIR's demanded bits now see through (`maybeNonzeroBits`) remove more.
  Survey what makes the rest (indirect-call arguments known on some paths
  only, SELECT arms) before the next rule. Two causes seen in bash:
  - an infeasible path: `sub_86360` (0x86360) enters its loop at 0x864fb
    from 0x863e8 with RBX zeroed, so `sub $1,%rbx; jle` always leaves
    before the `movsbl (%r9)` at 0x86504, but the entry-read summary has no
    path-sensitive constants and makes R8 and R9 parameters; callers then
    pass a trap (0x873E6, 0x8854B, 0x88167);
  - a C library prototype taken by name: bash's own `glob_pattern_p`
    (1 parameter) gets glibc's `(const char *, int)`, and its declared
    reads make ESI an argument it never reads. Callers with nothing in ESI
    now pass 0 for it instead of a trap, but the declaration still lists
    the flag; decide whether a name-matched declaration may add parameters
    a complete body never reads.
- Register records (x86-64 struct returns in RAX:RDX), after the
  forwarder, rewire and call-site work of 2026-11-30:
  - a call whose 8-byte RAX output is read where the callee's record has a
    4-byte EAX or 1-byte AL first field (D `(int, T*)` pairs, Rust
    `(bool, T)`) is left unremodeled by `materializeRecordCallSites`, since
    no field defines the wide read: its RDX read past the call's block stays
    what the call clobbered. Give such a call the field's low bytes for
    narrower views and leave only the wider read unknown (rustc-demangle's
    `print_sep_list`, a record since its fields are read past the block,
    is read as AL in a `print_type` closure, 1 placeholder per Linux
    probe);
  - AArch64's `materializeKnownStructReturnCallSites` defines a field's
    narrower clobber views after the field (the RETURN's high-register
    search then finds the narrow view) and `isTailForwarder` still needs
    the call and the RETURN adjacent; move it onto `registerRecordExtracts`
    and `forwardingCallBefore`;
  - a return that joins two calls' records before a stack protector's check
    is only right where each call is remodeled at its site; a forwarder
    whose callee has no record yet gets none from it.
  - a call's record fields are read past its block only off AArch64:
    there the check of lanes re-housed from an integer pair
    (`mov v0.d[0], x0`) reads the call's block only, so a later block's
    X1 read is no field yet;
  - the proof that a pair's unset high half is unread
    (`proveUnsetRecordFieldsUnread`) runs on x86-64 only (the scan for
    direct branches no converted call accounts for is x86's), and only in
    a run over the whole image: a run over some functions (a plugin host's
    `--function`, source inlining's roots and supports) that holds such a
    callee and some of its callers still refuses it. Code no converted
    function holds is searched for direct calls and jumps to a candidate,
    not for other uses of its address (`lea`, `mov r, [slot]`). A Mach-O
    executable exports its globals (ld64's export trie), so Rust's
    `Option`/`Result` functions there are escapes and keep their unknown
    halves (8 placeholders per Darwin probe); only a half nothing computed
    counts, not one a byte merged into a call's clobber (miniz_oxide's
    `init_tree` payload, 2 per Linux probe).
- GOT slots a RELATIVE relocation starts at a routine of the image now call
  it (`elf_loader::recordConstantCodeSlots`), but only for `.rela.dyn`
  RELATIVE entries: DT_RELR-packed relative relocations (`-z
  pack-relative-relocs`) never reach `BinaryImage::Relocations`, so their
  slots stay variables. A GLOB_DAT slot bound to a symbol the image defines
  (an interposable export) stays a variable too.
- bash's `.plt.sec` is one DWARF FDE, so some PLT entries are decompiled as
  functions; `imaxdiv@plt` (sub_32130) forwards a two-word struct the
  compiler-runtime double-word list does not cover, and is refused.
- Undescribed external callees in relocatable objects (sqlite's `.o`
  files) and gawk's libgmp/libmpfr imports take every argument register
  some definition reaches: `sqlite3VdbeMemSetNull(Mem *)` passed six.
  Against the amalgamation's prototypes, the 23 sqlite objects made 133
  calls with too few arguments and 810 with placeholders. Done: a direct
  call some way reaches with a value in AL no compiler knew, which no test
  for equality on that way pins, ends its arguments at a register some way
  leaves unset (`MedOp::NoVectorCount`, `LowRunTimeBytes`; 810 to 395, no
  fewer); every call of such a callee in the run ends where any of them
  shows a leftover (`fixedArityBounds`; extras 1,100 to 589, unknown values
  395 to 275, no fewer). Open: HighC still runs call recovery only where
  the run holds an indirect call, Go code or a setup-argument convention
  (PipelineHighIR.cpp), so a function alone takes other arguments than in
  a run of the whole image, and HighIR's own scan drops what a function
  passes on (`statDisconnect` calls `sqlite3_free()`). Measured without
  the gate (12-02): fewer 133 to 39, unknown values 275 to 320, extras 589
  to 670, single-function runs' CPU flat, 608 images +143/-34. It is not
  done because call recovery still gets a call of a variadic routine of
  the image wrong where HighIR's scan did not: integer zeros before its
  doubles (`dsum(2, 0, 0, 0, 0, 0, 1.5, x)`,
  X86_64_CallAbi.ArgumentSetupCrossesFloatingConversions and
  AVariadicForwarderPassesItsVaListOn), and a register some way leaves
  unset kept behind a trap (semantic x64o86_vargp2 traps on its first
  call). Fix those in call recovery first.
  Also open: pass-through wrappers that never read what they pass (39
  remain even without the gate: `fts3UpdateMethod` calls a four-argument
  callee with none); a bound for a variadic callee's register arguments
  (a format string's directives); a value computed from two run-time
  operands or a selection (needs an every-way analysis beside the
  some-way one); an equality with a constant whose low byte is above the
  eight vector registers pins no count, yet still counts as a pin; the AL
  a real function's entry brings (a `.cold` part's entry may hold its
  parent's count, so it counts as known). Guards without a failing test:
  the exceptional entry, the direct-call restriction in LowToMed
  (MedABIPass checks it too), an equality of values as a branch's own
  condition (`jrcxz`), `alwaysRunTime` through a call or an extension,
  `lastWrite` and `writes` on a partial write, a flag a constant sets,
  successors a branch cannot tell apart, the tag clamp for huge blocks.
  `fixedArityBounds` guards without a failing test: the non-x86-64,
  non-ELF and Go returns, a negative recovered arity, a callee a summary,
  a prototype, a header or the libc tables describe at one of its calls,
  and the relocation's name (sqlite exercises it, no unit test does).
  Oracle: tmp scripts compared each call's count with the amalgamation's
  prototypes (not in the repo); calls cut outside sqlite (pcre2, zlib,
  lzma, gmp/mpfr, tputs) keep at least their callees' arity.
- ARMv7 stripped PIE C++ probes (clang and GCC, 4 images): about 27
  functions are refused because no evidence gives their ARM/Thumb mode.
  The linker merges adjacent `.ARM.exidx` entries with identical unwind
  data, so one entry covers several functions; those nothing reaches from
  code of a known mode stop decoding at the next function's `push {r11,
  lr}` (`sub_2B44` at 0x2B80) or are refused outright (`sub_2EDC`). Relocated
  code pointers (`R_ARM_RELATIVE` words in `.data.rel.ro`, whose bit 0 says
  Thumb) would be evidence: a vtable word holds 0x16A4, an ARM entry. Taking
  a neighbour's mode within a merged range would be a guess.
- Go's reflect call trampolines (`runtime.call16777216` to
  `runtime.call1073741824`, 19 per Go image) convert: a function whose
  stack pointer moves by `kMaxFrameSize` or more by a constant, up to
  `kMaxStackPointerMove`, takes that move plus `kMaxFrameSize` as its
  frame's bound (`LowToMedConverter::FrameBound`); every other function
  keeps the 16 MiB bound past which a register that once held a frame
  address is data. Their HighC declares the whole frame, as the original
  reserves it.
- HighC calls of a System V variadic routine that saves its vector
  registers no longer print the integer registers call-ABI recovery fills
  with zero before the doubles (`MedCallInfo::ZeroFilledIntegerArg`; lua's
  `lua_pushfstring(L, "%f", n)`, sqlite's `sqlite3_str_appendf`, gawk,
  bash: 28 calls). Guard without a failing test: only a callee of the run
  drops them (one outside it keeps its zeros, as HighC prints no
  definition of it to leave them off). Still open: recovery also fills the
  vector registers up
  to the count AL loads, or all eight where no constant count shows (no
  corpus call prints one); and AL loaded from a register an equality test
  pinned to zero on the edge into the call (`test r14d, r14d; jne; mov
  eax, r14d`, sqlite's `sqlite3DropIndex`) gives no count, so recovery
  fills there though the call passes no double. Removing HighIR's call
  recovery gate (`PipelineHighIR.cpp`) now breaks only
  `OptStress86HighC/x64o86_vargp2` (the X86_64_CallAbi tests pass since
  the fill change): its variadic callee prints with all fourteen register
  parameters (va_arg inlined, so no forwarder), and recovery passes RCX,
  which holds the caller's undefined entry value on the first iteration
  and an accumulator later, behind a trap, as the LLVM route's C does
  too. HighIR's own scan never took it. Passing zero where such a value
  is unknown was tried and dropped: lua's `sub_18110(L, "%s:%d: %s", ...)`
  reads the guarded value for `%d`, so zero would hide imprecision. The
  real fix reads which save-area slots the callee's inlined va_arg loads
  (gp_offset 8 and 16 here): RCX's is never loaded. These tests decompile
  in a spawned CLI: check gate changes by running the test binary with
  `LD_LIBRARY_PATH` at a private library.
- Calls through a function-pointer variable pass no more vector arguments
  than the routine the variable starts at takes, unless it is variadic
  (`recoverCallAbi`): gawk's `make_number`, which starts at a routine
  taking one double, passed the vector registers after XMM0 too, guarded
  where an earlier call left them on some way (gawk 354 to 212). Tried and
  rejected: ending HighIR's scan of such a call's setup at the routine's
  integer arity as well, and taking the routine's floating arity for the
  integer cap. gawk's lint warnings call through a variable that starts at
  a variadic routine (slot 0xdb198), and both cut their four arguments to
  the format alone. Guards without a failing test: the variadic exception
  and the restriction to indirect calls (a direct call of a stub whose slot
  the loader starts at the image's own routine also borrows its arity).
  Seen on the way: a routine that spills the argument registers under a
  test of AL but never starts a va_list is no variadic routine to MedIR,
  so its spills read all six registers, and a call through a variable that
  starts at one passes the caller's untouched incoming registers as
  arguments. Compilers emit the save area only for va_start, so no real
  image is known to have that shape.
- Rust x86-64 Darwin: a caller reads an `Option<u64>`'s value word before
  testing its tag and masks the result with it (`call parse_u64_digits;
  sub r15, rdx; setae cl; and cl, al`), so no edge guards the read and the
  unset-half proof cannot apply even where callers are complete (they are
  not on Mach-O, whose export trie names every global). About 60 such
  reads per Darwin x86-64 Rust image, beside unresolved `jmp rax` tables in
  gimli's `Attribute::value` (11 per image).
- Darwin x86-64 Rust still refuses `rust_eh_personality` and
  `backtrace::Context::new`: they call `panic_cannot_unwind` /
  `panic_in_cleanup`, and data follows. Those reach `panic_nounwind_fmt`,
  whose normal path traps (`call rust_begin_unwind; ud2`) but whose unwind
  edge calls `panic_cannot_unwind` again, a cycle past the proof depth.
  Assuming a call back into a proof under way never returns proves it, but
  `InternalNoReturn.MutualRecursionWithoutATrapProvesNothing` rules that out
  for a cycle on ordinary paths; the assumption would have to be limited to
  exceptional edges, which `NoReturnCalleeProver::neverReturns` cannot see,
  and the CFG builder asks no proof past the depth limit at all.
- Done (12-02): lua's parser helpers took four registers where they take
  one or two. The cause was not `lexerror`: `save` pushes RDX to align its
  call and pops the slot into RAX just before it returns, and `skip_sep`
  pushes RCX and pops it into RDX, so the pop counted as a read of the
  pushed register (`summarizeIncomingStackReads`) and the lexer's chain
  passed both on. A load nothing reads before the block returns no longer
  counts (`loadReadOnlyByReturn`); liblua 232 placeholders to 31, no other
  image changed. Guards without a failing test: a read of the popped value
  before the return, and a call or intrinsic between the pop and the
  return.
- Go's `runtime.asmcgocall` passes the C function it calls RDX (the old
  stack pointer) and R8 (`g.m`) besides its one argument (CX on Win64, DI
  on System V): call recovery keeps registers its stack switch set. The
  `LeftoverRegisterArgIdx` bound ends the list only at a leftover.
- Machine-outlined routines run in their callers' place only for arm64 BL
  calls of a straight-line body (`machineOutlinedRoutineBody`). Not done: a
  routine that saves X30 around a call it makes (LLVM's default frame), the
  register-save frame, a tail branch `b OUTLINED_FUNCTION_<n>` (the corpus
  has none), the ARM, RISC-V (`jal t0`) and x86 outliners, and a stripped
  image, whose routines carry no name. The standalone definition of each
  routine is still emitted, with the stack parameters its frame reads. An
  `adrp` the body holds keeps its page constant unauthenticated
  (`completeExactAArch64PageBases` folds only one-operation records). Guards
  without a failing test: the stated name origin, the symbol size checks,
  the run into another function, the trap, the return through X30, the
  branch back into the body, the register-only `br`.
- 48 placeholders the outlined expansion exposed in the Linux arm64 Rust
  images: stores of x8, x9 and x28 that some path leaves unset (what
  `OUTLINED_FUNCTION_71` stored inside the call), and the second word of
  `search_symtab`'s call, whose `None` path leaves X1 unset; the arm64 side
  of the unset-half proof (`proveUnsetRecordFieldsUnread`) would need a CSEL
  guard (`cmp x0, #0; csel x8, xzr, x1, eq`).
- Windows x64 routines return an RAX:RDX pair only where every return
  writes both words (`recoverSingleRegisterPairs`); a Rust `Option` or
  `Result` whose `None`/`Err` path leaves RDX unwritten stays a single
  register, and its callers' reads of RDX stay placeholders. The unset-half proof (`proveUnsetRecordFieldsUnread`)
  that gives such a half zero on System V would need the PE side of its
  escape scan (exports, relocations) to reach them. Guards without a
  failing test: the Go-image skip (the corpus Go 1.18 Windows probe shows
  it), the source-bound and source-hinted skips, the argument-passed-back
  exclusion.
- A call of a callee nothing describes still passes a later argument
  register that some way into it leaves holding only an earlier call's
  leftover: cross-jumped calls of a variadic routine (`sqlite3ErrorMsg`)
  set different numbers of registers, and nothing says which callee is
  one. Dropping such registers removes 2,161 placeholders over the corpus
  (sqlite's objects, gawk) and would drop real arguments of those calls;
  a proof that the callee takes a fixed number (its body in the image, a
  declaration, or every call site setting the same registers) would let
  the first-register rule (`leftGarbageOnSomeWay`) reach them.
- Darwin thread-local reads are `Intrinsic::DarwinThreadLocalAddress`
  (CFG construction, `liftDarwinThreadLocalCalls`): HighC prints
  `neverd_tlv_address(&descriptor)`, a helper that calls the descriptor's
  thunk. Rendering the address of a `_Thread_local` variable instead (the
  descriptor's symbol, typed from its `__thread_data`/`__thread_bss`
  initial bytes) needs HighC and LLVM C declarations of thread-local
  globals, which neither writes yet. ELF TLS descriptor calls (`call
  *(%rax)` through an `ELFTLSDescriptor` slot, which returns the variable's
  offset from the thread pointer and keeps every other register) have no
  model either and stay ordinary calls. A thunk reached by a tail jump
  stays one too: the arm64 MachineOutliner's accessor
  (`OUTLINED_FUNCTION_3`: `adrp x0; add x0; ldr x8, [x0]; br x8`) prints
  as `void` and calls `_tlv_bootstrap`; its rewrite needs the intrinsic
  followed by the function's return.
- AArch64 Darwin Rust probes keep about 365 placeholders each, about 150
  of them X0 read 64 bits wide after a call to an import that returns a
  32-bit `int` (`(unknown & 0xFFFFFFFF00000000) | (uint32_t)result`):
  AAPCS64 leaves the upper half unspecified. A function returning that
  word now returns 32 bits; the rest carry X0 whole to stores, calls and
  joins that are no returns, where the reader's width decides.
- An unread frame store of an argument register counts as a read unless it
  is at the stack pointer (the alignment-push rule): an unoptimized spill of
  an unused parameter elsewhere in the frame (`mov %esi,-0x8(%rbp)`) keeps
  that parameter, as do spills narrower than the register.
- Guards without a failing test in the Darwin thread-local rewrite
  (`liftDarwinThreadLocalCalls`, `isDarwinThreadLocalThunkSlot`): the
  rewritten instruction's control reset to none, a handler block starting
  with no known register constants, the load's ordering and address-space
  checks, the bind's zero addend and conflict checks, and the renderers'
  shape checks; the image-level skip where no section holds thread-local
  variables only saves time.
- Guards without a failing test: `elf_loader::recordConstantCodeSlots`'
  RELATIVE type check, its one-relocation-per-slot check and its function
  entry check (a GLOB_DAT slot of a defined function would print as a
  direct call either way); the rewire's single-predecessor bound in
  `modelCallStructReturn`, which the field scan past the call's block
  shares, and that scan's step bound (`kLowToMedCallReturnStructBlocks`);
  in the unset high half proof (`proveUnsetRecordFieldsUnread`), its check
  that the high register's entry value reaches only returns, its refusal of
  a read of a join that took the half from an untested edge (the loop case),
  its counting of a clobber of the high register as the half, its forwarding
  check's counting of the call itself as the write a return carries, the low
  half of a call no record replaced, its check that a branch's two
  successors differ, its rejection of direct jumps to a candidate as
  unconverted calls, and the skip of constant code slots only calls read;
  the ELF loader's clearing of `Export::StaticOnly` when a `.dynsym` copy
  follows the `.symtab` one (both fixtures list `.dynsym` first);
  HighIR's structural equality of calls comparing their AL counts
  (`HighExpr::VariadicVectorCount`), which keeps a merged call from passing
  another's padding; in call recovery's bound on an unknown callee's
  incoming registers, the checks that what goes is a parameter this call
  itself promoted (its kind, its promotion and no earlier call's): the
  fixtures promote nothing else above the bound.
- Guards of `31c8052928`/`6113026ba9` without a failing test:
  `promoteFloatReturnsByCallers`' argument reads exclude variadic image
  functions, unknown imports and indirect calls; `lowerReturn`'s clobber
  checks in `agreedByPredecessors` and on the chain of single predecessors
  (only the return block's own check is proved, by
  `AReturnAfterAnImportCallHoldsNoEarlierFloat`).
- Rust's AArch64 Darwin `Arc::drop_slow` returns `int64_t` and prints the
  pointer it passed to `dispatch_release` (declared void) as its result: its
  caller 0x10000515C returns its X0 on one path and `dispatch_semaphore_signal`'s
  long on another, so the return contracts keep a value. `6113026ba9` made
  that return a trap on a path every run takes, until "Keep the integer
  return search walking past a void call" limited that check to floating
  returns. The return contracts read no call's source
  declaration (`MedOp::SourceCallHint`), so a Darwin SDK routine's declared
  void return shows nothing there either.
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
- `a2d8a69bc1`'s two restrictions, that a stub's routine name must be one C
  can call as it is (Darwin's `fdopendir$INODE64` is not) and that a listed
  routine (`calloc`) stays the header's to declare, have no failing test:
  the default-route A/B caught both regressions (Go 1.26.5 darwin-amd64,
  MinGW and Darwin C probes). A writer test needs the CLI's header-library
  debug context (`loadDebugInfo`'s `Context`) passed to `Pipeline().run` and
  `emit`; such a helper would serve the other writer tests too.
- Cosmetic: a defined callee's `void *` parameter takes `(void*)(uintptr_t)(arg0)`
  where `arg0` is declared `void *` already; a float result reaches its
  reader through an `__int128` carrier (`v = (__int128)__builtin_bit_cast(
  uint64_t, (double)(f())); g(__builtin_bit_cast(double, (uint64_t)v))`);
  `lua_typename(0, 3)` prints the unread first parameter as 0.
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
  stale-address refusals). Each leaves out 3 functions the LLVM emitter
  refuses (29 before 4d0435cae5 and 633cce98bf): two "ambiguous reachable
  read-only table-base address" and one "relocatable code-address value
  ... has no unique lifted function entry".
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

## 6. Open after the 2026-12-06 EH and jump-table fixes

- **ARM32 remaining return in Lua's `byteoffset`.** The local PLT
  binding now gives `luaL_optinteger` a 64-bit result and proves that
  `lua_pushinteger` ignores R1 in `setallfields`. The optimized Thumb
  HighC output still has a guarded return in `byteoffset`. Check the
  reaching definitions on the error paths before changing that guard.
- **ARM32 pointer return types in the Lua table lookup routines.** In
  the optimized Thumb image, `luaH_get` and `luaH_getstr` each return
  one word. Their declarations still use `int32_t` for the returned
  pointer.
- **ARM32 return types outside optimized Thumb.** The optimized Thumb
  parser's `statement` now returns `void` in both full-image and selected
  HighC runs. The ARM-state and unoptimized variants still infer a single
  word. A hard-float guard comparison can also coexist with a D0 result,
  as in `luaL_optnumber`. Prove the floating-point result separately.
- **Thumb table branches with an unproved selector range.** In optimized
  Lua, `propagatemark` and `str_pack` each have a TBH whose selector
  still lacks a proved domain. The C emitter stops at the indirect branch.
  Recover the range before enumerating its destinations.
- **ARM32 variadic stack arguments in Lua's `str_format`.** Several
  switch cases reach one `snprintf` call with an eight-byte argument
  on the stack. Depending on the format, that slot holds a floating-point
  value or a wide integer. Recovering the portable C call requires the
  argument type and format to agree on each incoming path.
- **LLVM route: Rust x86_64-apple-darwin functions left after in-code
  switch tables.** Since 092fb45c2b the probes keep four refusals each
  (eight images). `OnceCell::try_init` still
  decodes one table as a root: its base sits in `%r15` from a `lea`
  hoisted far ahead of the dispatch, past the straight-line walk of
  `codeRefOnlyBasesOwnTables` (fallthrough only, 32 instructions); a walk
  over every path to the jump, or the block-entry constants
  `recoverOwnLabelTableBranches` already computes, would prove it.
  gimli's `FileEntry::clone` refuses "relocatable code-address value R11"
  for the base register of its second table. `rust_eh_personality` fails
  in LowIR to MedIR with "computed code branch has an escaping or unproved
  numeric selector". `std::alloc::rust_oom`'s closure value has no unique
  lifted function entry.
- **LLVM route: table-base phis left after a symbolized arm counts as no
  table.** A phi arm that getVar symbolizes is no table address since
  8daff99610, which took the Go module-list walks (`runtime.schedinit`,
  `rtype.textOff`, `(*Func).Entry`, `modulesinit`, `moduledataverify`)
  and `strconv.genericFtoa` off the "ambiguous reachable read-only
  table-base PHI" list: 153 refusals to 63. Left, by cause:
  `runtime.gopanic` (13) reloads `e`'s type from the incoming argument
  spill slot after `debug.panicnil`'s call, and that slot's address
  escapes as the caller SP later handed to `p.start`, so the exact frame
  proof gives up; only a flow-sensitive escape (nothing escapes before the
  reload) would prove it. `strconv.fmtX` (12) reloads the hex digit string
  after `dst` byte stores whose pointer may be the function's own stack
  buffer (`SP+0x80`), so the reload needs a bound proof that those slice
  writes stay inside the buffer. `errors.Is` (1-2) passes a phi of an
  itab's raw coordinate and null to `runtime.panicdottypeI` on the path
  where the phi was compared unequal to that itab, so only the null arm
  reaches the call; the literal-table audit has no path exclusion of base
  arms. The rest are single stripped functions not yet looked at.
- **LLVM route: a strided walk's bound past the table's end.** sqlite
  os_unix.o `unixSetSystemCall` resets each `aSyscall[i].pCurrent`
  through a pointer that starts 8 bytes into each 24-byte entry, so its
  loop bound is `&aSyscall[29].pCurrent`, 8 bytes past the table's
  one-past-the-end. tryResolveOwnedGlobalData admits an owned address only
  through one past its owner, so the relation constant refuses ("has no
  global-data materialization route"). A bound the code only compares
  could be materialized past the run once a use audit shows that no load
  or store reaches it.
- **Object externs in Mach-O and COFF objects.** An ELF object's
  undefined symbol named as a C library routine is a called extern, and a
  word a relocation starts at one is callable storage
  (ObjectExternFunctionPointers). Mach-O objects (`_close`) and COFF
  objects keep the data-extern model, so a call through such a table
  there still refuses; the rule needs each format's symbol spelling and
  relocation writers.
- **Decompiled C that does not compile.** `clang -fsyntax-only` on the
  LLVM-route C of the LDC probes reports typedefs that clash with the
  system headers (`__sigset_t`, `pthread_mutex_t`), conflicting
  `sigsuspend` types, an incompatible function-pointer argument and a
  call to the undeclared, refused `getcacheinfoCPUID4`; os_unix.o assigns
  a `__uint128_t` to a `struct timespec` local. A corpus-wide pass of the
  oracle would rank these.
- **Go arm64 `runtime.callN` with frames of 32 MiB and more** (42
  functions over six arm64 probes) refuse as "SP-origin memory projection
  requires an explicit raw-SP parameter"; bd157dba7f bounded the smaller
  trampolines.
- **Go code-address values in fixed images** ("relocatable code-address
  value ... has no unique lifted code identity", about 70 functions such as
  `runtime.gostartcallfn`, `setsig`, `clone`, `time.now`): a phi of a
  loaded `fv.fn` and a lifted function's address. A pointer-width load
  from non-frame memory stays unresolved by design, since an exe that runs
  where it is linked keeps static funcvals unrelocated and a loaded code
  pointer may be an original address. Go's symbol table (funcval and
  `go:func.*` objects) could tell those words apart in the mirror.
- **LLVM route: indirect calls through keyed record searches.** A do-while
  walk with one cursor, `do (p->hook) (); while ((++p)->name);`, is bounded
  by the image's sentinel record since 08d59eb194 (bash's set_shellopts and
  list_minus_o_opts, four of gawk's hook walks). Left: 9 functions of bash
  and 7 of gawk with "pointer-table load used as an indirect-call target
  ... has no complete code-slot role" search with a pointer cursor and call
  through a counter that steps beside it: `minus_o_option_value` scans
  `o_options` names with `rbx` and then calls
  `o_options[r12].get_func`, gawk's `sub_4A7E0` calls
  `*(r13 + 40 * rdx + 0x18)`. The counter's value at the match exit lies
  before the sentinel only if both cursors step on every way back and the
  match exit follows the record's null test; the code-slot domain
  (`classifyPointerTableLoadRoles`) has no such proof yet. A broad rule
  that trusts any mirror word in a relocated image was measured: 25 more
  functions, at the price of the fail-closed boundary tests, and not
  taken.
- **LLVM route: runtime offsets in images that run where they are linked.**
  The Go windows probes are RELOCS_STRIPPED, so
  `imageNamesObjectsOnlyByProvenance` is false and the indexed resolver
  still asks each runtime term for a stable-offset proof: 20 functions per
  probe ("read-only table address ... has an unproved runtime offset").
  There `base + term` and `term + offset` give the same number, so the
  role is ambiguous for real; a bound on the term or an extent for the
  base's object would decide it.
- **MIPS PIC jump tables.** A switch in a clang -O2 -fPIC mips or mipsel
  shared object loads its table's page from the GOT, adds the index times
  four and the table's offset, loads a `.gpword` entry and jumps to `$gp`
  plus that entry. The jump-table resolver knows no gp-relative entries,
  so the CFG builder reads the `jr` as an indirect tail call (`INDIR_CALL`
  then `RETURN`) and the LLVM route refuses the function.
- **Narrow view phis keep older values.** At a join MedIR keeps a phi for
  each register view, and `fixupSubRegisters` projects a block's last
  wide write only onto the views other blocks read, so a dead view's phi
  can keep the view's older value on paths that wrote the whole register
  (EAX's phi after `mov rax, -1`). Nothing may read such a phi as the
  register; the LLVM route's return walk did until dd945b4f76.
- **LLVM route: a returned value that merges a function address with other
  values is refused.** "relocatable code-address value ... has no unique
  lifted code identity": 9 of bash's 46 refused functions. In
  `get_original_signal` bash compares `original_signals[sig]` with
  `initialize_traps`' address (its IMPOSSIBLE_TRAP_HANDLER); the function
  is exported, so its RAX contract is kept, and RAX is `edi - 1`,
  `&initialize_traps`, a call result or `&function_trace_mode[...]` by
  path. Each arm has an exact form, but plain per-arm emission is not
  it: `getVar` emits a role-neutral `Address` constant in executable
  bytes raw (its use site owns the role), so the PHI would carry the
  stale 0x9ED10. The code-identity gate in `MedLLVMCodePtrResolve.cpp`
  therefore admits per-arm emission only when every leaf is code. A
  value with no code role (returned, compared, stored) whose code leaves
  are exact function entries, with no arithmetic on them, needs either
  the use site to rebuild the selection with each code leaf as
  `ptrtoint @function`, or the lifter to give such a `lea` exact
  `CodeAddress` provenance and the gate to accept mixed leaves then.
  Not yet made: it moves a role decision between layers.
- **LLVM route: one unresolvable slot refuses every function that builds
  its mirror.** A code- or data-pointer slot whose target the emitter cannot
  materialize sets the fatal flag in `buildCodePtrSegmentGlobal`, and each
  body whose emission builds that mirror is refused (with an empty reason:
  the message goes to `WithColor::error`, not the captured diagnostics).
  Fixed 2026-12-08 for three causes (corpus refusals in parentheses): Go
  moduledata etext in the padding past a text section's last function now
  names the linker's end of text, ELF `etext` / ld64
  `section$end$__TEXT$__text` (5b7c7bfb89, 2705f5f11c; linux-arm64 925 to
  32, darwin stripped 772 to 28); a serial retry's left-out body names its
  labels as address plus offset (b570a2a2b6; Go c-shared 1081 to 194,
  liblua 31 to 7); Go symtab images take pclntab extents for stated symbols
  (c54c87f56c; darwin symtab 771 to 28); the stripped mingw C++ probes'
  GNU ld constructor lists are recognized by structure (9608dc4e80; 303
  and 316 to 7). Left: the clang armv7 o0 stripped probe loses 18 to a slot
  whose owner has no extent.
- **ARM: functions GNU ld's merged `.ARM.exidx` entries join.** The linker
  merges equal adjacent `.ARM.exidx` entries, so in the stripped GCC armv7
  o2 C++ probe the empty destructors after `sub_11D8` (`bx lr` at 0x11E4,
  0x11E8, 0x11EC, 0x11F0) read as its interior. Their Thumb pointers,
  made by `add rN, pc` and passed to `__aeabi_atexit`, name labels of
  `sub_11D8`, so five callers stay refused ("has no lifted code identity";
  e9e0521ea7 keeps that refusal at the copy, since a call that drops the
  mode bit would pass a block address of another function). Function
  discovery should start a function at each such address-taken Thumb
  entry inside a merged range.
- **LLVM route: serial emission for slots aimed outside lifted bodies.**
  `requiresSerialLLVMEmission` keeps a unit serial for any code-pointer slot
  aimed at a non-entry address, also one no lifted body covers (Go's
  text/etext, PE pointers to unlifted CRT code). Asking for serial emission
  only for targets inside a body's code ranges sharded 224 corpus images:
  1,737 fewer traps and 11% less CPU, but 135 functions gained traps and the
  two mingw probes 3 refusals each (sharded emission sees fewer callee
  facts; each shard rebuilds a failing mirror). Kept out until those are
  fixed (the change itself is about twenty lines of PipelinePatchLift.cpp).
- **LLVM route: a selected callee that optimization makes direct.** bash's
  `sub_CDE90` calls `builtin_error` or `internal_error` through a selected
  pointer with two or three arguments. After optimization threads the call
  into a direct one, `normalizeResolvedLLVMCalls` cannot bind it: the
  variadic targets' LLVM signatures take every argument register (six
  integer, eight vector), and the indirect call carries no argument banks.
  `6f261f2986` now leaves only that body out (before, the whole unit
  failed). Giving indirect calls their argument banks, and accepting unset
  registers a variadic callee only spills to its save area, would keep it.
- **Selected PE32 C++ native attempt (`769dbc3693`).** In display a selected
  C++ try function builds once with native proofs before its analysis build.
  Display needs it: `scripts/check_windows_registration_nested_try.py`
  validates `neverd decompile --func` output of the object-rewrite fixtures;
  limited to machine-faithful lifts, all 32 fixture outputs (16 cases, C and
  C++) fail that validator. All 46 corpus attempts fail because the
  registration state solve stays incomplete (a masked variable-index frame
  write such as `and eax, 0x3f` then `mov byte ptr [ebp+eax-0x5c], 5`,
  unproven catch callback states, an inexact incoming caller frame).
  `0b35b0f002` cut their total from 98 to 71 ms (slowest 6.6 to 3.8 ms,
  against 0.6 ms for the analysis build) by sharing leaf callee graphs.
  What is left is the first callee builds, the solve itself and its rerun
  after the C++ continuation closure. The remaining lever is a solver that
  proves these functions.
- **Restricted source LLVM route.** `neverd_session_restrict_function` and
  then `neverd_decompile_all` with the LLVM route lowers selected SEH
  functions natively (`b7561ac94a`). Decided 2026-12-06: LLVM C prints those
  frames (`projectX86RegistrationFrames`), and a selection whose lowering
  does not take, or has no C, reads its analysis view. Left:
  - The block form reopens the enclosing tries at each `__except`
    continuation laid out after its nest: xcpt4's `/O2` function at 0x4053F0
    prints 103 tries where its analysis view prints 8.
  - LLVM C has no form for the native finally inputs' `llvm.eh.sjlj.setjmp`
    resume and inline assembly local-unwind bridge: those units print the
    analysis view.
  - After `104e3511da`..`7ce36a4318` and the x64 range bound, LLVM C prints
    no `__try` for 32 functions of the 168 whole Windows EH images and 28 of
    the 796 restricted x86 selections (224 and 242 before). Each refuses by
    name: an `__except` handler whose code is also the normal path's
    continuation, at a second level (xcpt4 `/O2` 0x405640, nested_collided);
    an interior `__finally` call whose register words a function's
    address-taken buffer could reach (MSVC seh_probe `/O2`: proving the
    buffer's extent would take a bound on its indexed stores); a `__finally`
    body that also runs as normal code at another level, and a biased frame
    with 30 scopes (xcpt4's fwait functions and 0x401530); and the clang-cl
    x64 seh_probe `/O2` shape still left after the bound fix.
  - The block form prints more tries once a range's end marker stores an
    exception pad value (`slotExceptionPadValues`): 95 whole Windows EH
    units printed 7,520 tries and print 8,497.
- **Unset reads in LLVM C (clang `-Wsometimes-uninitialized`).** After
  `60057ecac4`, `9d7f2bd3a2`, `9542bf5e3d`, `068f40ae82`, `3cd68d0f12` and
  `3b966c77fd`, the 796 restricted x86 EH selections show none, the 168
  whole Windows EH images only reads guarded as `x_known ? x : trap`, and of
  78 Itanium C++, Rust, Ada, D and Objective-C images that clang compiles,
  154 guarded reads and 26 others, all in the aarch64-apple-darwin Rust
  cdylibs:
  - promoted frame slots read but never written: `OnceBox::initialize`
    (0x30310 in the abort `-O0` cdylib) stores four i128 image constants to
    its frame, and the C drops the stores to `var_m80` and `var_mA0` while
    the copies into the allocation read them;
  - a drop glue call passed `v0`, which no statement assigns (line 28707 of
    the same unit's LLVM C).
- **Register-carried two-table loads.** `tryTwoTableSelect` skips another
  jump's memory-operand load, so a switch after a `jmp *(base,idx)` two-table
  dispatch resolves. A load that a register carries to its jump
  (`mov rax, [base+idx]; jmp rax`, or AArch64 `ldr; br`) keeps its claim and
  still leaves a later switch of the same function unresolved. Releasing it
  needs a dataflow proof that the value never reaches the later branch: a
  target proof's refusal also covers loads that do reach it in a form the
  proof rejects, and those must not leave one arm to a generic resolver.
- **The O0 Capstone decoder.** It reaches its MedIR refusal (CALL return-slot
  observation budget) in about five minutes. Two thirds of that is prefix
  revalidation and a sixth `rebuildBlocks`. About 2,500 of its 2,900 jumps
  stay unresolved because the two-table scan charges each constant-operand
  query the distance to the function start and exhausts its candidate
  evidence.

## 6a. Issue #2995: exception flow as executable C

Done: both C views call each call that may unwind into a
`__gxx_personality_v0`, `__gcc_personality_v0` or `rust_eh_personality`
landing pad through `neverd_eh_invoke` (`resources/c-support`), and the pad
reads what it delivers; the translated scalar fixture, the native boundary
fixture, the C cleanup fixture, the Rust panic fixture and the C++ fixtures
built by Clang and by GCC (catches, scopes, rethrow, a destructor that catches
during unwind, two threads, recursion through a callback) run as the originals
on x86-64 Linux (`NeverDItaniumSourceEHTests`). A single function's C names
the objects the program links by symbol (type_info, its name, vtables, VTTs,
copied objects; `collectLinkedDataObjects`) by that symbol in both views.
Open, in order:

- **Qualify the remaining C++ lanes.** The macOS arm64 runner passed all
  24 C++ and Rust tests and all three Go tests in run 48943633644. On Linux arm64
  hardware, run 48937701578 matched all 48 C++ and 14 Rust traces.
  On Intel macOS, run 48939203490 matched all 48 C++ traces after
  format recovery began using Mach-O section attributes inside `__TEXT`.
  The full GNU and Clang C++ suite has passed under QEMU. Earlier run 48466840086 took the
  macOS arm64 runner's ItaniumSourceEH failures from 11
  to 5 (Mach-O data import bindings and `neverd_abi_aarch64.S` in the Rust
  links). Two are fixed since: HighC's `Base* b` for an AArch64 frame's catch
  parameter without its record (x86-64 never names that local), and the
  rethrow fixture, which failed in both views at -O0 and -O2 because its
  throw named the storage's copy of a type_info Mach-O's linker made local
  (Mach-O and COFF type_info now take their ABI extent). The three Rust
  failures (the payload and `extern "C"` fixtures trapped after the panic hook
  in LLVM C and faulted after the second drop in HighC, LLVM C's `panic=abort`
  run took a bus error before the hook) reproduced on Linux arm64 and are fixed
  since, as below. The harness now prints each unit, the link and an lldb
  backtrace of a run that differs. Linux arm64 C++ passes here under qemu-user
  (`NEVERD_TEST_EH_TARGET=aarch64-linux-gnu`, lld's default layout), which
  found three bugs no runner saw: format arguments lost across calls and
  landing pads (a trap for an X2 only some way set), a pad's exception
  declared a record pointer assigned through `intptr_t`, and the GOT slot of
  `_ZTIi` in RELRO short of a 64 KiB page, which LLVM C read from file bytes
  (now `neverd.image-data`). The Rust fixtures pass there too
  (`NEVERD_TEST_EH_RUST_TARGET=aarch64-unknown-linux-gnu` with the official
  1.93.1 toolchain) since `catch_unwind::cleanup`'s X0:X1, which
  `resume_unwind` takes where it lies, proposes its record (AArch64 entry
  reads, a listed no-return routine's summary in an image without Go) and
  HighC converts `PanicPayload::get`'s returned address. Run 48922832031
  confirmed the Darwin unwind fixtures. Statically, the whole-image C of
  the AArch64 Linux probes (16 C++, 8 Rust, 3 Go) compiles in both views (`clang
  --target=aarch64-linux-gnu --sysroot=<sysroot> -fsyntax-only`), and the
  earlier macOS arm64 C++ corpus syntax checks used AArch64 Linux headers.
  Compare such outputs with temporaries' numbers normalized: one early change
  renumbers a whole unit. The armv7 Linux C++ probes' output is
  unchecked: no arm-linux-gnueabihf sysroot is here.
- **Windows exception-source qualification.** The x64 job in run
  48943633644 passed six MSVC C++ tests, one Rust unwind test and three
  Go tests, including the fatal control. Windows 10 separately ran the 24
  MSVC-built FH3/FH4 programs from run 48924124207 against both C views.
  All 48 traces matched with the Microsoft VC runtime. Both views of the
  optimized Rust MSVC panic fixture also matched the original. Earlier Go
  runs fast-failed in the UCRT because the fixture driver passed `_IOLBF`
  to `setvbuf`. With `_IONBF`, 12 Go profiles matched both the normal output
  and the unrecovered panic message and status on Windows 10.
- **Microsoft C++ exceptions.** HighC lowers FH3/FH4 functions through
  `neverd_eh_msvc_invoke`; `NeverDMsvcSourceEHTests` runs clang-built FH3
  fixtures under Wine, so CI Linux skips it. Tables the C cannot state keep
  the readable form with the reason in the analysis-only note. LLVM C
  lowers them in the module printed C is made from (emitSourceMsvcCxx),
  single functions and whole images alike. The Windows replay covers
  cleanup, rethrow, catch-by-value, catch-by-reference, catch ladders and
  nested catches. Open cases include catch blocks embedded in their parent,
  exception specifications, dynamically aligned frames, runtime-populated
  Rust ThrowInfo and continuation roots inferred from code when the tables
  give none (the MSVC FH4 catch-all of the corpus probe at 0x140002BD2
  returns 0x1400012CC, which a dead second `lea` follows, and its parent
  holds no code there). An exception that leaves a translated unwind action
  ends the program as `__FrameUnwindFilter` does, and a function whose tables
  say noexcept (FH3's `FI_EHNOEXCEPT_FLAG`, FH4's isNoExcept) ends it at a C++
  exception none of its try blocks takes; Clang sets no such flag, so only
  MSVC-built programs, which the native lane runs, exercise the second.
- **Other targets' trampolines.** Done for i386 ELF (`neverd_eh_i386.S`),
  32-bit ARM EHABI (`neverd_eh_arm.S`, with its own personality entry and
  `neverd_eh_resume`/`neverd_eh_end_cleanup`, since EHABI resumes from the
  frame that entered the pad) and MinGW x64's SEH-based C++
  (`neverd_eh_mingw_x86_64.S`, `neverd_eh_seh_handler`). Every other target
  (i386 Mach-O, MIPS, RISC-V, PowerPC, setjmp/longjmp unwinding, SEH-based C++
  outside COFF) keeps its pads readable and says why (`cExceptionSupportGap`);
  LLVM C leaves such a function out with that reason.
- **32-bit lane residue.** The i386 and armv7 lanes (docs/testing.md) still
  fail on these. i386 HighC refuses `outer` and `fixture::main` in the Rust
  unwind fixture because a landing pad prints no label (not yet located).
  i386 HighC prints data that GCC's `__x86.get_pc_thunk` addresses as raw
  addresses (`completeExactI386GOTBaseModels` gives the thunk seed no
  `RawPCAuthenticated` in a linked image, and `resolveI386GetPcModels` binds
  only a POP's temporary); i386 LLVM C keeps no address provenance for a
  PC-rooted value outside a pointer-typed operand (a throw's type_info and
  destructor); whole-image i386 LLVM C reads data through a GOT address
  Clang spills at `-O0` at its raw address (`foldAuthenticatedI386PicAddress`
  folds the reload only in an original-image view: in an image mirror the
  GOT-relative read-only resolver then took a Rust thread-id counter, which
  is writable, for a code-pointer run); i386 LLVM C calls a vtable
  entry that returns a record through memory and pops the pointer as a plain
  function (Rust `type_id`); i386 LLVM C traps before the panic hook under
  `panic=abort` (not yet located); armv7 PC-relative literals at a throw
  (type_info in `.data.rel.ro`, the destructor in `.text`) print as raw sums;
  armv7 LLVM C passes `printf` an extra unknown argument that traps; a call in
  an armv7 HighC landing pad loses its `this`; `push {r2, r3, ...}` that
  reserves a frame makes r2 and r3 arguments (Rust `catch_unwind::cleanup`),
  which a landing pad holds unknown. The MinGW lane passes, but once the
  two-threads fixture's LLVM C program at `-O2` printed its right output and
  a Wine page fault (a read of address 8 in one of its threads); 8 lane
  reruns and 450 direct runs under Wine did not reproduce it.
- **Calls a GCC `noexcept` table leaves out.** A call outside every call-site
  row of a `__gxx_personality_v0` frame ends the program. Both views end it
  (NEVERD_EH_TERMINATE) where the table is empty, as GCC builds a noexcept
  function holding no try block (`libc::callsOutsideTableTerminate`). A
  noexcept function that holds a try block also leaves out the calls its
  compiler proved cannot unwind; telling those from the ones that must end
  the program needs the callee's nothrow declaration (DWARF has none) or a
  may-unwind summary over the image's own functions. A leaf the image links
  with an unwind record but no personality, as libgcc's outline atomics
  (`__aarch64_ldadd8_acq_rel`) are, counts as a callee that may unwind, so a
  noexcept function calls it through the terminate pad: harmless, but a proof
  that the callee makes no call would keep the call plain. Routing every call
  a table with rows leaves out through the terminate pad, as an empty
  table's are, more than doubled the bridged calls of GCC's libstdc++
  (HighC 6,397 to 14,669, LLVM C 5,029 to 10,086), nearly all to callees GCC
  proved cannot unwind (operator delete, `__cxa_end_catch`, destructors),
  since a function of the image with an unwind record and no LSDA counts as
  one that may: the rule needs that summary first. HighC's `SiteOf` gives
  only rows with a landing pad, so a call in a row without one (the
  `_Unwind_Resume` such a row covers) must also be told from a call outside
  every row, as LLVM C's `InnermostSite` does.
- **Cold parts entered by a jump.** A `.cold` part GCC gives a name of its own
  stays a function, entered with the registers its hot part leaves: its
  parameters are those analysis finds it reads, and C calls it by its local
  symbol, so a translation linked with the rest of the program translates it
  too. Binding it to its parent, as an unnamed part is, would keep the jump.
- **Refusals left.** Exception specifications, and catch types with internal
  linkage (a descriptor name starting with `*`), leave the function out; such a
  descriptor needs the image's own object. None of the probe images has one.
- **Single-function LLVM C outside EH.** LLVM C of one function reads the
  original image through its storage array (`g`, `unk_0`), which only the
  original's loadable segments supply: the Rust test links an `.incbin` of
  them. LLVM C also assigned a string's address to a debug-typed
  `const char *` member as an integer (a C error); open.
- **Go (`gopanic`/`deferreturn`/`recover`).** The support library's Go
  routines are in (`neverd_go.h`, `neverd_go.c`, `NeverDGoSupportTests`, on
  Windows too); closures take their context from them in both views, and both
  views state defer, panic and recover through them on x86-64 and arm64
  (`goSourceFlow` decides, `emitSourceGo` and `HighCGoSupport.cpp` lower; a
  HighC unit of one Go function reads the original image storage LLVM C's
  does). `NeverDGoSourceEHTests` runs the fixture against the original on
  x86-64 Linux here, optimized and `-N -l`, built by Go 1.26.5, the Go EH
  corpus's release, which CI pins for it (`NEVERD_TEST_GO_EH`), by 1.27.2,
  by 1.22.12, whose recover() takes its caller's argument pointer and
  whose wrappers move a running panic's on entry (both stated through the
  support library's claims: `goSupportCallPasses`,
  `elideGoWrapperPanicHandOff`), and by 1.21.13, whose open-coded deferred
  calls keep their closures in slots apart (`neverd_go_enter_slots`), and
  by 1.18.10 behind a go command that builds in the module's directory (the
  test's `go build -C` is Go 1.20's); its Windows builds, translated,
  built with clang's MinGW target and run under Wine, print the same in both
  views, and its linux/arm64 builds translate and compile in both views. A
  deferreturn path two ways reach with registers apart it never reads, as
  go1.26.5's -N -l sync.(*Once).doSlow, states its recovery: only a join the
  path reads keeps it out. Native comparisons now cover Linux arm64,
  both macOS architectures and both Windows architectures. The arm64
  Windows runtime must retain the frame saved by `setjmp`. The Go 1.26.5
  `runtime.throw` control matched normal return and fatal exit without
  recovery on eight targets in runs 48941449310 and 48941817459. Android
  arm64 and iOS device builds have link coverage only. The mixed-result
  support described below requires proof of the result locations. A
  function translated alone returns every result where x86-64 ELF DWARF
  gives each registers (`resolveGoRegisterResults`); without that DWARF, and
  on arm64, Mach-O and PE, it returns only the results its callers in the
  run read.
  The test uses host threads to stand in for goroutines. The image storage
  provider must relocate pointers using PE base relocations, Mach-O rebases
  or ELF relocations, or place a fixed executable at its original address.
  Code addresses in Go data still refer to the original code. HighC prints the
  statements after a write barrier routine, which never returns, as if it did
  (dead code), and declares the runtime entries whose calls it rewrote.
  Translated Go starts no goroutine: a `go` statement stays a call of
  `runtime.newproc`, which the support library does not stand for, so the
  program does not link. A cgo call goes through a `_Cfunc_` wrapper, which
  Go compiles under the stack ABI (`cgo_unsafe_args`) without the pclntab's
  assembly flag, so NeverD takes it for register-ABI code; its C function
  writes the result through the address of the wrapper's argument words. A
  function whose defer, panic and recover flow reads such a result keeps its
  readable form, analysis-only, with the reason
  (`goUnreturnedCallWordRead`); any other function still reads that word
  where nothing wrote it (the general "results written through an address"
  case of Go's stack results). The Darwin runtime calls libc the same way
  (`runtime.nanotime1` is `cgo_unsafe_args` over `libcCall`), so its callers
  that defer, panic or recover are analysis-only in the macOS Go probes. Running cgo would need the wrapper's
  argument words in C and `runtime.cgocall` from the support library. A hardware fault
  in translated Go, such as a nil dereference a deferred recover would stop,
  ends the program where Go would panic.
  Go code on its stack-based internal ABI (386, arm, amd64 before Go 1.17)
  states no defer, panic or recover: `goSourceFlow` keeps such a function
  readable with the reason. Go 386's own C drops ABI0 results, which its
  callers' frames receive, so that lowering would need those results first.
  Go 1.18 through 1.20 support recovery of `panic(nil)` with a matching
  build record and pclntab. Later runtimes need the type descriptor for
  `*runtime.PanicNilError` and the effective `GODEBUG=panicnil` setting.
  The support library reports a fatal error without that evidence.
- **Whole-image LLVM C traps in small Go returns.** Fixed (keepBlockedBodies):
  a function that sets only a byte of its result register, as
  `runtime.f64equal` does with SETNP into CL, returned `(x_known ? x :
  __builtin_trap()) | flag` because its shard ran no optimization: any Go
  function's table (Missing lowering, which no emitter completes) made the
  whole shard's input contract invalid, so InstCombine never dropped the
  masked unknown bits (204 of 249 shards of the Go 1.26.5 image). Only the
  blocked functions now keep their bodies; the shard's others get the
  function-level passes. LLVM C also prints missing state none of whose
  observed bits it decides as the constant those bits hold
  (collectObservedKnownBits), optimized or not. Open: those functions still
  miss the call-graph passes (GVN and the rest of the function
  simplification pipeline), which registerOptNoneInterproceduralGuard turns
  off for a module holding an optnone body, so a function's optimization
  still depends on its shard. The bundled LLVM's DemandedBits crashes on a
  loop's swapped joins (`getDemandedBits(Use *)`), which the observed-bits
  walk avoids.
- **MinGW's SEH-based C++** (`__gxx_personality_seh0`, 15 pads in the GCC
  mingw32 `-O0` probe) lowers through `neverd_eh_mingw_x86_64.S`, and Rust's
  windows-gnu pads load (`parseMinGWLSDA`); the MinGW lane matches every C++
  fixture under Wine. The whole-image C of all four
  corpus probes compiles for its own target in both views (`clang
  --target=x86_64-w64-mingw32 --sysroot=<sysroot> -fsyntax-only`; a host
  target stops at the first missing Windows header and hides the rest):
  LLVM C had 109, 30, 14 and 4 errors, HighC 96, 61, 96 and 31. HighC's
  SEH regions (the CRT startup's) print as `__try`, which Clang compiles for
  a MinGW target only with `-fms-extensions` and GCC not at all; the unit
  does not say so.
- **Rust beyond x86-64 Linux.** The Linux arm64 and Intel macOS replays
  matched the unwind and abort fixtures in runs 48927914089 and 48932384468.
  Windows x64 matched the optimized MSVC fixture. Windows arm64 matched
  16 abort comparisons in run 48934102950. Run 48965528604 matched
  the C++ scalar catch and Rust unwind in both views and both optimization
  levels, with a native Rust outer function and again with both functions
  translated. The full Rust driver exports the PDB-named drop glue.
  Nested ARM64 protected ranges and ARM64 GS dispatch remain open.
  Android arm64 under QEMU with Bionic and iOS Simulator each matched
  42 comparisons. The iPhoneOS build linked 22 programs. Android and iOS
  hardware execution remains open (not required for #2995). The i386 lane
  matches two of four Rust fixtures, MinGW all four and armv7 none, for the
  causes under "32-bit lane residue". See docs/testing.md.
- **MSVC whole-image C.** Both views of three MSVC images compile at
  `-O0` and `-O2` with SDK headers and comments removed. The two startup
  routines with C-specific SEH remain analysis-only. The selected scalar
  fixture also exercises the UCRT inline `printf` definition. An open alias
  used to drop the printed integer on both optimized FH3 and FH4 paths.
- **macOS arm64 Rust `panic=abort`.** Run 48922832031 passed LLVM C and
  exposed a HighC link failure when a call and a vtable named different
  `core::ptr::drop_in_place<T>` instances. HighC preserves each mangled
  symbol, keeps the AArch64 X8 helper local to its unit, and shares the
  original image storage and relocated vtable entries across selected units.
  Native macOS 15.8.3 arm64 ran the Rust 1.93.1 original and both linked C
  programs with no argument, `callee`, and `here`. All three programs
  printed the same bytes and exited zero on the normal path. Both panic
  paths printed the hook once and ended with SIGABRT in each program.
  [Native replay and nine execution receipts](https://github.com/NeverSight/NeverD/actions/runs/48927997887)
- **Selected stripped Windows x64 FH4 functions.** Both C views recover the
  VS2019 `/O2` nested-catch function at `0x140001180`, its unwind destructor,
  and the exception-object destructor and copy constructors in its checked
  `ThrowInfo`. On Windows 10 build 19045.6456 the selected parent returned
  `-100` and recorded 11 cleanups on the normal path. An independently linked
  `0x1400010A0` advanced the count to 48. The nested throw caught the base
  type and returned 42 with 11 cleanups. The original probe also passed.
  The neighboring function at `0x1400010F0` has cookie offset 112 under
  `__GSHandlerCheck_EH4`. In the FH3 build it has offset 128 under
  `__GSHandlerCheck_EH`. Both require checking during search and unwind.
  Both plain-C views now check the live word at both phases for fixed
  frames. Runs 48960026900 and 48960026480 cover the actual generated
  probes and separate bridge controls. Ambiguous frames remain diagnostic.
- **Go whole-image C validity.** Go 1.26.5 Linux amd64, Linux arm64 and
  Windows amd64 corpus units compile in both C views. On Darwin the arm64
  symbolized and stripped images and the stripped Intel image passed C11
  syntax checks against macOS SDK 14.5 in both views. The six Darwin units
  previously produced 25 compiler errors in total. Import declarations,
  variadic stub identification, and record tags now agree with the SDK.
  These are whole-image syntax checks. Execution coverage comes from the
  linked source fixtures described in docs/testing.md.
- **Go mixed register and stack results.** On Linux amd64 with DWARF,
  both C views represent the distinct result areas of
  `runtime.(*Frames).Next`, `reflect.funcLayout` and `reflect.newAbiDesc`.
  Callers allocate storage for the stack results and consume the proved
  result registers. A linked fixture on Go 1.20.14 and 1.26.5 checks both
  result paths. Stripped bodies with indistinguishable machine code may
  implement different result signatures. Without evidence for the result
  boundaries the mixed-result projection remains unavailable.
- **Go record names and register results.** HighC uses C record identifiers
  even when `neverd_decompile_all` has no session image. The Go 1.27.2
  `internal/runtime/sys.OnesCount64` and `runtime.extractHeapBitsSmall`
  fixture uses matching declarations, definitions and result projections.
- **LLVM C bit casts of undef.** Fixed: when a scalar floating-point bit
  cast has no temporary, the generated C reads the zero chosen for LLVM
  undef in the destination type. Both directions compile and run in
  `LLVMCValues.OmittedFloatingBitcastsOfUndefHaveTypedResults`.
- **Go's darwin libc trampolines forward fixed parameters only.** Fixed
  (pairVariadicImportJumps): a function that is one direct jump to the stub
  of an import its C library declares variadic is that import's stub, which
  both C backends forward to the import. On darwin-arm64 the trampolines
  called fcntl() and open() with no argument at all. Selected direct-jump
  trampolines now pass both arguments and the optional operand in both C
  views on Intel and arm64 macOS (run 48928306720). In these binaries
  the underlying import entries are in `__TEXT,__symbol_stub1`. Selecting
  the trampoline or the stub directly preserves the tail transfer in
  both C views.
- **SEH local-unwind anchors.** Fixed. Both parent and handler targets
  reject a landing past folded work. The negative case in
  `LocalUnwindNeverEntersPastFoldedWork` checks that the search cannot
  substitute a later statement for the rejected anchor. The x64 optimized
  `xcpt4` regression also checks that the handler re-enters before the
  count reload when the last ordinary goto disappears.
- **Debug names of frame locals.** DWARF's `resolveVariable` takes offsets
  from the CFA, while LLVM C (`debugFrameVariable`) and HighC pass
  displacements from the entry stack pointer, 8 bytes apart on x86-64; PDB's
  frame-pointer offsets are a third coordinate. GCC -O0 frames (CFA frame
  base) therefore name the wrong slot: `scopes` names `outer`'s slot `total`.
  A name now names one slot, so the C stays valid; the lookups need one
  coordinate (the safety object model converts with
  `cfaOffsetFromIncomingStackPointer`).
- **Other image objects in single-function units.** HighC defines, and LLVM
  C reads through the image storage, every object besides those the program
  links by symbol: linked back into the program, a mutable global is a second
  copy. Objects with external linkage could be declared by symbol too. The
  loader tells copy relocations on MIPS only (`NEVERD_ELF_COPY_OBJECT`): an
  x86-64 or AArch64 object a non-PIE executable copies is no linked object.
- **AArch64 pair results through a forwarder.** Fixed (forwardedRecordCallees,
  record callees in returnsStructFields, omitted callees proven through
  forwarders): the macOS arm64 Rust lane's `Trace/BPT trap` was a translated
  catch's read of `catch_unwind::cleanup`'s X1. The corpus probe's HighC
  `main` placeholder at 0x93CC (a Rust drop flag in W19 that a landing pad
  reached from several invokes joins) is fixed: HighC copies a pad's joins
  before each call that unwinds into it and enters the pad from there. Open:
  the macOS lane awaits CI.
- **Landing pads read the state of the call that threw.** Fixed
  (`CFGBuilder::unwindsIntoCurrentLandingPadBefore`): one call-site row
  covering several calls into one pad shared a block, so both C views gave
  the pad the preserved registers the block ended with. A call that unwinds
  into a landing pad now ends its block. Open: in either C view, only a call
  enters a pad; an instruction that faults inside a call-site row, as code
  built with `-fnon-call-exceptions` expects to throw, enters none. The GUI's
  graph view (`neverd_cfg_json`, `DrawnBlocks`) draws a block that ends at
  such a call with the one block it falls into, as before the split.
- **AArch64 result storage in X8 at the native boundary.** Fixed
  (`AArch64ResultStorageC.h`, `stateAArch64IndirectResults`,
  `neverd_aarch64_call_with_result`): the macOS arm64 Rust lane's panic
  called `type_id` through its vtable with the result storage as an argument
  where native code takes it in X8. Executable C built for AArch64 now gives
  a function that takes the storage a native entry and calls code outside the
  unit through the support routine; Go code, whose R8 is an argument, keeps
  its own. Open: a function that takes the storage after eight integer
  parameters or a record, a call that passes more than eight integer arguments
  or a record beside it, and an arm64e authenticated call that passes it are
  left out (an entry that copies the storage to the stack would serve the
  first); the macOS and Linux arm64 lanes have run neither on CI yet.
- **Code addresses in LLVM C's image storage.** LLVM C names the functions
  the code slots of the image objects its code takes the address of hold
  (`neverd.image-code`), for objects the debug information sizes; an object
  without such a size (a stripped image) keeps its code slots pointing at
  the storage's copy of the code, which does not run.
- **Landing-pad entry zeros as call setup.** MedSSA's 0 for a register the
  unwinder leaves unspecified counts as a call leftover (MedCallLeftovers),
  but where constant folding replaces it, an unknown callee on a GCC AArch64
  cleanup path takes it as an argument (x3, x4 of a `std::function` manager
  call): harmless at run time, noise in the C.
- **Public entry points.** The SDK's units name the support files they call
  into (`neverd.support` note, `neverd/sdk/SupportNote.h`); libneverd embeds
  them (`neverd_c_support_file`), `neverd decompile --support-dir` writes
  them, and the workbench's Create C file writes them beside the C from the
  worker's `support_files` (the engine's own files). A Go unit says its C
  takes the C calling convention where Go code calls the original by Go's
  ABI, so a native Go caller needs a wrapper (`neverd.callable`); no such
  wrapper is written (a Go caller of translated C is no qualified boundary).
  Open: LLVM C keeps the thunks of a definition it leaves out while writing
  it (unused static functions) and the routine's declaration.

## 7. Performance: where a whole-image decompile spends its time

- LLVM route after `223fdd0ff1`..`756dff611a` (12-10): liblua 323 s -> 34 s,
  libpcre2 -37%, libzstd -25%, bash -15%. What remains in liblua, libzstd
  and bash is PHI incoming recurrence proofs that run to their 65536-unit
  budget: exact speedups are constant factors only (any memo across queries
  changes where a proof exhausts). Go c-shared and PIE probes (105-116 s)
  spend about half their time in the LLVM C writer's `ScalarizerPass`,
  which runs twice over every function of a module with vectors; most of
  it is insertelement chains, `Value::setName` and dead-instruction
  deletion, and value names cannot simply be dropped (the writer reads
  `isCallClobberName(Inst.getName())`).
- `reduceLateGotos` DCE reruns on bash (12-10, one thread): 3,665 runs,
  5.9 s. The phase-4 runs change nothing 98% of the time (1.0 s) and the
  closing run 84% (0.7 s); no exact test predicts the no-op runs yet.
- `neverd decompile bash` on one thread, CPU-time sampler (2026-12-06):
  43.6 s. MedToHigh conversion 42.6%, C emission 21%, source MedIR
  preparation 13.5%, MedIR 12.8%, LowIR 4.9%, `tableValuesMatchAtUses`
  3.8%. The sampler loses samples when several threads run (one ITIMER_PROF
  signal per tick), so read thread-parallel shares from a one-thread run
  and serial stretches from the "<= 2 sampled threads" table.
- At eight threads the run takes 10.1 s. Serial parts: the HighC writer's
  unit passes about 2.1 s (`writeIncludes` 0.46, `collectImageObjects`
  0.44, `prepareRecordDefinitions` 0.35, `writeForwardDecls` 0.28,
  `collectMemoryTypes` 0.21, `prepareFunctionIdentifiers` 0.12), the source
  MedIR preparation about 1.15 s (`recoverModuleCallAbi` and its serial
  `recoverCallAbi` loop, `prepareRecoveredSourceStackAccesses`,
  `foldGuardedUndefinedArms`), and a 0.5 s jump-table tail in LowIR. The
  per-definition writing is parallel: 8.8 s of CPU, 1.1 s of wall time.
  `collectImageObjects` already runs its cursor-storage walk per function
  on the workers with an ordered merge (`ReadCursorStorage`); the other
  unit passes call writer helpers with unlocked memo maps
  (`ResolvedCallTargets`, `ImportSlotIdentifierAt`, `ReferenceIdentifiers`)
  and allocate identifiers in walk order, so a parallel split must keep
  both in an ordered merge.
- `eliminateDeadStmts` (4 threads, lap timers): 9.8 s over 6,329 runs, 2.4
  per function. One third runs in `convertOnce`, two thirds after
  `reduceLateGotos` phases. Largest: `iterativeDCE` 1.74 s,
  `forwardPrivateFrameLoads` 1.56 s (its across-join writebacks ran 3,673
  times and changed 42 functions for 0.38 s, 0.18 s of that building the
  flow graph), `zeroUndemandedUnknownBytes` 0.94 s, `preDCE` 0.77 s,
  `stripPrologueEpilogue` 0.47 s, the closing dead-assignment loop 0.45 s.
  A lighter cleanup between the late-goto phases would need an identity
  proof; none of the passes is idempotent by construction.
- Done: `callIdentifier` answers are kept per call address while the
  definitions are written (bash CPU -3.2%, 608-image A/B identical);
  `foldGuardedUndefinedArms` and the System V variadic store scan run per
  function on the workers (A/B identical); the forwarder fixed point probes
  the run's own bodies on the workers first (bash: 330 to 70 ms serial, A/B
  identical, CPU unchanged). Fixed on the way: the immutable frame replay
  now derives a BRK's NoReturn flag as the CFG builder does
  (`isNoReturnBreakpoint`), which `ImmutableNativeCalls` failed on dev
  without.
- Not a lever: mimalloc's purge delay (`MIMALLOC_PURGE_DELAY=-1` halves
  minor faults, same time).
- i386 call summaries landed (CallMayWriteGPRs for the run's own bodies,
  EAX/ECX/EDX volatile): 84 x86 PE images -60 placeholders, none new.
  Untested guard: i386 skips the callee closure and the whole-image seed in
  computeCallRegisterEffects, because building other callees proves their
  stack pops through nested callee graphs (a 2 MB 32-bit DLL was
  OOM-killed; the guard keeps it at 4.2 GB). Consequence: a
  restricted run (GUI F5, --func) gets no summaries for callees outside
  its selection, and prepareCallSummaries is x64-only. Lifting that needs
  a bounded i386 closure or a cheaper callee body for register effects.
  The security-failure helper of MSVC's CRT now returns the LONG
  UnhandledExceptionFilter leaves in EAX where its termination helper is
  summarized; no caller reads it, and the return-contract rules keep a
  value every path defines.
- LLVM route (2026-12-06, two threads, after the finite cover bound):
  libzstd 154 s, 149 s of it LLVM emission; `valueIsStableAddressOffsetImpl`
  and `phiIncomingIsRecurrentImpl` take most of it. Done: their memos,
  visited sets and pointer graphs and the PHI edge cache are hash
  containers (tuple compares were 18% self, `classifyPhiIncomingEdge` 12%):
  libzstd 305 to 204 s CPU, bash 280 to 177 s, outputs identical. Left:
  `lookupDef`/`lookupPhi` call volume, the class-level `StableOffsetCache`
  and `PhiRecurrenceCache` maps, and recursive walks that still copy
  `std::set` visited sets by value (`frameRoot`, `summarizeFrameDomainReach`,
  whose `ActiveFrameDomains` and `AnchoredPhis` are walked in key order and
  must stay ordered). The
  go1.16.15 darwin-arm64 cgo0 stripped opt probe's 826 s were a refusal
  cascade from a gap target given the wrong owner section (fixed in
  4ab53416e3): about 26 s now, still serial.
- LLVM route (2026-12-07, bash, two threads): 177.7 to 84.2 s CPU, 100 to
  46.5 s wall, every corpus output identical. 94d00a5cc6 keeps a
  recurrence's initializer answer for the rest of an address proof (the
  proof does not cache sub-proofs through PHIs, so it met the same PHI
  along every path: 16 million walks, 99.4% repeats); 533210fcdc makes the
  checks a shard gives bodies other shards write once per unit (each of
  about 150 shards rescanned every operation of the unit). Left, by
  inclusive share: the address-offset proof itself 24%;
  `collectIndexedGlobalBase` 18%, most of it under
  `isInductionRodataStringBase`'s per-function scan of every LOAD/STORE
  through `phiIsSelfRecurrent`; LLVM's optimizer 17%; the LLVM-C writer
  9%. Every shard still declares every function (`declareFunc` 1.7%):
  declaring on demand would change which of two same-named functions
  gets the suffix.
