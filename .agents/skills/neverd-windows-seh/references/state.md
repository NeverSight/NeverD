# State of Windows SEH work

Basis: `dev` at `8f1b084dd2` (2026-11-18) plus the commits named below.
Update this file when an item closes or a new gap is proven.

## What an SEH callback can see (2026-12-29)

A filter runs before the unwind. When one filter writes a local and resumes
the search, the next filter and any termination handler can read the new
value. A saved argument is interchangeable with the parameter only while
both keep the same bytes. A store through an alias, including a partial
store, can separate them. Where a callback stays out of line, the original
frame layout must survive. A filter nested inside a termination handler may
need that handler's own frame. In that case keep the handler call when its
parent frame is known and the unwind introduces no jump across the call.

The expression in an `__except` clause evaluates each effect once. Folding a
load through a temporary needs the same address, width and memory state as
the write. A register holding a pointer into the frame is distinct from a
pointer loaded from the frame, which can lead to shared memory. The x86
registration may put the exception pointers below its saved stack pointer.
Only the exact runtime slot can justify the exception-information intrinsic.

Run `SEHFilterFolding.*`, `SEHCallbackMemory.*` and
`X86SEHDisplay.AFrameWithItsRecordInSlotsPrintsItsTry` in
`NeverDSEHTerminationHandlerTests`. The Wine check
`SEHSourceRuns.ACallbackReadsWhatAnotherCallbackWrote` rebuilds
`seh_shared_values.c` in HighC and LLVM C.

## Whole x64 images rebuilt from their exports (2026-12-23)

Every x64 image of the Windows EH corpus was exported whole in both views,
compiled with clang 23 and `-fasync-exceptions`, linked with the original
import libraries, `resources/c-support` and Microsoft's vcruntime140, and run
under Wine beside the original. At each of `-O0`, `-O1` and `-O2` the 132
programs of either view (`seh_probe`, `cxx_eh_probe`, `nested_collided`, `xcpt4`,
`xframe_eh_exe`) end with the original's status and transcript. Wine's own
`__C_specific_handler` fails the originals too, so the Microsoft runtime has to
stand beside each program. `NeverDSEHSourceRunTests` does the same in the
repository for eleven programs of our own, some in assembler text.

The corpus holds few faults and few odd jumps, so generated programs came next:
SEH functions of random shape, built by eight compiler profiles (clang and two
MSVC versions, `/Od` to `/O2`), exported and run in both views. Their failures
were reduced and each cause fixed. Random control-flow graphs did the same for
the LLVM C printer alone (`LLVMCValues.EveryBlockPrintsWhereItsPathsLead` holds
what they taught). Both generators are private; a new failure needs a fixture or
a drawing here.

What a rebuild needs from its compiler:

- `-fasync-exceptions`. Without it clang sees no fault in a `__try` and drops
  the handler. A MinGW target needs `-fms-extensions` for `__try` as well.
- For ARM, a clang that has `__try` for Thumb: 23.1 does, 21.1 does not.
- `-force:multiple` for lld-link where a unit defines the thunk of an import it
  also reads through its slot.

Faults of clang itself, which the printed C avoids. MSVC has none of them:

- A value or a constant live over a fault stays in a register the dispatch
  overwrites: `optnone`, or `noinline` for the callers (`COFFSEHFaults.h`).
- Code behind a jump out of a `__try` stays guarded: an empty `__try` where the
  jump lands (`COFFSEHStates.h`).
- `AbnormalTermination()` reads 0 in the inner of two `__finally`s that one exit
  leaves: a clause no path reaches normally does not ask.
- A `goto` out of a `__finally` crashes the compiler, and a `__finally` nested in
  another reads the outer one's variables at a wrong place
  (`COFFSEHTransfer.h`).
- On 32-bit x86, inline assembly in a function that hands a realigned frame to
  its handlers ends in "Interference usage of base pointer/frame pointer". The
  divide error is a function of its own for that reason.

An optimized original built by clang can have the first of these faults, so it is
no reference for a program that keeps values over a fault. Write such a program
with volatile objects, or compare with an unoptimized or an MSVC build.

What the runs found:

- `setjmp` was handed the original's frame. It takes the running function's own
  EstablisherFrame (`MedSetjmpFrame.h`), and inside a C++ state the call goes
  through `neverd_eh_msvc_setjmp` with an entry in the table's `jumps`.
- HighC lost 110 functions' scopes in 58 images to its block layout. It now
  tries three layouts, gathers the runs of a range and enters a `__try` from
  outside through a selector. No scope is left out in x64, ARM or ARM64.
- `attachSEHFinallyBodies` sent some exits past the wrong handlers. The
  generated programs of `SEHExitRoutingTests.cpp` are the check to extend when a
  new exit shape appears: reading the corpus found three of the eight errors.
- An LLVM C handler that unwinds into its parent now returns the address, and
  the parent's `__finally` goes there. The unwind passes a null result on, so what
  the code there reads of the result register is zero. Where the handler always
  resumes, the jump had lost every value its way assigns, and a function with one
  range left its `__finally` by a bare `goto`, which crashes clang.
- A GS record with the unwind bit alone is complete for a frame that only has
  destructors.
- A read nobody uses, `(void)*p`, and a write of what is there, `*p = *p`, were
  dropped although a guarded one asks whether the page is good. Both stay in COFF
  images (`MedProbingLoads.h`). ELF, Mach-O and Go output still drops them, and
  with them Go's nil checks.
- A load or store in guarded code was a plain access in LLVM C and native IR, so
  a handler could see the memory in an order the program never had
  (`MedLLVMGuardedAccesses.h`).
- An operation lifted to several LLVM blocks, as a division with its check, left
  everything behind it outside the `__try` (`MedLLVMBlockHomes.h`).
- A failing division trapped with another exception code. It raises the divide
  error on x86 and x64 Windows (`LLVMX86DivideError.h`).
- HighC dropped a call whose result nobody reads where a cast stood around it.
- The entry of an interrupt, and Go's `asyncPreempt` and `debugCall`, save the
  registers of the code they interrupt. A function that stores both R10 and R11
  as it was entered with them is one of these (`keepsInterruptedRegisters`): its
  stores stay, and both views read the registers at its start.
- A value the machine state does not give trapped in LLVM C each time its
  `__try` was entered. It traps where the pad uses it (`slotExceptionPadValues`).
- Frame proofs lost facts to the x87 hand-over, to jump tables in handler code,
  to a scope over an epilogue or over no code, and to array writes beside the
  saved frame. Each such function printed without its `__try` or kept a call of
  `_local_unwind` C cannot make.
- The runtime's own copy of `_local_unwind` in ntdll, ntoskrnl or a static C
  runtime was a function like any other. Its code now identifies it.
- A `__finally` with several jump targets prints one numbered transfer for all of
  them.
- LLVM C relocated an address again after a reload from the frame, passed raw
  image addresses to `%s` on Win64, and ran a protected Itanium call that had
  returned into its landing pad in 726 places of 36 Rust and C++ files.

What the export of a whole kernel found next (ntoskrnl 19041, both views, and
clang's syntax check of each):

- A callback takes the frame of the function it guards. Where LLVM C had no
  proof of that frame it passed the frame of the compiler that builds the C,
  also to a callback that reads it. It now lowers no scope of such a function,
  and HighC prints `#error` before a filter it would call without the frame. A
  callback that only leaves its frame where a callee may take it reads it too.
- An x64 function with a frame register keeps its EstablisherFrame over
  `_alloca`. The proof took the move of RSP for a move of the frame, so HighC
  called the filters of four kernel functions without a frame and LLVM C with
  the wrong one.
- A handler nested in an ARM64 handler takes the frame its parent took: X1, or
  the X19 a `/GS` parent's handlers inherit. LLVM C passed 15 of them in the
  corpus the compiler's frame and lowered no scope of the 15 `/GS` ones.
- HighC's view of one function (`--func`, a session) prints no filter beside
  it and called each with the exception pointers alone, dropping the stores
  only the filter reads. The view now knows its filters' form
  (`CEmitterOptions::KnownCallees`) and passes the frame as the whole image's
  export does.
- An x64 exception with an error code enters its handler with RSP on a 16-byte
  boundary, not 8 past one as after a call. The handler's own unwind record
  says so where a machine frame with the error-code bit is all that precedes
  its first instruction (`x64EntersBelowAnErrorCode`), and the function is
  then entered like a process: aligned, on no return address. The `movaps`
  saves of 18 kernel entries (`KiPageFault`) failed their alignment check
  before, 132 checks in HighC, and LLVM C ended each function there.
- The words a processor exception pushes (RIP, CS, RFLAGS, RSP, SS) stand
  where a call leaves its return address and the home slots of four registers.
  Both views read them as storage nothing sets: 83 kernel entries tested the
  privilege level of an uninitialized variable in HighC, and LLVM C folded the
  test away with the path it guards. The entry's record locates the frame
  (`x64EntryMachineFrame`; one declared behind the first instructions counts
  only if none of them moves RSP, which tells `KiRaiseSecurityCheckFailure`
  from the `Zw*` stubs that push such a frame), and both views copy the words
  the function reads, or hands to a routine with the trap frame's address,
  from the stack at the entry (`MedFunc::EntryFrameWords`,
  `ExceptionEntry.TheProcessorsWordsAreReadFromTheStack` runs the exports
  behind a real `iretq`). None of them is a parameter.
- Code that resumes a saved context jumps to a routine with RSP at the record
  it reads. Its aligned accesses prove that no call entered it: each would
  fault behind one (`functionEntryKind`, `HalpLMStubForVM` and the last part
  of `RtlRestoreContext`). Both views stopped at the first of them. A function
  that returns by the word it was entered on was called, and keeps its check.
- A block of a range that the optimizer laid out behind the range's end marker
  printed behind the `__try` in LLVM C. Four kernel functions raised
  `ExRaiseDatatypeMisalignment` outside the `__try` that catches it, three of
  them in C that compiles. Such a range prints block by block
  (`sehRangeLaidOutApart`).

Open:

- ARM32 and ARM64 SEH exports have been cross-compiled. Their native
  Windows runtime behavior still needs verification. ARM64 C++ frames
  with unproved nested tries, a `/GS` cookie or computed continuations
  still refuse. ARM32 has no Microsoft C++ funclet bridge. Both plain-C
  views retain a compile-time diagnostic on those frames even if comments
  are stripped. Check `WindowsEHCorpus.AnArm32CxxFrameNeedsItsOwnDispatchBridge`
  for the distinction between a C++ frame and an ordinary SEH scope.
- LLVM C leaves 14 functions without their `__try`, each with its note: 10
  clang-cl ARM64 `/O2` ones and 4 clang-cl x86 ones.
- A user-mode function with `_alloca` and a scope table comes back in both
  views, built by MSVC or by clang: four functions (a filter that reads a
  local, one given an address, a `__finally` that reads and writes, an
  allocation between two scopes) print the original's text when rebuilt at O0,
  O1 and O2, from MSVC 14.29 and 14.51 and from clang at every level
  (`SEHSourceRuns.AnAllocationOfAComputedSizeKeepsItsScopes` runs clang's).
  Clang steps RSP by the home area around every call of such a function, in
  the `__try` and in the handler too, so a handler resumes with more than one
  RSP: both views address the frame through the frame register and never name
  that RSP (`lowSEHFrameUseAdmitsUnreadEntrySP`).
- The page probe must be code of the image, as the static `chkstk.obj` MSVC
  links: a program that imports `__chkstk` calls a thunk no byte
  authentication reaches, and a name alone bounds no allocation. Such a
  function is refused ("observes a physical CALL return slot", or the frame
  proof where the allocation follows a handler). A test bench that links the
  probe as an import reports refusals real programs do not have.
- 32-bit x86 programs do not come back as the original in either view. HighC names
  filters it does not print and loses an `__except` arm's assignments, both views
  shift the arguments of a cdecl `printf`, a frame with a constant filter is not
  recognized, and LLVM C prints string data as an undefined `unk_400000`.
- A native rewrite of a 32-bit registration frame still traps where a division
  fails: the frame proof admits no inline assembly.
- A save of a callee-saved register whose slot's address a call takes is one
  decision in MedIR and another in HighIR. MedIR keeps it a store unless the
  call is of the function's own handler or the callee's body bounds what it
  reaches (`markCalleeSavesNoCalleeReads`), and LLVM C then stores an
  unrecovered value, which traps at entry. HighIR's own strip drops such a
  save of any register but the frame pointer and the link register
  (`stripPrologueEpilogue`), so HighC prints no store there. Where the callee
  is unknown the two views still differ.
- A table at its distance from the image base (`[r14 + rsi*4 + RVA]`, r14
  the base) is that table's address in both views
  (`LowToMedConverter::propagate`,
  `SEHSourceRuns.TablesAtADistanceFromTheImageBaseMoveWithTheImage`). Before,
  749 lines of the kernel's HighC kept the original's RVA, and a rebuilt
  HighC program printed other numbers without a word while the LLVM C one
  faulted. The base is found through copies and joins by the solver of
  `propagateInvariantConstants`, asked as a query
  (`forEachInvariantConstant`): that solver replaces nothing in a function
  with exceptional edges, which is where most kernel functions kept the base
  in a variable. A table in a section of code keeps its distance: HighC
  prints a raw address for a place in such a section that no symbol names,
  and LLVM C copies the whole section. So do the tables of the function's
  own switch, which names its selector as an operand of the addition that
  holds it (`JumpTableSelectorUseRef`): rewriting that addition loses the
  switch ("indirect targets not proved"). Left: an RVA a function reads from
  the image's data and adds to the base, and the reads that lead into code
  sections. With the tables named, LLVM C refuses five kernel functions it
  printed with the stale distance before: three call through a table entry
  ("pointer-table load used as an indirect-call target ... has no complete
  code-slot role") and two address a table of pointers it cannot tell apart
  ("ambiguous pointer-table address"). HighC prints all five. Three others
  LLVM C refused before now come out.
- A thunk that only hands its arguments on to a routine one of them names
  (`sub rsp,38h; mov rax,[rsp+60h]; call _guard_dispatch_icall; add rsp,38h;
  ret`, the kernel's `Xdv*` verifier thunks) passes its registers through:
  `forwardsIndirectly` and `forwarderEntryReads` take the call form, a stack
  argument as the routine, and a dispatcher's call
  (`Win64CallContract.AThunkHandsOnWhatItsCallersPass`). Before, both views
  called the routine with no register argument, or with the copied stack
  arguments in the registers' places. A stack argument stands behind all
  four registers on Windows, so a thunk that reads one takes them all and a
  caller that reads one of its own passes on the registers it leaves alone
  (`LocalRegisterEffect::ExactStackArgs`; the kernel's
  `IovBuildAsynchronousFsdRequest`). The
  call-register solve alone says which functions forward
  (`argumentForwarders`, `MedFunc::ForwardsArguments`); call recovery only
  follows it. A function that calls its routine and then does more
  (`return routine(a, b, c, d) + 1`) still passes what it sets itself.
- LLVM C refuses a function that passes "the address of a read-only table's
  element, or null" as an argument (`ambiguous reachable read-only table-base
  address`); HighC prints it. Seen in a test program's `main`.
- Where a handler's unwind resumes the parent, HighC reads the result register as
  the ordinary way left it, not as zero. Both views do the same to a callee-saved
  register with several definitions: the machine finds the value it had at the
  protected instruction. Hand-written code shows both. No caller in the corpus
  reads such a result.
- Where ordinary code of the parent calls such a handler directly, LLVM C ignores
  the address it returns, and HighC prints the runtime call. The corpus and the
  kernel hold no such call.
- Two kernel routines the context-restore code jumps into (`HalpLMStubForVM`
  and a part of `RtlRestoreContext`) still fail the alignment check of their
  `movaps`: their records lay a saved context out, which says nothing of where
  the stack pointer stands.
- LLVM C prints 0 for a word of the processor's frame that a small entry only
  reads (`neverd_interrupt_return(…, 0, 0, 0, 0)` in one kernel function):
  the storage that stands for the frame holds no incoming word.
- Not covered: a switch only a `_local_unwind` target leads to, and a `__finally`
  whose handler unwinds into the middle of a try that lies in pieces.

## Runtime slots in read-only PE backings (2026-12-18)

After `746fa182e9`, the HighC backing fold turned 576 reads in 96 images
into zero, counting both modes. The PE load configuration identifies each
word as CastGuardOsDeterminedFailureMode. A zero initializer need not have
a relocation. `6841920f88` checks the full byte range before folding a
backing or treating mapped bytes as text. Test the mapped value after a
write as well as the initial value and an adjacent ordinary constant.

Both C writers now keep live loads even for scalar folds outside the
mapped backing. In 156 x64 images a complete six-byte leaf jumps through
GuardCFDispatch. An ordinary C call can overwrite incoming RAX and add a
return address. Require the exact instruction, leaf unwind record, slot
and matching tail in the IR before emitting a RIP-relative jump. The
1,248 whole-program and single-function bodies passed 18,720 Windows
x64 checks with clang-cl /Od, /O1, /O2, /Os and /Ox. Each test used the
initial, updated and restored slot and compared register and stack state.

In 48 ARM32 routines the original Thumb sequence calls the check in R3
before calling the saved target. Preserve the check and the original
target even if the check changes the memory it came from. Compare the
ordinary, updated and rejected paths. The 384 emitted sequences passed
5,760 checks against the original instructions under Unicorn, across
five Clang optimization levels. This covers Thumb execution only. These
48 routines are independent of the 48 conditional guards below.

## LLVM C single-function views of Win32 xcpt4 (2026-12-18)

In the six no-GS x86 xcpt4 views of the nested cleanup, the source
registration lowering counts 41 protected calls. The IR check counts 47
because it includes six invokes on the nested cleanup paths. The native
rewrite still fails its contract. Increasing the recorded count alone
changed all six outputs in a trial. Keep the native check strict until the
complete lowering and its unwind behavior have independent evidence.

`26997ad270` distinguishes a read-only contract refusal from a failure
after a transform. Only the former can pass the verified input and its
source observations to the transactional fallback without re-emission.
`db58233dee` releases the clone map after rebinding the source handles,
retaining it through any diagnostics that identify omitted definitions.

The optimized and raw sweeps of the 384 images matched all 1,536 files
from `0dc4bb9725` byte for byte, including the 48 guarded uses in each
mode. The 457 HighC application bodies still match the second Windows run
below. This comparison reuses that run's execution records.

## HighC Win32 application runs (2026-12-18)

[All 300 comparisons](https://github.com/gmh5225/test_mac_intel/actions/runs/50261897882)
matched the original process status and complete transcript. The 12 applications
contributed 457 generated function bodies. Test82 and Test90 use the original
C++ fixtures from the public corpus. The harness also supplies the CRT, the
output adapter and the PE registration data. This checks each application
from its generated entry through all 90 test lines, including original skips.
It does not rebuild the CRT or establish the behavior of uncalled routines.

[A second Windows run](https://github.com/gmh5225/test_mac_intel/actions/runs/50272953252)
after merging the Fast changes through `1c0fd1e84f` matched all 300 rows
and the same 457 function bodies. On that runner MSVC still crashed while
compiling the original Fast scheduler at /O2. The extracted worker loop
in `ebe5974a66` compiled successfully with the same compiler and options.

`feda7e23db` shares the filter return decision between HighIR and LLVM.
A void parent's EAX can still carry the filter decision. Dropping a merged
value left three undefined filter references in each of six optimized images.
[Keeping all registration returns](https://github.com/gmh5225/test_mac_intel/actions/runs/50259770688)
also passed the matrix but affected another 36 images. Use the exact filter
owner instead. Keep the same proof budget when reusing the entry size for
successive filters and keep the original order of captures and initializers.

`c34424b281` preserves the inactive-level constant when used as data, the
caller's nonvolatile registers on a handler continuation and the live parent
level at the seven verified EH3 or EH4 captures. A void return from an
outlined cleanup resumes the parent. A nested transfer leaving an enclosing
cleanup may already have run that cleanup during unwind. A jump back inside
its protected body needs no such guard. Keep the exceptional successor of
the resume call under Clang. Marking that call noreturn lost Test23's handler.

Across the 384-image Windows corpus, the optimized and raw sweeps each
retained all 48 previously verified guards. Compare the enclosing files
by SHA-256 in each mode as well as checking each guard expression. A
matching count alone cannot catch a changed predecessor or moved use.
The two sweeps changed only the 12 xcpt4 HighC programs. All 768 LLVM C
files matched their baselines. The provider-list reuse in `00d453cb72`
also preserved the rendered declarations of all 31 built-in libraries.

### Reproduction and earlier failures

Run the generated xcpt4 entry and its transitive C functions. Use the
original C++ dependencies for Test82 and Test90, a printf adapter and
the target CRT. Compare the exit status and the entire stdout after
normalizing CRLF. Verify the 90 test lines, including the original
skips. The raw and optimized HighC inputs produced identical translation
units for all 12 executables. The compiler matrix uses clang-cl 20.1.8,
Od, O1, O2, Ox and O2 without inlining, each at default, 4, 8, 16 and
32 byte stack alignment.

[The baseline](https://github.com/gmh5225/test_mac_intel/actions/runs/49730948985)
lost an ordinary -1 store in Test3 on three optimized EH3 inputs.
The filter read zero. A matching constant alone cannot identify a
registration store. HighC checks the instruction
address and width for a negative state store after installation.
[The next run](https://github.com/gmh5225/test_mac_intel/actions/runs/49732094170)
reached Test19 in all 24 configurations.

HighC also reuses the LLVM C register preservation for an empty
accepting handler inside a single cleanup without a stack record.
Isolating [Test81](https://github.com/gmh5225/test_mac_intel/actions/runs/49733579136)
and [Test88](https://github.com/gmh5225/test_mac_intel/actions/runs/49734270828)
showed caller corruption in all eight controls for each. Preserving
EBX, ESI and EDI in both allowed the caller to finish.
[Tests 79 through 90](https://github.com/gmh5225/test_mac_intel/actions/runs/49735548573)
and [Tests 1 through 18 plus 27 through 68](https://github.com/gmh5225/test_mac_intel/actions/runs/49735978867)
each matched the original lines in 300 isolated comparisons.

[The full entry](https://github.com/gmh5225/test_mac_intel/actions/runs/49735670638)
still diverged first at Test19 in all 300 trials. A return in an
outlined finally must leave its parent. Compiling only that helper
[with MSVC](https://github.com/gmh5225/test_mac_intel/actions/runs/49732789736)
moved six failures to Test20 and two to Test23. Check the seven
registration captures and their unwind callbacks against the new
frame. [Tests 69 through 78](https://github.com/gmh5225/test_mac_intel/actions/runs/49737382143)
returned zero in all 300 isolated runs, but Test71 and Test72 differed
in every transcript. Making the local flags volatile alone
[did not repair them](https://github.com/gmh5225/test_mac_intel/actions/runs/49736238565).

## Win32 entry saves and nested cleanup state (2026-12-15)

The 122 remaining raw LLVM C diagnostics in 50 functions were stores of
incoming registers. Walk every use of the private i386 frame, including
integer addresses which keep all 32 bits. Follow normal and exceptional
edges from the instruction after the store, including loop backs. A
covering write must write every byte, with no aggregate padding. Keep
the store on an escape, an ambiguous address, a partial proof or budget
exhaustion. An independent byte walk found 90 slots with no overlapping
load, 24 read only before the store or on another path and eight fully
overwritten before any read. Volatile readback controls kept all 244
observations across the two selections.

HighC had six of the same saves under a different diagnostic. The sole
read takes a constant argument written in the finally body. Check that
write and the path to the load. Twelve other functions need both sides
of a phi for an indirect call of puts or _controlfp_s. Include the target
in the read walk. [Windows run 49727649151](https://github.com/gmh5225/test_mac_intel/actions/runs/49727649151)
passed 4,872 trials with controlled targets and real exceptions.

On Win32, clang-cl could run the inlined inner cleanup twice when the
next instruction faulted. Test67 returned 3 instead of 2. Give the end
of the inner finally a compiler memory barrier. Align the synthetic
record inside its storage on Clang to keep the frame base available to
inline assembly. Keep FWAIT and the existing local optimization limit.
Preserve EBX, ESI and EDI across LLVM C handler returns with an aligned
record. Losing EDI in Test81 also broke the caller's next test at O2.

The final HighC frame and statement extracts matched the inputs of
[run 49722666575](https://github.com/gmh5225/test_mac_intel/actions/runs/49722666575),
[run 49722954636](https://github.com/gmh5225/test_mac_intel/actions/runs/49722954636)
and [run 49723350379](https://github.com/gmh5225/test_mac_intel/actions/runs/49723350379).
Test57 and Test65 through Test68 passed 68,208 trials across 25 clang-cl
and four MSVC configurations. The complete HighC parents passed 960
cross-target IR and object checks. Native HighC execution covered the
selected paths in a harness. The full LLVM C test suites in
[raw](https://github.com/gmh5225/test_mac_intel/actions/runs/49724786441)
and [optimized](https://github.com/gmh5225/test_mac_intel/actions/runs/49724872243)
mode matched all 90 original lines on each of 12 images at O0 and O2.
This includes five original skips and the C++ dependencies of Test82 and Test90.

Against f41d39fdef, 80 of 1,536 outputs changed. The remaining 48
ARM32 guards are unchanged in each mode. The Win32 source lost 122
unrecovered-value traps and 36 separate incoming-register traps. The
67 tracked functions passed 536 IR and object checks on 189 sites.
The 31 regression groups reported 12,122 passes and 62 skips, including
85 passes in the Windows EH corpus. All 36 i386 contract checks passed.
The four focused Win32 tests failed against the baseline. Two still
failed without the HighC registration change. All four passed together.

Keep the frame alias cycle set local to the active path. Reuse plain
pointer types only within the same header parse and for the same
unqualified leaf. All 31 rendered libraries were byte-identical.

## ARM64 nested reference catches on a shared FH3 frame (2026-12-15)

The last two optimized sites in the 1,017-site ledger throw a second
object at FP minus 40. Match the complete state graph, all four unwind
ranges, both constructors and their X0 behavior, descriptors, cleanup
targets and continuations. Keep the leaf destructor named only by the
throw record. Resume a local catch inside its owner. For a constructor
exception escaping that catch, give the enclosing catch-all its own
search frame and a single owner of the remaining cleanup.

[Windows ARM64 run 49612152303](https://github.com/gmh5225/test_mac_intel/actions/runs/49612152303)
passed 16 runs of the two original images. Both C writers, both
optimization modes and both selections produced 16 groups of parent,
catch and helper bodies. The 32 /Od and /O2 builds passed 1,536 trials
with real exception delivery, observed throw addresses and types, and
cleanup values 10 then 1. Input 31 returned 42. Other inputs returned
-200. An additional injected constructor escape returned -300. These
are instrumented function groups, with independent whole-image
diagnostics outside their scope. All 168 broken variants declined the
projection and 16 controls retained it.

Across 384 images, 8 of 1,536 files changed from the startup fix.
Only 48 separate ARM32 guards remain in optimized output. Raw LLVM C
also reports 122 Win32 stack writes in 50 functions. All 536 tracked
IR and object checks passed. The regression groups passed 12,097
tests with 62 skips, plus 36 i386 call contract tests.

## Windows startup reports that return (2026-12-15)

The MSVC startup error paths share exit with the normal return from
main. Keep the public entry parameterless. A stackless tail transfer
forwards ESI on Win32 and RBX on Win64 to the C body. An initializer
failure leaves the full low word intact. A successful lock overwrites
only BL on Win64. Match both error edges, the UCRT exit thunk, state
storage and exception tables. The EH4 report has two registration
levels. The Win64 cold range protects the second report and exit,
including direct entry from main. No assumption about the initializer
or termination of the reporter is needed.

[Windows run 49604704189](https://github.com/gmh5225/test_mac_intel/actions/runs/49604704189)
checked both selections, both writers and both optimization modes for
144 original programs. The 1,152 selections yielded 856 distinct
bodies per input, compiled at /Od and /O2. The 296,000 trials used
controlled CRT calls, actual Windows exception search and unwind,
and checked register inputs, partial writes, report counts, filters
and exit arguments. Whole-module specialization of TLS getter addresses
and constant main results was checked against the callee bodies.
These are tests of the translated startup functions with controlled
dependencies. They do not run an entire rebuilt CRT. All 1,152
negative projections rejected a changed register, argument, report
reason or import. The optimized corpus lost 484 missing-value
diagnostics, including 378 guards now covered by defined register
inputs. Keep the 48 independent ARM32 guards.

## Win32 onexit breakpoint continuation (2026-12-15)

Six initializers save the incoming ESI. If report(5) returns and INT3
continues, a second frame exposes that save, the original EBP and the
caller's return PC. Match both frames, all 187 bytes including resolved
calls, the guard pointer, the data storage and both UCRT imports. Keep
the three-argument entry, the original guard and the filter. The proof
for normal callers remains independent of this longer match.

Across 384 images only 24 outputs changed. Both writers, whole and
selected, optimized and raw, rebuilt at O0 and O2 matched all 65
instructions after relocation and 13,824 machine comparisons. This
includes 2,304 continuations and 1,152 table failures. All 216 changed
inputs declined the native form. Windows run 49593759386 passed 1,440
normal calls, 288 breakpoint continuations and 72 guarded callbacks
across 24 builds. The test query and report are controlled. The test
filter records its inputs and raises a private exception before the
invalid final return. Only the emulator checks its stack up to RET.
The optimized ledger has 486 sites left, including 484 startup uses
and two ARM64 object throws. The 378 open guards are unchanged.

## ARM64 frame loads at the end of a protected range (2026-12-15)

The xcpt4 handler reads two pointers at X29 minus 16 and minus 8.
Its final protected instruction is the epilogue's non-writeback LDP
of X29 and X30. A fault there sees the old frame. On success the next
PC is outside the scope. Keep the scope intact, including the legacy
one-byte end. Check the actual pair, unwind operation and frame slot
before using that fact in handler and filter SSA. A longer scope
disallows it. All 48 negative selections retained both diagnostics.
Eight equivalent aligned-end selections recovered both pointers.

Windows ARM64 run 49590127439 passed 5,120 checks of 16 generated
variants at Od and O2. LLVM C supplied its own __try and filter call.
HighC still describes an unstructured region. Its harness supplied
the dispatch, with the two emitted slots and filter. Both used a
controlled call in place of the original empty routine to raise the
test exception. A separate case passed a null second argument and
faulted before the protected range, as at the original call site.
The original binaries stopped at Test5 before reaching that site.
Do not count this as a complete recompiled-program comparison.

Only 8 of 1,536 outputs changed from fe92be5ef9, one definition per
file. Both modes lost 8 diagnostics. Of 1,017 sites, 492 remain, 440
conditional and 52 behind earlier stops. The 378 of 414 guards and the
48 ARM32 guards remain. All 536 transfer IR and object checks passed.
The local suite passed 12,092 with 62 skips and 36 extra i386 passes.

Run 49587963628 also passed 16 executions of the two unmodified ARM64
C++ probes. Their second throw remains unresolved in generated source.
In six x86 initializers both direct calls pass 0 or 1. Standalone
inputs greater than 1 still need the saved ESI on a resumed error path.

## An interior finally call returning a preserved pointer (2026-12-15)

On six optimized x86 xcpt4 inputs the body of Test65 and the alternate
handler both reload ESI. A store through the pointer can change its own
frame slot. Capture the word on the normal path before the local call
only with a proven common reload and no earlier overlapping write.
Publish it on return. Keep the handler's own load. All 30 edits to the
two loads, destination or preceding stores kept the checks in both modes.

Compared with 3b492ca88a, 24 of 1,536 outputs changed. There were 12
HighC and 12 LLVM C parent changes and 240 LLVM C filters with only
local renames. Optimized and raw outputs each lost 12 diagnostics.
Of 1,017 tracked sites, 500 remain, including 378 of 414 guards.
The separate 48 ARM32 guards stayed in place. The local test groups
passed 12,091 with 62 skipped, plus 36 i386 contract tests.

Windows run 49585855168 replayed the EH3 and EH4 LLVM C suites at O0
and O2. All 24 transcripts matched the corresponding 90 original lines,
including five skips. Test82 and Test90 retained C++ dependencies.
Run 49586796569 exercised Test65 through Test67 from 24 HighC outputs
in extracted frames. MSVC Od and O2, clang-cl Od, and clang-cl O2 with
16-byte stack alignment and function inlining disabled passed 1,152
checks each. In the aligned clang-cl 20.1.8 O2 control with inlining,
both old and new Test67 counted 3 instead of 2 on the nested fault.
With default alignment that compiler rejected the O2 extracted frame.
Keep these limitations separate from the successful full parent IR and
object checks. Neither control demonstrates end-to-end HighC execution.

## Shared returns and Win64 print calls after a local unwind (2026-12-15)

At an ARM64 return owned by a parent exit and a handler, move the
certified return word to their common entry. A normal predecessor or
an independently named target disqualifies it. Windows ARM64 run
49576839560 observed X0 on 128 real CRT transfers. In a separate test
it ran 96 emitted variants 3,072 times. The generated transfer test
intercepts the handler's CRT request and executes the parent's context
restore. Selected LLVM C parents declare an external integer result for
void cleanup bodies. The test supplied a nonzero unused result there.
Adding a normal predecessor retained its original X0 on all 12 inputs.

Win64 can reuse the first outgoing stack slot for a count. A handler
can skip its last store. Both arms after the resume use the count
reloaded into RDX, with a format consuming at most one anonymous word.
Match both forwarding routines and the options lookup before dropping
the speculative third argument. The store remains. Windows x64 run
49575164459 passed 2,048 checks of emitted statements from the resume
point, with MSVC and clang-cl. All 32 mutated outputs retained a stop.

Against 94aabbde43 the 1,536-file sweep changed 40 definitions in 40
files. The optimized outputs lost 16 diagnostics and the raw ones 20.
Of the 1,017 tracked sites, 512 remain. Of 414 conditional checks, 390
remain. The separate 48 ARM32 checks are unchanged. There were 12,090
local passes and 62 skips, plus 36 i386 contract passes.

## ARM64 empty callback tables and split cleanups (2026-12-15)

A BL after a void call can still have an unobserved register input.
Require the complete pair of table boundaries, the actual loop, spills
and reloads, and a caller that overwrites W0 before any use. Only fill
that source argument. The call and its potential unwind stay in place.

The first Windows replay found 16 HighC variants missing both cleanup
clauses on the returning branch of four parents. The same two handlers
cover a separate non-returning block. Recover those ranges before early
return folding. A callback fault must run the inner release before the
outer one. A fault on the normal release belongs to the outer scope only.

Against a658e38abc the 1,536 outputs changed in 64 functions across 64
files. Sixteen diagnostics disappeared in each mode. The original calls
ran 1,120 times with varied registers and 288 mutations kept the fallback.
Windows ARM64 run 49568426696 passed 8,192 checks over 128 source
variants with controlled imports, including five fault positions. The
rebuild on the refreshed base produced identical sources in all 1,536
files and the standalone table, cookie and leaf checks.

The optimized 1,017-site ledger still has 528 entries. All 432 startup
entries depend on an external contract. Reversing the assumed low-byte
return brought back every one of the 184 modeled exclusions. In 10,368
runs of the original startup and reporting instructions with controlled
imports, 5,184 reached the interrupt and 5,184 reached the exit argument.
Its upper bytes can depend on the entry register. Preserve these checks.

## ARM64 stack cookie calls and failure code (2026-12-15)

The caller reserves its cookie through a BL. Its matching check reloads
the slot from SP+8, decodes it relative to SP, and compares it against
the current global. On success it preserves X0. On mismatch it passes
the decoded value to the second comparison. Require both helper bodies,
the inverse epilogue, the only normal return and the whole reporting
chain. Even a direct branch to a candidate entry proved insufficient.
A self-call in the reporter passed that test. Match the final routine
and keep W0 equal to 2 at the fast-fail BRK.

Expand the pair only for source projection. Keep the physical BL for
the unwind convention or it will count the 16-byte allocation twice.
An analysis-only flag added to every projection also reintroduced
entry-register reads in LLVM C. Preserve the original flag instead.

Against 167cae29ef the 1,536-file sweep changed 92 files. Of the 1,920
changed definitions, 64 are parents, 40 are memory helpers, 92 are
failure routines and 1,724 move a handler's offsets by 16. The latter
cover 431 callbacks. Four parent frame placements and two optimization
levels checked 14,752 compiled address expressions. All 1,698 mutations
kept ordinary call handling. The 16 parents lost 102 diagnostics in
each mode.

[Windows ARM64 run 49562776862](https://github.com/gmh5225/test_mac_intel/actions/runs/49562776862)
ran the extracted pairs and their comparisons with controlled frame
storage and an observed reporting call. All 101,376 checks passed.
With the emitted terminal routine enabled, all 256 children exited
with 0xc0000409. The linked images contain the W0 setup next to BRK.
The same run repeated the leaf, filter and cleanup drivers. The full
128 parent bodies compiled to verified IR and objects at /Od-equivalent
and /O2. This does not establish whole-program equivalence.

544 sites remain in the original 1,017-site ledger. There are 472
conditional paths, 70 behind stops or without a usable edge and two
dispatch edges. None is locally direct in the current model. The
throw object in two ARM64 catch funclets is live on input 31. Do not
classify them as dead. Keep the 406 remaining guards under open call
contracts. A fixed AL result removes 184 of them in an experiment,
but the opposite result brings them back.

## Win32 catch paths and ARM64 register leaves (2026-12-15)

340a674774 recovers the Win32 nested reference, rethrow and cleanup
paths and the UCRT diagnostic arguments. Standalone analysis of a
frameless printf wrapper also needs the lifted argument list and the
stdout provider. Otherwise the diagnostic call acquires spurious
parameters and six Win32 /O2 objects fail register allocation. Use
plain C to test the original EBP slots. The structured C++ tests
exercise the emitted exceptions, including destructor order.

[Windows x86 run 49548828504](https://github.com/gmh5225/test_mac_intel/actions/runs/49548828504)
checked 42 functions under both writers, both selections and both
engine modes with cl and clang-cl at /Od and /O2. All 1,344 function
cases passed. The diagnostic drivers checked 384 normal outcomes and
1,536 failures across 16 builds. For the 67 former IR failures all
536 compile cases now produce verified IR and objects. The six priority
sites retain the same 24 bodies exercised in
[run 49485641254](https://github.com/gmh5225/test_mac_intel/actions/runs/49485641254).

Three ARM64 leaves use X25 or X27 without a scope owner. Require the
entire body, its unwind data and absence of a referring scope before
emitting their original ABI. Both source writers require Windows ARM64
Clang for these leaves.
[Windows ARM64 run 49555210534](https://github.com/gmh5225/test_mac_intel/actions/runs/49555210534)
checked 48 builds, 384 register and memory cases and 288 virtual unwinds.
The text and unwind bytes match. The parent driver also ran 24 filter
and 112 cleanup sequences per build in eight builds.

Against 9bf30bffc4, 112 of 1,536 files and 288 definitions changed.
Optimized output lost 153 diagnostics and raw output lost 156.
The cumulative 1,017-site ledger now has 646 entries left, including
102 at paired ARM64 cookie calls. Keep the failure edge. Only eight of
414 guards were proven redundant. The 48 ARM32 guards are separate.

## Win32 onexit initialization and breakpoint resumption (2026-12-15)

In six clang-cl probes the initializer continues into a filter wrapper
if INT3 resumes. Keep that edge, the three-word signature and the ESI
save on the failure path. For a checked call with a literal one the
normal initializer never consumes the last two slots. Require both
table calls and the storage and provider of the CRT imports. The E8 of
the commode accessor must be a lifted call. A MOV whose displacement
and immediate spell out that call fooled a byte-only trial. The test
`Win32OnexitInitializationSkipsResumedInputs` covers that counterexample.

Against ff2818692c, 24 of 1,536 files changed, two functions in each.
Both modes lost 24 diagnostics. The six remaining ESI reads are now
conditional on an uninitialized table and an invalid argument. All 132
mutated inputs kept the call diagnostics. In 432 controlled instruction
traces, 72 simulated resumptions consumed the last two words. Six of
them also read the saved ESI. The invalid path still stops in generated
source. Do not treat the breakpoint as a return.

Across both source writers and selections, 6,912 emulated comparisons
checked the normal returns, state changes and invalid-input stops.
[Windows x86 run 49493737021](https://github.com/gmh5225/test_mac_intel/actions/runs/49493737021)
ran 96 builds with the system UCRT. All 1,152 checks passed. These
tests used extracted initializers and caller prefixes, controlled
startup state and separate backing storage.

799 optimized sites remain. Three standalone ARM64 leaves have only
their own runtime function entries. Six instructions add two to a word
through X25 or X27 in 72 controlled executions. No scope identifies
an owner. There are 530 conditional sites, 220 behind an earlier stop,
four with no SSA edge and 42 in the initial block of a C++ try.

The last 42 require no exception to reach. In the 14 original Win32
C++ probes the success message follows three direct calls.
[Windows x86 run 49494955684](https://github.com/gmh5225/test_mac_intel/actions/runs/49494955684)
checked the unmodified programs. Both builds of every extracted LLVM C
prefix stop saving EBX before the ESI and EDI saves. Clang reports a
missing catch in all 84 complete body extracts. The prefixes use a
test-only catch. They do not prove whole-body C++ dispatch. Keep all
three inputs per frame until catch continuations and cleanup semantics
can be verified together.

## ARM64 filters using a parent stack word (2026-12-14)

Three leaf filters read the same protected word as the nine cleanups
below. Keep the owner and scope kind together. Reject conflicting kinds
and ordinary calls. The first argument is the exception pointers for a
filter. The second may name the one proven saved GPR. HighC still folds
the filter value into the same parent expression. LLVM C now emits the
parent's scopes and its resume edges in both selections and both modes.

Four of 1,536 files changed from e6090a2901. Each mode lost three
diagnostics. The optimized ledger retains 823 sites (15 direct, 530
conditional, 42 exceptional, 232 behind a stop and four without an SSA
edge). All 406 and 48 guards remain. Of the 15 direct sites, three
read saved registers in bodies with no matching owner in the scope
tables. Do not infer one from adjacent addresses. Twelve are paired
Win32 caller diagnostics in six programs. The ARM64 parent still has
a separate unavailable call input.

[Windows ARM64 run 49490115048](https://github.com/gmh5225/test_mac_intel/actions/runs/49490115048)
checked the original public program (87 passes, skips 58, 61 and 62)
and eight MSVC builds of controlled tests using the generated callbacks.
Windows dispatched 192 filter checks and the driver checked 896 normal
and abnormal cleanup sequences. This is not a whole recompiled parent
run. The first attempt used a parser that missed indented test names.
The full parent passed all 16 IR and object checks. The instruction
comparison passed 3,840 callback and 784 extracted sequence cases.
All 78 negative checks declined the unproven binding. The same 31
test groups and 36 separate i386 checks passed with 62 skips overall.

## ARM64 local unwinds using a saved register (2026-12-14)

The nine xcpt4 cleanups reached from seven local unwinds use X25 at
entry SP minus 464. X29 is 384 bytes higher. A selected parent's second
argument recovery could replace an already bound call's operands in the
call table only. Match the synthetic call and handler to a certified exit,
prove the saved register against both the protected ranges and the entry
definition, and update the operation and call table together. Any ordinary
call vetoes the change. A selected leaf names its single inherited input.

Compared with 632dd0e4da, four of 1,536 files changed. Optimized output
lost nine diagnostics and raw output lost 18. Of the 826 open sites, 18
are direct, 530 conditional, 42 exceptional, 232 behind other stops and
four lack an SSA edge. Both sets of guards are unchanged. HighC kept the
same parent body. LLVM C now passes the right word for these calls but
still reports missing exception scopes in this parent.

The 72 callback views matched the original instructions in 2,304 ARM64
comparisons. Seven extracted sequences passed 784 frame comparisons.
These runs emulate the code and supply dispatch inputs. They do not test
Windows dispatch. All 54 negative selections declined the extra binding.
The 16 parent IR and object checks passed, as did 12,057 tests across
31 groups (62 skipped) and all 36 separate i386 tests. The 24 Windows
EH3/EH4 transcript comparisons from run 49485641254 still match by hash.

## Win32 reports with local CONTEXT storage (2026-12-14)

The two stack layouts in the CRT report preserve ESI (36 functions) or
EBX (24). Both save the register state just after memset. Require both
memset calls to use one verified import thunk, both reset calls to use
one verified helper and all four system calls to match. Keep the reset
instruction in the assembly body so it cannot clobber a volatile register.
An isolated selection without a local backing names the same original
image storage as LLVM C. Reject an absent or ambiguous storage binding.

Compared with 92a24683b1, 240 of 1,536 outputs changed. Exactly one
function changed per file. Each mode lost 120 diagnostics, leaving
835 in optimized output (27 direct, 530 branch, 42 exception, 232
after another stop, four without an SSA edge). All 406 conditional
and 48 independent ARM32 guards remain. The two C writers passed 148
negative inputs. At two compilation levels the 240 whole-file bodies
and 120 selected bodies matched the machine code in 10,080 controlled
comparisons, including the two exits, saved context, global writes,
stack, call arguments and returned registers. These checks emulate the
import boundaries.

[Windows run 49485641254](https://github.com/gmh5225/test_mac_intel/actions/runs/49485641254)
rechecked the 12 Win32 EH3 and EH4 programs with the new declarations.
All 24 comparisons matched, including the original five skips per run.
The 90-test driver does not execute the CRT failure report. Its C++
dependencies are still built from the original sources. The local
31-group run passed 12,056 tests and skipped 62, plus 36 i386 passes.

## Win64 literal print arguments (2026-12-14)

Two clang-cl nested exception programs forward register homes to UCRT
even for a literal without conversions. Check the wrapper, list pointer,
both imports, security cookie, helper and options leaf. For a caller
outside the selected body require the forwarded entry word to have no
other use. Both the call operation and its recovered arguments must
agree. Keep supplied values and reject a changed home, import, consuming
format or exceptional input to the recovered literal.

Relative to 5754c40499, only eight of 1,536 outputs changed. Five
functions per backend and optimization mode lost 18 diagnostics in
each mode. Both writers passed 24 negative decompilations and the
standalone checks. Eight Win64 executables under Wine compared return
values and output for two literal strings and a three-integer control
with three input vectors at O0 and O2. This executes the generated
forwarders with UCRT and controlled cookie and options leaves. It does
not exercise platform exception dispatch. Of the 955 remaining sites
27 stop from entry, 650 require branches, 42 need exception edges,
232 follow another stop and four have no recovered SSA edge. The 406
conditional guards and separate 48 ARM32 guards are unchanged.

## Nested Win32 cleanup and filter frames (2026-12-14)

The six candidate EH3 chains in xcpt4 now run the cleanup inside its
enclosing cleanup. Each invocation owns the normal-completion flags.
Keep the physical EBP in the original jump buffer. On Clang i386, pass
a private copy with the compiler's frame base to the CRT unwind callback
and use the compiler's active registration level. Check EH3 and EH4
separately. A C++ jump retains its own callback. Preserve the registers
across mixed filter and cleanup bodies and give a faulting indirect
read its own call edge in the affected functions.

[Windows run 49477216688](https://github.com/gmh5225/test_mac_intel/actions/runs/49477216688)
matched all 90 lines for each of six EH3 and six EH4 inputs at both
Clang optimization levels. This checks all three C suites with the
original C++ dependencies for Test82 and Test90 and an output harness.
Tests 29, 58, 61, 87 and 89 also skipped in the originals. The twelve
optimized LLVM C input files match the tested files byte for byte.
These results cover neither independent MSVC recompilation nor PE patching.

Keep the captured parent frame intact. Remove private writes only from
the outlined filter clone after checking its machine sequence, stores
and call argument. Twelve filters matched the original instructions for
eight inputs and two optimization levels at controlled helper boundaries.
Eight repeated guards after a same-width pointer round trip passed 320
checks including missing inputs. All 48 separate ARM32 guards match
across 88 individual outputs. All 67 earlier transfer functions pass IR
verification and object generation at both optimization levels.

Of 1,536 outputs across 384 images, 80 optimized and 56 unoptimized
LLVM C files changed. Optimized diagnostics fell from 1,017 to 973
(18 nested cleanup, 18 filter, 8 guard). Raw diagnostics fell by 80.
Of the remaining sites, 29 stop from the local entry, 658 depend on
branches, 42 require dispatch, 240 follow another stop and four have
no recovered SSA edge. Do not infer whole-process reachability from
these counts. Of 406 remaining guards, 94 fold under normal-return ABI
assumptions. Inverting the initialization result restores those paths.

## Win32 context reports and caller-owned registration frames (2026-12-14)

Both C writers now recognize the complete instruction sequences for
120 Win32 CRT report functions and 60 caller-owned registration helpers.
Keep the entry registers and the values left by the feature query. Only
use the registration helper when the handler, data word, callbacks and
import all agree. The 5,760 report and 2,880 registration comparisons
check the machine state at controlled runtime boundaries across both
writers, raw and optimized output, and two compiler optimization levels.
They do not establish the behavior of a complete Windows dispatcher.

The first access in a read-modify-write can prove its own store address.
A checked store can likewise prove the identical SSA argument of the
immediately following call. The 12 HighC and 44 LLVM C sites passed 960
and 1,760 comparisons respectively, including missing inputs. All 48
previously retained ARM32 guards still match in 88 standalone outputs.

The 384-image sweep against a4901cfd25 changed 248 of 1,536 files.
Optimized output lost 840 report diagnostics, 180 registration
diagnostics and 56 repeated checks. Of 1,017 remaining sites, 47 are
locally direct, 666 conditional, 42 exceptional, 258 behind another
stop and four without an SSA edge. For 444 sites the actual initializer
and its constant-return leaves were compiled into the caller. Under
ordinary ABI returns 146 markers disappeared, including 94 guards.
Changing the leaf result to zero brought all 146 back. Retain the
checks when emitting the caller independently.

The interior entry of a cleanup may consume the preceding call's EAX.
Record the producer and the skipped load separately. Only the ordinary
copy can take that SSA value. A definition that determines the held
words locally avoids a whole-function fixed point. In 126 paired runs
the output hashes matched. The second run saved 5.9 to 6.4 percent of
median CPU time on the three optimized xcpt4 inputs. The other three
were within one percent. Peak RSS rose 2.6 to 3.0 percent in that run.

The six full nested projections remain open. In the separate Windows
experiment the parent must own the inner completion flag. A flag in
the outer cleanup led to an inconsistent count in test 67. With the
parent flag and the original UCRT math bindings, all 12 builds matched
the 66 transcript lines outside tests 25 and 26, including three skips.
These checks cover the first 68 cases only, with logging substituted
and the two later suites excluded. In the uninterrupted run, all 12
failed test 25 and four terminated in test 26. Tracing showed a 16 to
28 byte difference in the frame address during nonlocal unwind. The
nested projection is withheld. See the [Windows experiment](https://github.com/gmh5225/test_mac_intel/actions/runs/49463150281).

Local checks passed 12,051 tests in 31 groups with 62 skips, plus all
36 i386 call-contract tests. The 67 functions covering 309 cross-scope
transfers passed IR verification and object compilation at O0 and O2.
There is no new hosted CI verdict at commit time.

## Win32 locals initialized by a fixed import (2026-12-14)

A scratch push below the saved frame pointer can allocate a local
whose first visible value is a call result. Only cross a checked
indirect import whose constant argument pushes, fixed stack signature,
SSA loads and callee pop all agree below the reserved word. The store
must consume the full return register and overwrite the entire word.
A one-byte store exposed a width error in the first trial. MedVar
identity alone did not prove an equal width. Keep any other live use
of the incoming register.

Against b11e5dabc3, six Win32 images changed in both modes and both
writers. The 92 changed bodies passed 184 IR and object checks. This
removed 16 optimized diagnostics, four direct and twelve conditional.
The 5,376 machine-code comparisons cover the affected leaf, its first
caller and two standalone outer callers, with controlled imports and
unrelated callees. They compare argument words, call order, writes,
return values, preserved registers and stack balance on return. They
do not execute the enclosing CRT's complete exception dispatcher.
The 31 local test groups passed 12,029 tests and skipped 60. All 36
separate i386 call-contract tests passed.

Of 2,093 open sites, 47 are locally direct, 1,010 conditional and 42
exception-dependent. Another 990 follow an earlier stop and four
have no SSA edge. In 2,664 controlled prefix runs, 732 of the sites
behind stops have observable writes in the original code. A stopped
generated path cannot prove the original code unreachable.

For the six remaining priority cases, the unoptimized nested normal
calls add one, three and five. Entering with the corresponding abnormal
flag set skips that update. The optimized interior entry skips an EAX
reload. In each build 10 of 16 controlled word pairs produced different
results at the two entries. The preceding call reaches _longjmpex
on the tested normal path. Twelve Win32 programs under Wine ran the
generated callee 384 times. Both a real raise and a returning stand-in
for RaiseException reached the saved continuation with the expected
four increments including the caller. In the original prefix, replacing
_longjmpex with a returning stub admits the interior path. This checks
one predecessor under its import contract. It does not prove all
exceptional edges in the enclosing function.

Six known callers pass one to a routine which can appear to read two
extra arguments after a resumable trap. This path did not read them in
144 controlled trials. Other inputs enter a different arm.

## ARM64 source returns and nested termination handlers (2026-12-14)

A low-byte entry test can leave the entire X0 intact for one arm of a
return PHI. Widen an inferred source input only after matching every
incoming edge back to LowIR. Each uninitialized arm must trace to the
entry without a write, a call, an exceptional edge or unknown effects.
All eight affected source views passed the original 48 comparisons and
432 additional ARM64 emulations with controlled callees, including
high-bit inputs, return words and memory effects.

For an unambiguously owned nested termination leaf, expose the single
inherited nonvolatile GPR it actually reads as a standalone source
input. Project it back into the parent using the precise register or
the proved offset from its frame argument. A first implementation
lost some embedded clauses. The every-finally test caught it before
publication. Compare the standalone body and the attached code
separately. Fifteen leaves passed 3,840 comparisons against the ARM64
machine code. Sixty extracted HighC fragments passed 1,920 controlled
cases across both attachment levels and both optimization settings.
These are instruction emulations and do not exercise OS dispatch.

Relative to e8687190d8, 32 of 1,536 outputs changed. All 92 changed
bodies passed IR and object checks at O0 and O2. The 67 isolated cases
and the 3,805-transfer suite passed again. The source changes removed
26 optimized diagnostics. There are 2,109 open sites including six
priority sites and 470 unresolved guards. The separate 48 required
ARM32 guards remain in place and the 163 removed guards stayed absent.
In 31 local groups 12,026 tests passed and 60 skipped. The rebuilt
CLI and shared engine matched the tested binaries byte for byte.

Under the stopping model, 51 sites have a direct local path, 1,022
need a branch, 42 require exception edges, 990 lie behind a stop and
four lack an SSA edge. Following invoke edges separately moves six of
the branch cases to the direct group on normal return and two into
the exception group. Controlled tests reached and avoided 426 branch
sites. Of 500 initialization sites, 146 require a result contradicted
by the original callee under the normal-return assumptions. Keep those
conditions until the generated code also proves the result. None of
these local checks establishes reachability from the image entry.

## Win32 normal and exceptional entries into cleanup code (2026-12-14)

On top of `1b92c66b9a`, recover a normal call past the saved-register
loads when a single-entry path proves their words through a bounded
indexed store and a checked RaiseException call. Reload a skipped
nonvolatile register only from the same word on every returning path.
A moved handler with PHI assignments must jump past the normal edge's
copies. A runtime cleanup immediately after a nonreturning call can
discard a stale fallthrough only when the MedIR call, LLVM unreachable,
empty LLVM predecessor set and enclosing level agree.

114 of 1,536 outputs changed. There are 24 fewer unlowered functions
counting raw and optimized outputs and 18 fewer optimized diagnostics.
All 317 changed bodies in the two modes passed IR and object checks at
O0 and O2, in addition to the full transfer suite. The six switches
have an explicit default stop. The preceding unsigned range check and
the six enumerated arms exclude it in both modes. Under Wine, 36 test
programs each checked 256 inputs, including stores and return values.
They use controlled callees, including a real RaiseException or a
returning stand-in. 36 frame variants and six returning-callee variants
kept the expected proof boundaries. 12,014 tests passed and 60 skipped.

The 2,135 open sites include 66 direct, 1,030 conditional, 42 exceptional,
993 behind another stop and four missing SSA edges. Six priority sites
remain across three builds of two cases. One needs a nested finally in
a handler. The other has two changes of active scope inside blocks
and an unproved interior call. Eight ARM64 guards in four functions
can stop when a return edge carries the full incoming X0 and the
inferred input only covers a low part. Check the complete physical
path before widening any inferred parameter.

The PHI cache change alone preserved all 1,536 output hashes. In three
alternating pairs the ARM and soft-float ARM luaV_execute CPU medians
fell by 13.4% and 17.1%. Peak process RSS medians rose by 5.0% and
7.4%. A shorter Windows ARM64 case varied from +8.4% CPU in the batch
to -1.1% over 16 separate pairs.

## Single-destination exits from finally under Clang (2026-12-14)

A jump from an outlined cleanup to a parent label invalidated the
Clang IR. Both C writers now resume inside the enclosing try and
jump in the parent. Win32 uses the CRT registration chain. Win64 and
Windows ARM use the saved thread context. HighC records normal exit
when a surrounding abnormal-only cleanup would otherwise get folded
at O2. Keep ordinary MSVC jumps. Only Clang Win32 functions with a
transfer and an explicit FWAIT need the local optimization restriction.

Against `8afd3a5f7b`, 208 of 1,536 outputs changed, with no change in
body, skip, trap or diagnostic totals. All 67 previously failing
functions (189 sites, 309 transfers) passed IR verification and object
generation at O0 and O2. So did the grouped units for all 895 optimized
and 895 raw functions (3,805 transfers). Tests use extracted bodies and
compatible declarations. Multiple different resume targets in a single
cleanup remain outside this proof.

The nested cleanup excerpt passed 12 Windows 10 ARM32/ARM64 programs
in QEMU and 12 Win32/Win64 cases under Wine, 32 repetitions each,
including RaiseException, fallthrough and an early jump. An unmarked
control reproduced the O2 discrepancy on both ARM architectures.
12,011 of 12,071 tests passed, 60 skipped. The 48 required ARM32
guards and 88 standalone views match. The incoming dev change
`2e536db60a` resolved six priority frame-pointer inputs. Among the
2,153 still open, verified local WinEH paths give 72 direct, 1,030
conditional, 42 exceptional, 1,005 behind earlier stops and four
without an SSA edge. These counts do not prove original PE execution.

## Direct MSVC C++ SavedESP reservations (2026-12-14)

At `f554df142f` only the source analysis of a direct Win32 C++ frame
can discard the incoming ECX store that reserves SavedESP. Require
an exact initial instruction sequence, the chain installation and
state seed, a matching SSA overwrite, and agreement among the parent
catch continuations. A nested catch resumes on a separate stack.
The native path is unchanged. Check `*DirectCxxReservation*`.

Against `0323d75d65`, 24 of 1,536 outputs changed. Both modes lost
28 false inputs across six probe images, including six of the
priority sites in optimized output. All 18 original prefixes under
emulation overwrote the slot before reading it for 256 ECX values
each. Six original programs and 48 local variants with other initial
words passed under Wine. In 768 comparisons with controlled callees
the generated caller matched the original caller on argument order
and the success or failure path. An early read, a partial overwrite
and a conflicting cookie store each kept the input in both writers.

Of the 2,930 sites, 2,159 remain open, including 18 priority sites.
The local WinEH paths contain 78 direct, 1,003 conditional, 957
behind earlier stops, 42 EH, four without an SSA edge and 75 without
verified IR. The 48 required ARM32 guards and 88 standalone outputs
match. Of 12,070 tests, 12,010 passed and 60 skipped.

All 67 original parent-transfer IR errors still reproduce. In an
isolated experiment moving the same jump capture inside an enclosing
try changed cleanup counts between Win32 and x64. All 134 experimental
IR units verified but six failed object emission. Do not count the
experiment as a fix or infer runtime equivalence from verification.

## Normal Win32 finally results and reserved words (2026-12-14)

At `6e54a9c61b`, an ordinary call of a registration finally can
supply the cloned EAX word to its continuation. Each returning path
must give a defined 32-bit SSA result. Keep exceptional and local
unwind invocations separate. For entry reservations a later escape
is harmless only after a proved complete overwrite before exposure.
Check `*RegistrationFinallyReturnsTheClonedWord*` and
`*EntryWordMayEscapeOnlyAfterACompleteOverwrite*`.

Against `0886569abd`, 96 of 1,536 Windows outputs changed. Both
optimization modes lost 12 false inputs and recovered 12 results.
For 12 DLLs, the LLVM C functions and original Win32 DLLs agreed in
Wine on return and 64-bit writeback in 9,216 comparisons across O0
and O2, including 3,072 caught exceptions. Six original throw
prefixes under emulation overwrote the reserved word before any
read for 256 ECX values each. This checks the argument storage up
to the call site, not the C++ exception dispatch.

Of 2,930 sites, 2,187 remain open including 24 of the priority 101.
The current local WinEH check on those 2,187 finds 88 direct,
1,021 conditional, 957 behind earlier stops, 42 EH, four without an
SSA edge and 75 without verified IR. No whole-program reachability
claim follows. The 48 required ARM32 guards and 88 standalone
outputs match. All 67 parent-transfer verification failures remain.
The local suites ran 12,068 tests with 60 skips and no failures.

## Register tail transfers (2026-12-14)

At `b482059c7a` the two C writers use the incoming register directly
for a complete Windows function consisting of `jmpq *%rax` or `br x9`.
Require the original code bytes, independent unwind-only extent and
unmodified indirect tail body. Check `*COFFRegisterThunk*`. Preserve the
LLVM C declaration even when an earlier caller needs it.

Against `cb66ec2948`, 912 of 1,536 outputs changed, one function per
output in 156 x64 and 72 ARM64 images. Whole-image and standalone
projections agreed. At O0 and O2 the 3,648 compiled bodies matched the
original instruction bytes. Two emulator targets per body preserved
the argument bank, flags and stack and returned to the caller. This
does not identify the application's runtime target. ARM32 results
matched on all 88 standalone outputs and all 48 required guards.

Of the original 2,930 open sites, 2,211 remain, including 24 of the
101 priority sites. The new local WinEH path check finds 88 direct,
1,045 conditional, 957 with prior stops, 42 EH, four without an SSA
edge and 75 without verified IR. Six formerly blocked observations
now have conditional paths. Keep whole-program reachability separate.
All 67 original Clang parent-transfer failures still reproduce.

## EH3 source save slots (2026-12-14)

At `4a3506ad7a`, a complete Win32 EH3 registration can give up its
three contiguous entry-register saves after a source try has taken over
the frame. Keep any overlap, address exposure, forwarded value, missing
store, protected store or incomplete lowering. Check `*EH3Saves*`.

Against `8b14d85a93`, 87 of 1,536 whole-image outputs changed. There
were 69 optimized and 213 raw groups of three in LLVM C. HighC changed
only local numbering and declaration order. Four original PE prefix
runs per projection under x86 emulation matched the register values and
stack positions. The 88 ARM32 outputs and 48 required guards matched.
This resolves 21 more of the 101 priority sites. The 67 isolated bodies
behind the 189 Clang 23 IR failures still fail on branches from outlined
handlers to parent labels, even though 90 of their missing save inputs
are gone. An analysis copy is insufficient to verify those transfers.

## Nested PHI visits (2026-12-14)

At `a8983de5e8`, expand repeated nested PHI inputs only when the cyclic
pointer proof checks that every component has an anchor. Preserve the
multiplicity of edges and the work charged for them. Run
`LateNestedPhiMustConnectItsCycleToAnAnchor` for the orphan case.
All 1,536 Windows C outputs matched the build with the Win32 math fix.
The 88 ARM32 standalone cases and 48 required guards also matched. In
three alternating pairs per ARM Lua interpreter, single-thread CPU
medians fell from 70.04 to 61.97 s and 58.40 to 52.24 s. Four shorter
controls varied by at most 1.14% in twelve pairs each. These are local
CPU measurements under concurrent load.

## Win32 precise math and x87 returns (2026-12-14)

At `f1c914998c`, both C writers preserve XMM0 across the two precise
UCRT imports in the six optimized Win32 xcpt4 images. Require a unique
non-delay import, matching original address and compatible call uses.
Keep the x87 FLD conversion at the return, including the effect on
signaling NaNs. Check `*Win32PreciseMath*` and
`*X86HighReturnsTheFinalX87Load*`.

Against `d9bd7b8e58`, 24 of 1,536 whole-image C outputs changed. All 24
bodies equal their isolated projections. HighC lost one result trap in
each of 12 files. LLVM C added two inline adapters in each of 12 files.
The whole-image HighC jumps forward the vector directly. Under Wine the
24 standalone projections at O0 and O2 agreed with the original Win32
instruction sequence on 524 inputs each, including result bits, MXCSR
and x87 exception flags with exceptions masked. Both lanes of the
HighC jumps matched the imports for 512 inputs each. The original
unmasked overflow still stops before RET. This does not certify native
exception dispatch.

Of the original 101 candidates, 56 now have a recovery or a redundant
operation removed. Keep 45 open, including 24 associated instruction
hits and 21 misses. The 2,930 list has 2,646 open observations, with
the 48 required ARM32 guards tracked separately. All 88 standalone
ARM32 cases and the 48 guards were unchanged. Recheck the 189 raw
WinEH observations independently of the numerical probes.

## Direct paths and the Win32 floating result (2026-12-13)

At `2da49fdaf1`, the 2,652 open observations include 358 with a direct
path from the generated function entry. All 51 open priority candidates
are in this set. For each observation, isolate the enclosing function,
keep its traps, retain static filters with the used attribute and compile
for the image's Windows target with Clang 23 and async exceptions. At
O0 and O2 all 716 units passed LLVM verification and reached llvm.trap
along unconditional edges given normal returns from earlier calls.

The corresponding compiled prefixes reached UD2 on x86 and x64 and BRK
on ARM64 in Unicorn. Of the 358, 324 needed no earlier external call.
These include 12 filters supplied with frame storage and 12 writes to
simulated FS memory. The other 34 assumed returning callees. At 12 sites
two arguments trap. Mark each one separately with a distinct stop to
check which Clang evaluates first. In the original images Wine reached
36 associated instructions and 24 enclosing entries only. It missed
196 sites and did not exercise the 102 ARM64 sites. Preserve these
distinctions when counting actual paths.

Before `f1c914998c`, the six optimized Win32 xcpt4 SquareDouble results
remained open. The last
FLD leaves its result in an x87 slot while the default RET operand names
EAX. A local trial preserving this extension passed isolated tests with
recording callees, including NaN and signed zero. With real UCRT imports
both C views still disagreed with the original instruction sequence on
finite inputs under Wine at O0 and O2. Check XMM0 at both calls to
`_libm_sse2_log_precise` and `_libm_sse2_exp_precise` before removing the
diagnostic. The unmodified overflow test stopped before the return.

Separately, the 67 raw WinEH units covering 189 sites still failed on
Clang 23. Clang 21 gave the same invalid parent branch in 63 units and
rejected SEH on ARM32 for the other four. The 309 parent transfers have
303 distinct function and destination pairs within these units.

## Win32 CPU query restores (2026-12-13)

At `bf2eaa8b18`, the first EBX restore in two CPUID sequences
can supply the second save. Both loads must otherwise feed dead values.
Other loads need a separate complete overwrite and a returned frame
address blocks removal. Recheck
`MedSourceStackAccesses.Win32PairedCpuQueriesNeedTwoDeadRestores`.

The two queries ran in all 72 EXEs under Wine. The saved words and
register values matched and the generated C reproduced the return and
observed global writes. The other 12 DLLs have only cross-view evidence.
All 336 generated functions ran at O0 and O2 with two feature inputs.
The optimized LLVM C sweep dropped 56 more observations, of which 48
have original execution evidence. HighC dropped 60 other incoming
register traps tracked separately. The 2,652 open observations include
the 304 conditional uses described below. The 48 required guards and
189 raw IR failures are unchanged.

## Win32 stack word lifetimes (2026-12-13)

At `fd293ee081`, Win32 source recovery distinguishes the entry push
from reuse after its restore and an entry argument from a later save.
Recheck `MedSourceStackAccesses.Win32ReusesThePushSlotOutsideItsSaveLifetime`.
The 78 optimized LLVM C sites include two of the 101 entry candidates
where the entry returns before a separate root. Wine observed the push,
saved word and restored register at 70 sites in 30 programs. The eight
DLL sites have static evidence only. The two separate-root wrappers also
ran as isolated Win32 C at O0 and O2 against recording callees.

For 132 CRT normal exits, Wine saw the result reach the call. There are
304 corresponding conditional uses across the two C views including 40
Win32 stack writes. Isolated expressions accepted the observed value and
trapped on a deliberately missing input at O0 and O2. Preserve the
alternate predecessor. The 2,708 open observations include those 304
and exclude the 48 necessary ARM32 guards. Clang still emits invalid
local branches in 67 units covering 189 sites. Only the separate model
verifies their 309 parent edges.

At `69a93649c6`, a nested PHI arm can reuse its last complete proof at
the same depth within one root. In four alternating pairs the median
CPU cost of the two ARM Lua interpreter runs fell by 14.26% and 8.78%.
The 1,536 Windows outputs match the build with just the lifetime change.

## Win32 stream arguments and outlined finally exits (2026-12-13)

At `81ac076605`, a direct Win32 call can keep its older pushed words
across a proven UCRT `__acrt_iob_func(1)` lookup when the result
reuses the index slot. Recheck
`MedABIPass.Win32StreamLookupPreservesOnlyOuterPushedWords`. The 24
original calls observed under Wine had a stream, format, zero and the
address of the argument list. Each of the 96 changed C outputs recovers
three operands. An isolated Win32 harness checked the first call with a
recording callee at O0 and O2. The observed formats used no conversions.
This does not test arbitrary variadic forwarding. All 24 whole-image
lifts still refuse incomplete native exception lowering on both builds.

The 2,930 open observations included 101 with a candidate entry chain
and a direct local path. Of those, 48 recovered arguments, 26 other
associated instruction addresses were reached, six reached the routine
only and 21 were unobserved. Of the 2,786 still open, Wine reached
720 associated addresses and 428 enclosing entries only, missed 1,385
and did not test 253 ARM64 observations. These are counts of diagnostic
occurrences. Neither an instruction hit nor a miss decides whether a
generated trap executes. Keep the 48 required ARM32 guards separate.

At `fc9e2e5729`, run `scripts/check_windows_seh_parent_edges.py` with
LLVM opt on the isolated named WinEH units. All 67 raw units still fail
Clang's outlined finally transfer. The checker verified 309 parent edges
in separate analysis copies covering 189 sites, including 24 required
guards. Do not infer unreachability from a missing optimized edge.
The local unoptimized paths have 108 earlier stops, 51 conditional
paths and 30 direct paths. A parent transfer must be followed using the
reported frame and label. None of these results certifies native exits.

At `a63fe1a4c3`, the PHI reachability walk uses an inline worklist and
the existing dense key set. Both ARM Lua interpreter outputs were
identical in six alternating pairs. The CPU medians changed by
-0.23% and -2.48% with mixed short controls under concurrent load.
The preceding CI run 49216494406 stopped in Linux dependency installation
after the Microsoft package repository returned HTTP 403.

## Win32 arguments across an image store (2026-12-13)

At `345ff8aafc`, the stack scan can cross a complete ordinary write to
a proven writable, non-executable image object on a direct Win32 call
with a known frame below entry SP. A scalar equal to a mapped address,
an unknown or partial mapping, executable storage and atomics still
block the scan. Recheck `MedABIPass.Win32PushSurvivesOnlyAProvenImageStore`.

Six x86 callers in the C++ ABI probes pass a pushed 1 across such a
write. The original instructions passed 1 and wrote it to the object
in all four sampled states per caller. Both C views in both modes
match their previous files after substituting this argument and
renaming local temporaries. This accounts for 12 optimized observations.

Against `7e76f8645e`, 2,446 of the 5,470 observations have recovered
inputs or results and 44 redundant guards are gone. The 685 HighC and
2,295 LLVM C observations still present include 48 required ARM32
guards and two descriptions. Of the 2,930 open observations, 420
have a local WinEH path with no explicit branch or earlier stop.
Only 101 of those have a candidate direct chain from PE entry to the
containing routine. Indirect calls, callbacks, exception dispatch and
call returns need independent evidence. No chain does not prove a
dead routine.

In 67 function views covering 189 observations, Clang 23.1.2 first
rejects a branch from an outlined finally to a parent label. The label
is defined once in each parent. Four other HighC observations are in
two ARM64 handlers without ordinary predecessors. The direct caller
passes a null second argument and the first read faults before the
protected call. Starting at the handler with a saved frame exercises
both arms, but cannot establish Windows dispatch. Retain these cases.

## Windows filter and handler follow-up (2026-12-13)

At `db92f40b25`, both optimized C views together retain 2,992 of the
5,470 observations at `7e76f8645e`. HighC accounts for 691, LLVM C for
2,301. Of these, 48 ARM32 guards remain necessary, two entries describe
missing symbols or bodies and 2,942 observations remain unresolved. A
WinEH graph gives 426 paths with no explicit branch from the enclosing
entry. A local path alone cannot prove Windows called that entry.

* `6f5a3969f0` keeps the local RET of a nested x86 finally with its
  handler in 12 cases. The parent still returns its own result.
* `2e129c9ff0` uses a proven zero frame displacement for 12 Win64
  filters whose parents have only caller-provided home slots.
* `db92f40b25` keeps X29 live through a prior except arm for an ARM64
  filter. Its versions still have to agree. This restores 60 HighC
  filter expressions and 10 LLVM C reads in five other images.
* All four output modes kept every definition and all ARM32 bytes. The
  88-function ARM32 check still matches. Nine fewer optimized LLVM C
  bodies report missing SEH. There are 48 more local-unwind resume
  annotations with existing destinations. In five newly structured
  functions, Clang 23.1.2 emits a branch to the parent label in a
  separate finally function. LLVM rejects that IR, leaving 25 more
  observations without that check. Keep those routes open.
* The same 1,536 files and all site mappings match after incorporating
  `f43a849d1f`. Local instruction experiments do not establish
  complete Windows exception dispatch.

## Windows source reachability (2026-12-13)

With the same 384 Windows images as `7e76f8645e`, the two optimized C views
had 5,470 occurrences of `no recovered`. The count at `1781c83921` is 3,086
(775 HighC and 2,311 LLVM C). Both optimization modes retain every definition.
All 48 ARM32 images have identical outputs in the four comparisons. The
separate 88-function projection checks preserve the 48 required guards.

* `01e36b1771` removed 444 seed reads in x64 LLVM C. The original byte
  load and test determine the zero flag before the conditional branch.
* `6581a170b7` accounts for 126 ARM64 return reads. A complete leaf
  without an X0 definition can still have a caller that observes X0.
* `1118117d5f` binds 1,044 inherited register reads and 206 filter
  frame arguments. Use the protected range's proven X29 in the emulated
  frame. When X29 is absent or holds the caller's register, an uncalled
  standalone finally may take one proven saved GPR explicitly in source.
  The parent supplies that GPR's stack address. Keep ordinary calls and
  native signatures intact.
* `b4ea3f9916` reads 520 Win32 entry EBP uses through the saved word.
  Do not extend that inference to partial registers or post-call inputs.
* `1647283551` recovers 24 normal x86 finally observations where all
  returns agree on the EAX literal. `1781c83921` removes 20 more guards
  after proven terminal calls. Enter each except body independently and
  retain addressed joins. A finally needs its own exit edges.

The remaining counts are 2,241 x86, 472 x64, 325 ARM64 and 48 ARM32.
Two ARM64 occurrences describe missing bodies or symbols. A conditional
CFG route, a disconnected handler, or an earlier guarded observation
cannot establish runtime reachability on its own. Keep the failures until
the original input, a complete path proof, or a concrete counterexample
is available. This series changes source projection only.

## Windows ARM64 callback and unwind arguments (2026-12-13)

Against `c65c28b967`, the 66 omitted LLVM C bodies in the 384-image
Windows sweep came from 57 ARM64 images. In each optimization mode, 54
callers had unbound callback addresses and 12 outlined routines passed
another function's block to the runtime. The 54 diagnostics are included
in the 66 omissions. The sweep now emits all 66 bodies and identifies 80
additional callback entries in both C views. The 48 ARM32 images did not
change.

For a linked ARM64 image, check an uninterrupted argument setup in a
complete primary unwind range, a separate entry and a callable exit.
Whole-image source can name that entry. A single-function view keeps
the original VA. For a local unwind, require the runtime import, decoded
block and parent range to agree before printing a parent-relative PC.
Six of the 12 standalone routines read X25 or X27. Expose that input
only in source when no live scope or ordinary call supplies an ABI.
Do not infer a parent frame offset or authorize a native transfer.

Recheck WindowsEHModesCorpus.Arm64*, ARMSourceFrames.* and
AArch64FunctionDiscovery.*. Under QEMU user mode the 80 LLVM C leaves
ran with and without optimization. The 12 outlined bodies ran in both
views, both selection modes and both optimization modes with two input
states. A recording stand-in checked the arguments to _local_unwind.
These checks cover the emitted computations. The Windows guest run
below covers operating-system dispatch of the original programs.

## Windows ARM32 dispatch and conditional reads (2026-12-13)

The original MSVC programs ran under Windows 10 ARM64 19045.2006 in
two offline QEMU system guests. Use AAVMF, TCG, a cortex-a72 CPU and
the virt machine with virtualization=true. Boot the installed Windows
system from NVMe. The Windows API reported native machine 0xAA64 and
guest support for 0x01C4. This tests Windows dispatch for ARM32 processes
under WOW64 on an emulated CPU. Physical ARM hardware and a 32-bit
Windows kernel were outside the run.

Run the direct check with ARM64 Python in the guest. With a local CRT,
supply runtime/arm/vcruntime140.dll and runtime/aarch64/vcruntime140.dll.
The checker verifies each machine type and records the staged hashes.

```text
python scripts/check_windows_arm_seh.py msvc --require-arm32 --runtime-root runtime --output report.json
```

Both profiles passed all 24 programs each, including cross-DLL catches
and resumes. Each profile passed 720 checks and skipped xcpt4 cases 58,
61 and 62 in each of eight builds, as specified by the source. The
second guest ran the ARM32 capture kit. Its fixture hashes, transcripts
and exit codes matched the direct run for all 24 programs. Keep strict
mode on a compatible image. A runner that rejects ARM32 cannot attest
to this result.

In the same 68-image sample, tracking the selected value and the
condition at its use removed 111 HighC and 52 LLVM C guards. For each
of the four Lua images in both views, the emitted C compiled to the same
ARMv7 LLVM IR as the previous output with only the individually proven
guards replaced by their payloads. The 48 xcpt4 failure-report guards
remain, six per image and view across four images. Recheck their failure
paths and writable format controls before changing that boundary.

## ARM32 guard review and isolated execution (2026-12-13)

In the next pass over 68 images, 80 of the 291 reads came from a false
continuation after a call that could only fast-fail. For a linked Windows
Thumb image the unpredicated two-byte UDF 0xDEFB terminates execution.
Check the encoding, instruction mode and IT state before dropping an edge.
Keep ordinary exceptions, wide UDF and relocatable inputs resumable. The
96 changed return declarations in each view cover 70 terminal instructions,
16 terminal helpers and ten functions that can also return normally.
The 384-image comparison lost no definitions with either optimization
setting. Only the 48 ARM32 images changed.

There are now 135 HighC and 76 LLVM C guarded reads in whole-image output.
Each guard has an initialized validity flag and a value on its valid path.
Of 163 ELF sites, control flow ruled out the invalid arm at 153, bit-vector
conditions ruled it out at nine and one entire site was unreachable. These
sample proofs do not justify dropping a general fallback. The 48 remaining
PE reads guard xcpt4 failure reports. A count one below the expected count
reaches the report. The format lives in writable memory. A second integer
conversion made a different register value observable in a controlled test.
No such format change was observed in the normal runs.

In a selection, an omitted callee's arity alone cannot prove that a
promoted parameter only fills printf's unused register save area. Reuse
the recovered forwarding chain and check it under the same ARM source
rule as the full image. Across 88 single-function exports the 80 terminal
sites disappeared. Four LLVM C xcpt4 selections also lost four extra
missing arguments each, both with and without optimization. The same six
guarded failure reports per selection remain in both views. The complete
Windows comparison stayed byte-identical to the first guard fix.

Use scripts/check_windows_arm_seh.py with --export-arm32 NEW_DIR to stage
24 programs and eight companion DLLs. Run run.cmd in that directory on
the target, then give --collect-arm32 DIR --output FILE to the same Python
script on the host. Only direct execution with --require-arm32 verifies
native Windows support. Offline transcripts are a separate result.

scripts/check_windows_arm32_guest.py takes the same corpus root and
--packages, --kernel, --runtime and --output. Two diskless QEMU ARMv7
runs with Debian armhf, Wine 11 and Microsoft ARM32 vcruntime140.dll
matched all 24 transcripts, with 720 checks passed and 24 source-defined
skips. Wine's own runtime produced 16 failed case lines despite zero exit
codes. Check the entire output. These runs exercise original PE programs
under Wine. The later Windows guest results above cover ARM32 dispatch.

## ARM32 path checks and native ARM exceptions (2026-12-13)

The 394 guarded reads in the 68-input comparison now number 175 in
HighC and 116 in LLVM C. The same functions and signatures remain.
Check the data store, validity byte, branch and payload read separately.
Of 226 original ELF sites, a Boolean CFG walk excluded 189 invalid arms
and a signed-subtraction or short-circuit proof excluded nine more.
In two pairs of reads the earlier invalid read stopped execution before
the later one. At 26 sites the old C took the invalid arm under controlled
external results. Replaying each case and its control against the original
ARM instructions matched the new source on all 52 observed paths.

The 168 PE sites comprised 80 CRT continuations past a terminating UDF,
48 failure reports bypassed by the expected xcpt4 counts, and 40 xframe
callback arguments. A callback following a normal return could see a
clobbered R1. One following a handler could see a defined R1. Neither
establishes an extra parameter on every incoming edge. All 40 excess
reads disappeared. The Thumb checks execute original instructions with
modeled callback and exception outcomes. The remaining 128 PE guards
still protect paths outside the checked contracts.

Use the observe-arm-seh job of windows-alignment-oracle.yml for native
execution. It checks the pinned original programs, including the companion
DLL, in eight MSVC configurations. The Windows ARM64 runs in NeverD
49108610635 and gmh5225/test_mac_intel 49111258167 each passed all
24 processes. Each xcpt4 run passed 87 cases and skipped 58, 61 and
62 as the source specifies. On Windows 10.0.26200 the hosted system
reported ARM32 unavailable and refused to start the ARM32 probe with
WinError 216. That runner cannot verify ARM32 dispatch. Run
scripts/check_windows_arm_seh.py with --require-arm32 on a capable host.

Across 384 Windows images with and without optimization, all 336
non-ARM32 images kept byte-identical C in both views. The existing
non-ARM32 LLVM C diagnostics and omissions remain outside this change.

## ARM32 source values and guarded reads (2026-12-12)

The 68 ARM inputs at the previous checkpoint had 330 unconditional
diagnostics and 565 guarded reads in the two C views. Across the series
ending at `0d798cb9b8`, 142 HighC values, 16 HighC results after a throw
and 172 LLVM C values no longer require unconditional diagnostics. All
11,191 HighC and 9,370 LLVM C definitions in this comparison remain.

Check the frame from the original parent prologue. The GS helper may
allocate one word even when the body also calls `__jump_unwind`. The
unwind convention already counts that word in the distance from the body
SP to the establisher frame. Omitting the allocation shifted four xcpt4
frames by four bytes. Eight nested callbacks now match Thumb execution
on their ordinary paths in both views at O0 and O2, including aliased
pointers. Native Windows exception dispatch remains untested.

A saved argument can be padding only after checking the local loads,
forwarded arguments, handler accesses and any code borrowing the slot.
Keep an explicit argument. A masked index needs a reload after the
store of the mask. On a split edge to a join, follow the exact low result
SSA name. A register match alone does not identify the high word.

For each guarded use, check that the flag is initialized and that a true
flag has a corresponding write since invalidation. Check the branch to
the trap as well. This exposed three Lua auxsort exits that always took
the invalid arm. Of the original guards, 171 disappeared and 214 HighC
and 180 LLVM C guards remain. These checks establish the read protocol
in the emitted CFG. They do not prove native reachability of every
exceptional edge. Keep fault instructions and dispatch defaults separate.

Against `ef525fc286` on the 384 Windows fixtures, both with and without
optimization, neither C route lost a definition or added an omission.
The 48 ARM32 fixtures have 64 guarded reads in HighC and 104 in LLVM C.
The LLVM C outputs of the other 336 files were byte-identical. The
existing 66 omission notes in those files are outside this ARM32 fix.

## Windows ARM32 handler inputs and nested scopes (2026-12-12)

In source views a unique parent and a proved offset from its frame can
supply a funclet register. Keep the native ABI and the original unwind
table. A register unrelated to the frame still requires a diagnostic.
A parent may repeat a range that its child finally owns. Project the
duplicate only after matching the child's row and checking every local
unwind index. A protected UDF can resume after the handler advances the
saved PC. Keep the fault within the asynchronous SEH markers.

On 48 ARM32 PE fixtures, from `3ca2672116` through `0032d1f319`, HighC
kept 7,300 definitions and eliminated 5,310 missing-register diagnostics.
LLVM C kept 5,668 definitions and reduced unlowered SEH notes from 340 to
zero. The last 48 functions comprised 40 with UDF and eight with repeated
finally ranges. Rendering the exception paths exposed 108 more machine
state checks than at `1222d72a9b`. The final 332 such checks in LLVM C
include conditional uses. HighC still has 276 unresolved value expressions
and 16 unresolved result markers on this set. Track them separately from
the original fault instructions. Two ordinary callback paths matched the
original Thumb code in emulation. Windows exception dispatch still needs
native execution coverage.

## Windows ARM64 plain-C replay (2026-12-12)

Both views now project fixed, unpacked FH3 frames with a known X29 and
disjoint protected ranges. A catch returns its continuation in X0. The
machine return still uses the link register. Restore both SP and X29 on
resumption. Restoring X29 alone exposed the saved pair as extra stack
arguments in the clang-cl O2 probe. Do not publish a continuation root for
a parent the C bridge cannot project. Nested protected ranges, ARM64 GS
wrappers and unproven catch targets still require diagnostics.

Against `9aaf3415cf`, all 384 images printed in both views, with and without
optimization. Each sweep changed the same 64 ARM64 views of the C++ probes
and xcpt4. There were 34 fewer analysis-only notes and 34 fewer #error
directives. No definition disappeared and 50 call helpers appeared.
The 174 not-decompiled notes were unchanged. The net increase of 34 traps
includes 113 continuation defaults and 79 fewer missing-input or result
traps. The earlier 108 extra missing-semantics expressions are gone.

Windows ARM64 run 48965528604 matched both originals and all 12 translated
C++ scalar and Rust unwind cases. The driver exports the PDB-named Rust drop
glue for the two-function translation. Windows x64 run 48965062483 matched
all eight GS builds with the shared support. This covers the C views only.
PE rewriting still needs independent execution evidence.

## Plain-C exception replay (2026-12-12)

Fixed x64 FH3/FH4 GS frames validate the translated slot against the live
image word during search and unwind. Against `0e24d51317`, all 384 images
printed in both views. Only the 16 views of eight GS probes changed. Each
replaced a compile refusal with four guarded calls and their unreachable
continuation defaults. The number of not-decompiled notes stayed at 174.
Run 48958918054 exposed unrelated PE relocations in selected HighC throws.
After the storage fix, Windows x64 run 48960026900 matched all eight builds
and run 48960026480 passed 14 direct bridge checks on x64 and six on ARM64.
The ARM64 checks here exercise the bridge alone. Neither run tests rewriting.

## Landed

| Commit | What it settled |
| --- | --- |
| `061341806f` | Repeated scope ranges and local-unwind handler placement for printed C |
| `174821f21b` | LLVM C block form prints no `__try` around blocks that only jump |
| `ae1a4ad036` | The not-lowered note follows the scope table, not the handler's name |
| `abe929def5` | Source-map anchors for block-form invokes and local-unwind handler calls |
| `c47aa744eb` | A `__finally` callback that never returns is lowered for printed C |
| `f67eff9ab6` | A table behind x64 `__GSHandlerCheck_SEH` is lowered when its cookie record passes every row |
| `70acd86f79` | A destructor-only C++ table is `UnsupportedCxxUnwindAction`: 21 corpus units optimize |
| `833544b500` | Native IR uses the same local-unwind placement; each handler call carries provenance role `LocalUnwindHandlerCall` |
| `b5c55f3e75` | LLVM C: blocks under the same clauses share one `__try` (corpus tries 34,386 to 11,665) |
| `8ee343b417` | A handler that local-unwinds into its parent prints in a whole unit (parent+offset spelling) |
| `78b5e1ecc6` | ARM/AArch64 `__GSHandlerCheck_SEH` wrappers read the same way as x64 |
| `34d35d8f4b` | HighC recomputes labels from nothing in its second pass (78 unreferenced labels gone) |
| `0070543de0`, `871a5a192b` | Source map records PHIs that print as member reads; HighC record declarations stable |
| `c129d2b847` | Output gate refuses callbacks that read the original frame (`sehCallbackUsesOriginalFrame`) |
| `ee5204910b` | LLVM C: a typed member read that a store to the same member follows reads into a temporary |
| `d1c42b86af`, `3e94887b6e` | In-place patch binds replacements and callees by source identity, statics by their symbol |
| `abe37f9dcd` | LLVM C names the parent blocks a handler's `_local_unwind` resumes that nothing printed reaches |
| `7eb9d5d741` | x64 Control Flow Guard calls and tail jumps through the dispatch slot lift as transfers through RAX; LLVM C bounds `p < end` table walks and never loads in an empty one |
| `e044faf6c4` | COFF patches bind the guard slot names to the load configuration's slots and refuse any reference they cannot bind |
| `d06da7fa8d` | A Win64 va_list home held in RSI/RDI across a call keeps its callee variadic; a function decompiled alone reads its variadic callees' signatures as a whole unit does |
| `2cb5bf2bb0` | Control Flow Guard check calls (`__guard_check_icall_fptr`, x86/x64/ARM/ARM64) lower to nothing; 180 corpus files print 246 (HighC) and 244 (LLVM C) fewer traps |
| `df965d9f65` | LLVM C: a typed member read takes a temporary when anything may write it before a use (calls, aliasing stores, computed indexes); calls are statements, and a pointer had before a local escapes cannot point into it |
| `796c513988` | x87 call contracts are proved once per session (kept with their no-return dependencies); capstone LLVM C -3.3% |
| `e3743938d5` | Native output takes nested scope tables (generated rows tied to the source scope chain) and source tables that repeat a range, and places a local unwind's handler calls by the row each ends and by the range markers; the MSVC local unwind fixture (/O1, /O2) runs as the original in all 64 wine runs |
| `8f1b084dd2` | LLVM C prints the parent code a handler's `_local_unwind` always resumes, with a `goto` at the end of the `__finally` (36 xcpt4 corpus builds, 1 to 13 each) |
| `043e6fdb22` | Native output passes a termination handler that reads its frame the parent's emulated frame; the gate rebuilds it from the unwind codes, bounds what the callback reaches and orders protected memory with faults |
| `4ccfcc23b6` | A filter that reads its frame runs behind an adapter (`llvm.eh.recoverfp`, `llvm.localrecover`); rows bind to the adapter by the compiler's receipt; in-place hands such modules to the section patch; frame-register parents take the emulated frame; LLVM C of native IR calls the filter with the emulated frame |
| `ab7b687fa2` | Default LLVM C passes the emulated frame too; a Win64 home spill counts as an argument read where an SEH callback gets the frame (`sehCallbacksReceiveFrame`); filter adapters no longer turn off interprocedural passes (`registerOptNoneInterproceduralGuard`) |
| `9165082406` | Default LLVM C makes protected accesses volatile where a callback reads the frame, as native IR does |

An inline filter that selects between exception actions tests the recovered
condition width. `SEHFilterSelectReadsOnlyItsConditionByte` checks a low-byte
predicate on a wider argument at compile time.

On x86, a direct-call contract that requires a readable caller word enables
initialization tracking even in images without synchronization imports.
`OnlyAUsedDeferredArgumentNeedsCallerCleanup` covers a pointer to an unaligned
caller local. Reading the pointer requires a verified caller cleanup. An
independent constant return keeps its native proof, and a load from a different
missing argument still fails.

ARM64 GS wrapper recovery follows the continuation of `BRK #0x800` and
`BRK #0xf000` when comparing exception personalities.
`ResumableDebugBreaksKeepAllGSWrapperPaths` covers both matching and
conflicting handlers after the breakpoint.

## CFG rebuild lifetime

`CFGBuilder::rebuildBlocks` retires the previous graph's function-temporary
ranges before reconstructing blocks from decoded instructions. Each
normalization then declares only its current ranges. Keeping an old x87
context range across jump-table recovery can alias newly decoded integer
temporaries, causing the SEH establisher-frame proof to reject an ordinary
integer operation as a non-context use of the handle. The shared rebuild
boundary also owns this cleanup for AArch64 pointer-authentication prefixes.
`RebuildingTheGraphRetiresTheOldX87Context` covers table recovery with an
independently entered SEH handler; the frame proof still rejects non-context
uses and handlers that use an unbound handle.

## Closed-dispatch machine analysis

`MedAnalysisOnly` and read-only native lifts (`EmitLiftedLLVM=false`, without
source projection or patching) request `LowSEHFrameUse::AnalysisIdentity`.
Read-only lifts keep their existing inventory and ABI preparation. The frame proof
may follow one checked jump table whose complete target set matches the CFG;
missing, duplicate, unsafe or inconsistent tables still refuse. The proof
retains invocation identity and does not seed independent entries or adopt
source-only unknown stack-pointer relationships. Native reconstruction keeps
`InvocationIdentity`, and source display keeps `SourceProjection`.
`RebuildingTheGraphRetiresTheOldX87Context` also exercises the machine MedIR
pipeline; the switch mutations and independent-entry tests cover refusal.
`SafetyCAPI.CheckedSEHSwitchUsesMachineAnalysisFrameProof` exercises the scan
entry point without requesting native output.

## Open

- The x64 kernel scan advances past the checked-switch/x87 frame, but a later
  function still fails invocation identity when `sub rsp, rax` changes SP
  through a protected scope after the prologue. The instruction lifts
  completely; the relation between its dynamic allocation and the handler's
  frame is not yet proved. Scanning retains `UNKNOWN` at this gate.
- In the original vs2019 PE32 `xcpt4`, the `FWAIT` at `0x401679` can
  deliver a pending x87 exception before `main` resets its try level.
  The LowIR and MedIR display ranges keep that instruction under filter 1.
  The startup lock at `0x40b1f8` has a proven, four-byte write footprint
  for both acquisition and release. The release helper also reads a word
  from its caller before it reaches the exchange.
  The full native proof still requires the live import targets and the
  effects of the preceding formatted-output calls.
- `e3743938d5` admits no corpus function yet. Per function with the final
  engine on four vs2019 x64 xcpt4 corpus builds (`fh3/gs/o2`,
  `fh3/no-gs/o2`, `fh3/gs/o0`, `fh4/no-gs/o2`), each build has 24 functions
  with nested or repeated rows, and every one stops at another gate; the two
  functions per o2 build that patch run as the original in all eight runs
  and were accepted before the change too.
- The emulated frame (user decision 2026-11-18, both halves, landed in
  `043e6fdb22` and `4ccfcc23b6`): termination handlers that read their
  frame are passed it, and filters run behind an adapter; see architecture.md
  for the rules. Parents with a frame register take it too. No MSVC xcpt4
  filter that reads its frame reaches output yet (each such function stops
  at another gate). The MSVC `/Od` `nested_collided` builds' `0x140001160`
  (vs2019) and `0x140001170` (vs2026, unversioned) run behind two adapters
  as the original in all 12 builds; their filters write their exception
  pointers into the parent's frame and read them back, so an offset moved by
  8 changes nothing and only a frame moved off the stack proves the adapters
  ran. The MinGW fixture below is the frame-register case.
- The source view (default LLVM C) passes the emulated frame too, and a
  Win64 home spill counts as an argument read wherever an SEH filter or
  termination handler receives the frame (`sehCallbacksReceiveFrame` in
  `CallRegisterEffects.cpp`). Without that rule the printed frame stored
  `__builtin_trap()` placeholders in the 24 `xframe_eh_dll` builds:
  `pass_through_2_dll` had lost `Disposition`, which only its filter reads
  from its home slot. The rule over-approximates: every spill counts, also
  one that no callback reads. The source view makes protected accesses
  volatile as native IR does (925 more frame store statements print in the
  98 changed corpus files; some are only stores volatile keeps apart). Open: a filter that reads its
  parent's stack arguments (above the home area) still leaves them out of
  the signature; C++ catch and unwind funclets, which also get the frame,
  are not covered by the rule; HighC still calls a filter that reads its
  frame without one (`sub_180001E0A(GetExceptionInformation())` in
  `xframe_eh_dll`); ARM64 callbacks still get `llvm.localaddress` (403
  calls in the corpus whose callee uses its frame argument).
- With the `__finally` half, per function on the four vs2019 x64 xcpt4
  builds: the 15 functions per build the original-frame gate stopped now
  give 4 (5 at o0) that patch and run as the original in every run, 2 per
  build with a pad a planted offset proves ran (the rest are CRT functions
  whose pads the test never reaches); 6 whose handler passes `_local_unwind`
  the frame it reads from its parent (a handler that resumes its parent,
  which native output has no form for); 4 that stop at the catchret check;
  and at o2 one at the filter frame gate.
- MinGW fixture for the emulated frame (`seh/emu/fx/filt2.c`, local): build
  with `clang --target=x86_64-w64-mingw32
  --sysroot=/usr/x86_64-w64-mingw32 -fms-extensions -O1 -fuse-ld=lld
  -L/usr/lib/gcc/x86_64-w64-mingw32/13-posix`. Clang's SEH there covers
  calls only, so each fault happens in a callee. `filter_reads_local`
  (0x140001470 at -O1 and -O2) is the adapter case; the other two stop at the
  detached region-dispatch check.
- The other native gates those functions meet: incomplete native lowering
  (8, 9 at o0: a local unwind handler that does not return, or scope bounds
  that are not block bounds, refused in `MedLLVMNativeSEH.cpp`), a region
  dispatch detached from its funclet (4, 3 at o0), at o0 an establisher
  frame proof that finds an incomplete decoded CFG (1), and a catchret whose
  continuation re-enters an outer row through range-enter markers before the
  handler (1). A relaxation of that catchret check (follow blocks that hold
  only marker anchors and the marker invoke, each entering a row that holds
  the handler) was written and set aside: every function it would admit
  stopped at the original-frame gate, so no run could show it right.
- At /Od the local unwind fixture's unwinds are not certified (its native IR
  carries no handler-call marks), so native lowering stays incomplete and
  `patch` refuses; the cause is not examined yet.
- No corpus image patches whole: every one of the 384 stops at some gate
  (217 at incomplete native exception lowering, 64 at pointer-table call
  slots, 72 at code identities, the other 31 at the COFF exception patch's
  personality, metadata and C++ group checks). Since `e3743938d5`, 10
  AArch64 images of the unversioned and vs2026 MSVC builds stop at a later
  function whose personality the loader does not name (a handler the image
  defines), and 7 at the AArch64 regeneration checks
  (`unsupported-seh-scope-graph`, `unsupported-seh-callback-abi`).
- A handler that may also return, or whose resume target a row guards, keeps
  the note that nothing printed reaches the target; one vs2026 AArch64 /GS
  /O2 xcpt4 build keeps one such note (cause not examined).
- ARM and AArch64 output keeps one catch-all row per function: a filter or
  `__finally` callback runs with the parent's callee-saved registers
  restored, and no ARM64 Windows host here can run a rewrite.
- AArch64 callbacks that read the parent's callee-saved registers stay
  noted in LLVM C (one declaration per page is not possible); HighC fills
  them.
- Native IR keeps a table behind `__GSHandlerCheck_SEH` as metadata (the
  cookie check is lowered for printed C only).
- MSVC's `return` form of a local unwind splits its rows and is not lowered.
- Two clang-cl /O2 `seh_probe` functions have rows that overlap without
  nesting: every capability refuses them.
- Stripped images name a plain `__GSHandlerCheck` nowhere, which keeps
  whole shards unoptimized (98.8% of "partial" records on a Windows 10
  sample); recognizing its bytes in the loader is the highest-value step for
  real files.
- Unresolved symbols in a lifted-IR ELF patch are a warning, not a refusal
  (COFF refuses since `e044faf6c4`, Mach-O always did).
- 168 LLVM C refusals in ARM/AArch64 corpus images ("pointer-table load used
  as an indirect-call target ... no complete code-slot role"): calls through
  writable function-pointer variables without a null test.
- Performance: about a quarter of capstone's LLVM C time is the x87 graph
  each callee is lifted for; a decode scan that skips x87-free callees is
  exact but jump tables defeat it (`neverd-performance`,
  `references/remaining-work.md`, "x87 call proofs").
