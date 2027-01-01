# Performance: method

Basis: work on `origin/dev` between 2026-10-27 and 2026-11-30. `SKILL.md` says
what fast code looks like and how one A/B is run. This file is the order of
work that produced the speedups cited here, and the mistakes that cost the
most time. Each step is an instruction, its reason and the case it comes from.

## 1. Fix the bar before the code

- Name the request, the input, the statistic and the opponent before
  optimizing. "Pseudocode on a Windows kernel image: first visit, median and
  90th percentile of a 3,000-view sample, against the reference tool on the
  same host" is a bar. "Make it faster" is not.
- One request has several statistics, and they move independently. On that
  image the first visit and the 90th percentile passed the opponent while the
  median still lost, because half the sample met a callee cap the tail never
  reached. Judge a change on the statistic it was aimed at and report the
  others beside it.
- A bar the user sets is binding as stated. Section 10 records one for changes
  to the Capstone fork.

## 2. Make the measurement trustworthy before reading it

- **Calibrate the instrument.** A sampler's first sample is not the process
  start. Window scripts that took it as the origin were 7 ms late, longer than
  a small function's whole request, so every small-function profile described
  the start of the next request. Fit the offset that puts the most samples
  inside the windows (the worker is idle between requests), then check that an
  aligned window begins in pipeline entry and ends in page encoding.
- **Balance the order and keep a control.** A fixed-order A/B on a loaded host
  showed 17% on the treated group and 11% on a control group the change could
  not reach. The balanced rerun showed a ratio of 0.87 on the 2% of functions
  the change touched and 1.002 on the whole sample (`a5afca5405`). A control
  that improves with the treatment means the run is measuring the host.
- **Take enough pairs.** On a shared 20-core host, four alternating rounds made
  one batch look 3% slower; six rounds put the medians at 86.4 s and 86.9 s of
  user CPU. Take at least six pairs, pin the cores, and report medians with
  their spread. CPU time is the signal for compute and wall time for latency.
- **Compare inside one run.** An idle host is a different host: a worker round
  trip measured 0.2 ms while other work ran and 0.4 ms once everything else
  stopped, because the cores slept between requests. Interleave the two sides;
  never set a number against one taken in an earlier session.
- **Measure the binary you mean.** `bin/neverd` and the test binaries that link
  the library dynamically load `libneverd.so` at run time. Copying the launcher
  compares nothing, and a relink during a run swaps the library under it. Keep
  one library per variant, select it through the loader path, and confirm
  the path with `ldd` on Linux or `DYLD_PRINT_LIBRARIES=1` on a macOS
  invocation. Record the digest of the loaded library for each side.
  The r23 and r24 MIPS relink checks ran
  byte-identical launchers with different builds of `libneverd.dylib`.
  Unit-test binaries link the archives statically and need their own link.
- **Evict the libraries before comparing peak memory.** Peak RSS (`%M`)
  counts the library's file-backed pages, and a kernel that maps a whole
  large folio on a fault makes that count depend on how each file reached
  the page cache. Two `libneverd.so` builds whose code sections differed by
  18 KB measured 6 MB apart for `--version` alone and 10 to 13 MB apart on
  every input, including inputs the change could not reach; with both
  evicted from the page cache they measured the same. Call
  `posix_fadvise(POSIX_FADV_DONTNEED)` on each variant's library before the
  first run, then alternate; read the anonymous mappings in
  `/proc/PID/smaps` when the file-backed ones still differ.
- **A sandbox can hide what the kernel charges.** mimalloc reads `/sys` to
  decide whether to use transparent huge pages, and the bench sandbox hides
  it, so no sandboxed run ever used them and the board never showed their
  cost. Outside the sandbox, while the kernel backed mimalloc's eagerly
  committed arena chunks with huge pages, a threaded fast read of
  libsqlite3 spent 0.57 s of system CPU beside 0.8 s of user CPU and more
  than twice the peak RSS; committing arena memory on demand removed both
  and kept the user CPU (`01d88684a3`). An hour later the same comparison
  tied, because the kernel had fallen back to small pages: read
  `AnonHugePages` in `/proc/PID/smaps_rollup` before believing either
  result. Time an allocator or memory-policy change inside and outside the
  sandbox, name each setting on both sides, and read system CPU and minor
  faults beside user CPU.
- **Prefer a lever local to the cost over a process flag.** Turning THP off
  removed the same cost (`4b35b04c03`), but `PR_SET_THP_DISABLE` covers
  every mapping of the process, the emulator's included, and every process
  it starts; the arena commit policy replaced it.
- **Confirm the code runs in the request.** The MBA simplifier takes 0% of a
  default decompile; a change there matters only with the symbolic mode on. A
  1,500-view sample lacked the one function that reset a session cache and
  showed 0.1% where the 3,000-view sample showed 10% of the median band
  (`85e71477f4`). Choose the sample before looking at the candidate, and keep
  the inputs where the candidate loses.
- **Isolate source layout from dispatch cost.** To evaluate a `.def` or
  `.inc`, build the same Release translation units with the declarations or
  cases expanded at their use sites. Keep row order, compiler flags and
  dependencies fixed. Compare object bytes, or compare executable sections,
  constants and relocations if build metadata differs. Identical code and data
  give the same runtime mechanism. If instruction selection changes as well,
  run a second comparison that isolates the new algorithm. Keep the build
  manifests, object digests, input hashes and paired timings together so
  another developer can reproduce the comparison.
- **Without `perf`,** sample with `tools/neverd-bench/sigprof`. For one thread
  of a GUI process, read `CLOCK_THREAD_CPUTIME_ID` around the call in a
  throwaway test slot.
- **A sampler driven by the process's CPU time drops samples while several
  threads run.** A six-thread profile held 2.6 ms of CPU per sample where a
  one-thread profile held 1 ms, so the steps that run on one thread were
  over-represented: a loop moved to the workers seemed to halve the whole
  cost of the function it calls. Read a serial step from a one-thread
  profile, or as a count of samples.
- **Lap-time a pass driver instead of reading its sampled callees.** When a
  driver runs dozens of passes (`eliminateDeadStmts`, `HighCWriter::writeAll`),
  copy `lib/` and `include/` aside, add a steady-clock lap after each
  top-level statement of the driver with totals in atomics printed at exit,
  and build a private library of the changed file against the build's
  archives. On bash this put the dead-statement cleanup at 9.8 s over 6,329
  runs and ranked its passes where `NEVERD_HIGHIR_DETAIL`'s whole-millisecond
  phase times summed to half of it. Keep the copy's headers at the build's
  revision.
- **For an effect near 1% on a busy host, pin one thread and compare the best
  of several alternating runs, and check the function's own share.** With
  other builds running, the medians of seven alternating runs scattered by a
  percent or two, while the best runs of the two changes that landed
  differed by -1.4% and -1.7% (`095a584f92`, `240d39a97d`). Two more changes
  looked right and were dropped when the shares of the functions they
  targeted did not move (2.63% to 2.79%, 1.13% to 1.07%):
  `remaining-work.md` § Rejected has both.

- **A rest between samples must sleep.** A GUI probe rested 1.5 s between edits
  in an event loop while a handler it had left connected asked a loop that had
  ended to quit at every turn, and `QEventLoop::quit()` wakes the dispatcher
  whatever the loop's state: the GUI thread spun through each rest. The
  workbench was measured hot against a tool that really idled, 0.5 ms where the
  slept path takes 1 to 3, and each run wrote 650 MB of marks until the disk
  was full. After changing how a probe waits, look at the size of one trace
  and at the marks of its loop before reading a number.
- **Read the instrument's output before its figures.** QtTest stops printing
  after 2000 messages (`-maxwarnings 0` lifts it): diagnostics added for a
  failure late in a suite were never printed. Put what a failing step saw
  into the failure's own text.

## 3. Rank by what the request waits for

- Record both shares of a hotspot, CPU and serial wall (`SKILL.md` § Measuring).
- Split by phase and by population before choosing a target. For functions of
  64 bytes or less the pipeline was 44% of a pseudocode request and the C
  writer 24%; larger functions rank differently. A fix that reaches 2% of the
  population cannot move a median.
- Judge per function when the change is per function. An image total hides a
  regression in one shape behind a gain in another.
- Separate first use from steady state. A session's first type declaration
  cost 33 to 54 ms until its preparation moved to the worker's idle time; it
  then cost 1.2 to 2.2 ms. A first visit, a revisit answered from the kept
  render (0.55 ms) and an edit are three requests with three bars.
- **When the target is far below what the pipeline costs, find out what kind
  of gap it is before ranking hotspots.** Time each stage per function,
  bucket the functions by machine instructions, and count how often each
  function passes each stage. On three inputs the stages ran once per
  function, except the HighIR cleanup (2.45 times) and the CFG build (1.26),
  no pass took more than 3% of CPU, and functions of 17 to 64 instructions
  already cost about 95 microseconds per instruction, against 2 to decode
  and lift one; larger functions cost two to four times more. So making every
  super-linear pass linear was worth 1.7x of CPU, and the rest is the
  pipeline's shape: several hundred whole-function passes over heavy nodes,
  which no hotspot fix removes. Say that before starting on the first profile
  line, and take the exact fixes from the growth column, not from the
  self-time list.
- A lap after every top-level statement of each stage's driver, keyed by
  function, gives that table for the whole pipeline from one instrumented
  build. A wall-clock lap around whole-module steps, read at six threads
  against one, lists the steps that stay on one thread.

## 4. Look for the growth before the constant

- The largest gains removed work repeated per item that belongs once per
  phase:
  - a return-tail fold recounted temporary reads for each statement
    (`68daede30b`: one library's decompile fell from 1,207 s to 288 s of CPU);
  - register DCE rewalked the operations for each intrinsic (`e54aa42afd`:
    288 s to 176 s);
  - every pseudocode request converted the same library records
    (`4b28263e42`: 23% of the request);
  - a system-call stub's request scanned 40,850 symbols six times
    (`a5afca5405`).
- **Scale the input and watch the cost per item.** A rename took 0.7 ms on a
  fresh database and 8.3 ms after 2,000 edits, because each save rewrote all
  user state. Row-by-row history made it flat (`ea00172eed`).
- **A cache that is reset is a loop that restarts.** One fallback function's
  jump-table rebuild wiped 19,293 graphs for every later request of the
  session (`85e71477f4`). Count resets, not only hits.
- **Ask where a repeated build's twin was when it started.** On capstone the
  x87 callee graph builds repeated lifts the batch made anyway. Timing each
  repeat against its twin showed 1% starting after the twin finished, 4%
  before it started and 95% while it was still running, so keeping a
  finished build's graph would have saved almost nothing. Building every
  function without the fixup first, so that no build asks for a graph while
  the others run, removed the first lift's repeats (`c41b8090fd`). Pick the
  design from that split, not from the total.
- **Time the function an accuracy change grew, not only the image.** After
  eleven more jump tables of capstone's instruction decoder resolved, its
  body went from 2,247 printed lines to 33,460 and the image's decompile
  cost 28% more CPU. The profile put 17% of the run in the walks that
  follow an argument register back from a call. Each walk searched the block
  list for every successor it took and rebuilt the index of the function's
  joins at every block it entered, which nothing had timed on a function of
  4,138 blocks. One lookup object kept for the conversion, with the blocks
  that reach a read of a register view found once per view, took that
  function's conversion from about 16 s to under 10 s, with the same text on
  1,098 corpus exports (`ac4794c077`).
- **Then the constant.** Reading strings only from the byte runs that can hold
  one took a kernel image's string scan from 260 ms to 41 ms on one thread
  and 9.5 ms on eight (`e75c37d2bc`).
- **A proof that fails at its budget is the dearest answer, and whoever asks
  again pays for it again.** The stack-offset proof kept a join it proved for
  the next query and nothing for one it could not prove. In a function built
  around one large loop about two thousand load and store addresses each ran
  the same failing proof to the per-query step limit, and seven passes asked
  again: 625 million steps in one program's decompile, 12% of its CPU, 41
  million once a failure is kept (`52ba72623b`). Count the steps of failed
  and of successful queries apart before reading the proof's code.
- **An index rebuilt after every change it serves costs its walk once per
  change.** The fold of sibling skip guards asked whether a statement outside
  the erased range reads a value. It answered from an index of the reader
  statements, built by a walk of the function and built again after each
  fold, since an erase moves the statements the index points at: 1,380 walks
  over 8.3 million statements in one program's decompile, 3.4% of its CPU.
  The question needed how many statements read the value, not which. Counts
  follow an erase by subtraction, so one walk serves a whole pass
  (`1ee8b3ffa7`): 0.7% of the CPU. When an index holds pointers only to answer
  how many, keep the number.
- **Ask whether a failing analysis could change its answer.** Module
  jump-table arbitration ran out of its budgets on every large image, and its
  failure protects every code-pointer slot and lifts every function again.
  Its only outputs are protected requested slots and unsafe writable tables.
  On PE, Mach-O and ELF PIC images no table requests a slot and none is
  writable, so the answer was empty before the analysis started; 123 of the
  126 EH-corpus binaries with tables and all seven performance inputs with
  tables were of that kind. Read the output contract before raising a budget.
- **Count every failure, not the first.** A probe that stopped at the first
  failing function named one refusal in libsqlite3. Recording each failure
  and continuing, with an allowance per function, found 22 functions of two
  kinds (14 refusals, 8 that never settle) and the same two kinds in every
  other input.
- **Tell a cycle from a slow ascent.** A per-block visit count showed one
  36-block function with a million visits per block while every function
  that settled stayed under 600. A diff of each visit's input against the
  previous one then showed a single fact appearing and disappearing on
  alternate visits. Shrinking the real function with "the solve exhausts its
  debits" as the oracle (delta debugging over its instructions) left 9 of its
  187 instructions, which became the regression test.
- **Find where an outlier's work goes before raising a limit for it.** One Go
  arm64 image needed 6.2 visits per operation where every other needed at most
  0.73; a factor of 16 to cover it cost that image 61% more CPU to take the
  traps out of one function's panic and throw calls. A per-function count
  showed slow ascents with a single retreat, and a trace showed frame pointers
  that were already imprecise and possibly outside the frame gaining one
  offset a round, offsets nothing reads. Widening those at once cut the image
  from 2.5 to 0.3 million visits and every arbitration inventory of the corpus
  by 70%, all 548 outputs identical, so a factor of 2 covers every image with
  a 2.7x margin.
- **A copy of a growing prefix per query is quadratic; keep it and replay its
  evidence.** In an O0 x86 Capstone DLL one decoder function resolves about
  2,900 indirect jumps while its prefix grows past two million operations.
  The two-table scan copied and indexed the whole prefix for every query, and
  the exact-definition index fell back to linear scans above 65,536
  operations, so the function did not finish. Keeping the prefix and a
  per-key index between queries, revalidated by content and charged as a
  fresh copy (`0381743778`), brought it to its MedIR refusal in about five
  minutes with identical outputs elsewhere. Two thirds of what is left is
  the revalidation itself: a cheaper check needs every in-place mutation of
  the instruction map tracked, not assumed.
- **Let a limit for a linear analysis grow with its input.** Fixed module caps
  (400,000 operations, 65,536 visits) refuse large modules however ordinary:
  a 403,896-operation Go image whose inventory needs 0.73 visits per
  operation took the fallback. Keep the fixed allowance as a floor and add an
  allowance per operation measured on the corpus.
- **A proof that keeps nothing through a node meets the node once per path.**
  The stable-offset proof caches no sub-proof that passes a PHI, so one
  proof met a PHI along every path to it and walked the PHI's recurrence for
  an initializer each time: on bash's LLVM route 16 million walks, 99.4% of
  them a root already walked in the same proof, 419 million steps. The walk's
  answer depends only on its root within a proof (`94d00a5cc6`, 177.7 to
  97.0 s CPU).
- **What every shard does over the whole unit is unit work.** Each LLVM
  shard's `emit()` gets every function of the unit and a mask of the ones it
  writes. Its prepasses checked every operation of every body and collected
  the unit's data addresses again in each of bash's 150 shards, 9.5% of the
  route's CPU in `emit`'s own loops. Make what does not depend on the mask
  once and hand it to the shards (`533210fcdc`, 96.6 to 84.2 s CPU).

## 5. Price the lever before building it

- **Measure the ceiling.** Make the suspected work free behind an experiment
  switch, or count what a perfect memo would save, and see how far the request
  moves. One proposed witness had ceilings of 28%, 9% and 7% on three inputs;
  a version that could be built reached 0%, 4% and 0%. It was not built
  (`6f12ecc01d` is the part that paid).
- **Experiment in minutes.** Compile the changed sources with their commands
  from `compile_commands.json` and link the objects ahead of the build's static
  archives into a private `libneverd.so`. That takes seconds where a rebuild
  after a widely included header takes hours. To learn why a proof refuses a
  case, print its reason under an environment variable in such a library and
  run the saved input through the CLI: on 2026-11-12 that found in minutes one
  cause behind sixteen failing round trips (`984dbf8e70`) that had been filed
  under a guessed cause.
- **When no function stands out, look at what every pass pays.** After the
  hotspots of a whole-image decompile were gone, two costs remained that no
  inclusive list shows. Atomic reference counts: counting the samples that
  sit at or just after a `lock`-prefixed instruction gave 2.5% in the 300
  hottest functions, 1% of it in three walks that held `std::shared_ptr` only
  to visit a graph its statements already own (`095a584f92`). Node layout: a
  312-byte expression node kept its kind, operands and indirect target on
  three cache lines; the same members in another order take 296 bytes and
  1.4% less CPU (`240d39a97d`). A member reorder needs two checks that an
  output comparison cannot give: no positional initializer of the type
  anywhere in the tree, and no assignment of a node from one of its own
  descendants, where the order of the implicit assignment decides what is
  read after the source is freed. A probe member whose assignment operator
  reports that shape found none in the lift suite or the corpus.
- **Price the cheap versions of a lever first.** Before failures of the
  stack-offset proof were kept with their conditions, three cheaper levers
  were measured on the input that showed the cost: refusing values that
  cannot derive from the stack pointer (those queries already failed in three
  steps: 0.05% of the steps), keeping only failures that ended inside the step
  limit (2.5%: the dear ones are exactly those that run out), and sharing one
  proof between the passes that ask for the same frame accesses (the passes
  rewrite the body in between). None was built.
- **Experiment switches never ship.** A bundling step should refuse an engine
  that still contains one.
- **Record the levers that failed, with their numbers.** ThinLTO, another
  allocator, huge pages, probe warm-up, a lower retention cap and a spin-wait
  on the worker thread were each measured and left out; `remaining-work.md`
  § Rejected lists them. A lever nobody wrote down is tried again.

### Refactoring a lifter hot path

Check what the decoder already supplies and which modes reach the lifter.
AArch64's `orderedAccessWidth` reads the final `b` or `h` of an existing
mnemonic to distinguish one- and two-byte memory accesses through W/X
registers. The original comment records the width rule. It gives no timing
rationale. [Original implementation](https://github.com/NeverSight/NeverD/blob/bf2153969712f30f65145f49859a4aeb73ee9845/lib/lift/AArch64/AArch64LiftSIMD.cpp#L25-L36)

Run real encodings through the normal decoder and the fast decode path used
for lifting. Both handled all 38 access forms in this comparison. With text
disabled, these inputs supplied classification only. Manually clearing the
mnemonic after a detailed decode created a state those routes never produced.
Keep a regression test for the observable memory width on real bytes.

Isolate the proposed lookup change in the same Release build, verify identical
LowIR, and report the spread of paired timings. Across 12 alternating pairs
on an M4 Max, the instruction-ID version used 1.0% more CPU at the median.
The middle half ranged from 1.1% less to 2.7% more. Elapsed time on the
shared host fell 6.1% at the median. CPU time was the metric for this
compute-bound change, so the suffix check stayed. Revisit the choice if a
supported input produces incorrect IR or a new comparison shows a repeatable
gain. [Release comparison](https://github.com/NeverSight/NeverD/pull/2603)

### Timing a command that reads files and launches a linker

Measure elapsed time and CPU for the full process tree. Keep semantic checks
outside the timed interval and verify every output against an independent
link. Alternate the order, rotate the executable paths and include both
small objects and archives with realistic member counts.

For an LLVM fork upgrade, record the linker, CLI and the SDK library the
host loader actually selected. The stock Linux r25 and r26 CLI executables
had identical bytes and loaded different `libneverd.so` builds. Compare an
update of retained objects with an update built entirely by the new fork.
Keep CPU and elapsed results for each input size and placement. A faster
large archive can hide a regression on small inputs.
[Linux release comparison](https://github.com/NeverSight/NeverD/actions/runs/47171334217/job/144485206879).

Two Linux runs using the same executable and library hashes found opposite
CPU changes on small retained archives in both modes. When repeating a
process benchmark, give each release the same number of timed and warmup
starts. Rotate separate installations, include a same-release control, and
measure CLI and linker startup independently. Report the intervals for each
runner so a change in sign remains visible.
[Independent Linux run](https://github.com/NeverSight/NeverD/actions/runs/47189145095/job/144549442056).

On macOS, mapping the private MIPS relink inputs saved about 2 ms of CPU
per update with 4.9–6.7 MB glibc archives. Elapsed time increased by 6.3 ms
in `section` and 5.3 ms in `inplace`. A sized eager read reduced elapsed
time by 3.2 and 3.1 ms in the same workloads. On small inputs, both
variants' intervals included zero. Keep the host, input size, read strategy
and both timing intervals with the decision. Test other supported hosts
before adopting a change to shared file-reading code.
[Archive inputs and paired results](../../../../docs/evidence/mips-r25-static-archive-upgrade.json).

### Comparing definition-file layouts

Compile the same translation unit twice at the same path with its Release
flags. In the second build, expand the selected `.def` or `.inc` contents at
each include site. Trace both variants with Clang's `-E -H` and check which
files the preprocessor actually opened. For example, the RISC-V lifter and
compressed decoder both reach `RISCVIntegerOpcodes.def` through
`RISCVOpcode.h`. Editing only the two `.cpp` files leaves that table included
in both builds. [RISC-V opcode header](../../../../lib/lift/RISCV/RISCVOpcode.h)

Once the traces confirm the substitution, compare each pair of full object
files with `cmp`. On arm64 macOS the two RISC-V translation units, the
PowerPC lifter and the RISC-V PLT reader each produced byte-identical Release
objects. Changing the lookup algorithm is a separate experiment. Time that
change on identical outputs and report the cost of any newly handled inputs.

### Moving work across a branch

A MIPS16 fix initially exposed the multiply's LO register during instruction
selection. The existing `cttz_i64` test caught both halves being calculated
before the branch. All six inputs still returned the right value. On QEMU's
74Kf model the two paths had grown from 27 and 28 instructions to 43 and 44.
Expanding the low product after register allocation restored the original
assembly and path counts while emitting valid object bytes. Use dynamic
instruction counts to identify extra work and target timing for a latency
claim. [LLVM change and measurements](https://github.com/NeverSight/llvm-project/pull/21)

### Adding state to a hot path

Feature work pays here too. The fast route's x87 support (2026-12-02) first
cost x86-64 about 3% and AArch64, which has no x87 code, about 1%. A
same-base A/B and a sampler found these causes.

- **A field on a per-instruction record is paid by every architecture.**
  Four x87 fields took `ExploredInstruction` from 40 to 48 bytes, and the
  walk copies and sorts one per instruction. Ten bits were needed, so three
  bit-fields went into the struct's padding byte (the rebase moves the top
  it names from along with the names, and keeps no shift), and a
  `static_assert` now holds the size.
- **Build a side result only once it is known to be wanted.** The slice of
  a bitwise operation built both operands' slices and then checked whether
  either was a number, so most of the work was thrown away.
  `ValueGraph::operation`'s share went from 2.29% to 1.71%, below the base,
  once the slices were built only where a side can be a number (a
  constant, or a bitwise, shift, widening or part operation). The text is
  identical.
- **A fact in an entry block travels through every block.** A constant
  given to each function's entry block is merged at every join and kept
  wherever no block writes it. Give it only to the functions that can read
  it.
- **A cross-unit accessor called per instruction shows in a profile.** Two
  calls per lifted instruction to read the decoder's x87 top took 0.16%.
  The top changes only when an instruction lifts, so the walk carries it
  and reads it once after each lift.

### A whole-function analysis in the first pass

The fast route's two-register results (2026-12-02) first cost 32-bit images
7 to 16% and 64-bit ones nothing. The first pass ran a new analysis, which
bytes of each value something reads, over every value and every tracked
register of every function. Four changes brought it to 1.5 to 3%, with the
same text:

- **Taint first, from what the question starts at.** Only values made from
  a call's second result, and the registers that carry one between blocks,
  can answer. A forward taint pass over the values and the blocks comes
  first; the demand loops then run over that list and those registers
  only.
- **Ask whether there is anything to find before allocating.** A second
  result read in its own block is recorded by the evaluator as it makes
  one; one carried out of its block matters only where the register is
  live there. Without either the function returns at once.
- **Count the reads a decision adds.** Telling the second pass a function
  returns a pair grew one function's parameters, and its 21 callers were
  read again. A first-pass walk from what each return leaves back to the
  registers the function was passed grows the facts before the second pass,
  so nothing is read again. Count reads per pass and per round with a
  temporary counter before guessing at a profile's spread.
- **A hook on every register access is a hot path.** Widening a loop over
  the result cells from two to three in the evaluator's read and write
  hooks showed; a per-cell table of places makes it one load.

### Keeping a reading for the next pass

The fast route read every function twice: the first pass decoded, evaluated
and analyzed it to collect facts, the second did all of it again to write the
text. Since 2026-12-27 it walks every function once, evaluates each from its
kept walk, and copies the evaluated body back for the second pass unless a
fact the evaluation took has changed. Whole images take 9 to 32% less time.
The mechanism was a small part of the work. These points took the rest:

- **Give a kept result a hash of what it took**, one entry added as each fact
  is used. A list of what a function might depend on goes stale with the next
  fact someone adds. The hash is made up again from the facts of the moment,
  and the body is read again where it differs.
- **Knowing more, earlier, changes what counts as evidence.** The first pass
  used to take a call to change every register. Once the walks told what each
  callee leaves alone, a value that only survived a call began to look like
  an argument handed on, or like the result, in integer, vector and floating
  registers alike. Use such a fact for values and leave the evidence as it
  was.
- **A guess may find no more than the whole function would show without it.**
  A jump table read from the way to the jump alone can miss the guard on
  another path, and its own edges then bear the wrong cases out.
- **Test kept against fresh, everywhere.** Each unit test of the route reads
  its image a second time with no room to keep anything and compares the
  text; the corpus runs with a bound of 1 MB beside the default one.
- **A bound on kept data needs an input that passes it.** Images under the
  bound gained 9 to 32%, and a 64 MB library read with a sixteenth of it lost
  6.5%, because its walks were made twice. It broke even with a quarter of its
  data kept and gained 7% with half. A fixed bound is a loss on some larger
  input: let it grow with the code.
- **Packing can cost no more than the page faults it saves.** Kept arrays
  packed to a third take as long to write as a plain copy
  ([evaluation](../../../../docs/item-packing-evaluation.md)). The same loop a
  word at a time cost twice as much: measure the vector form before giving up
  the idea.
- **Judge new headings by images with names.** Text that changed was sorted
  by kind of change, then held against the signatures of Go images, whose
  convention is known, and of images with debug names. The count of arguments
  each call passes, compared over a whole image, finds a lost argument that a
  reader of a diff does not.

### Vector code in an analysis made for scalars

libcrypto took three times as long per instruction as Lua, and nearly all
of that went to the few functions in 256 and 512-bit code. Three things made
the difference, and none of them was a faster loop:

- **Carry what is one operation as one.** The lifter spells a vector
  instruction element by element, several hundred operations for one of 64
  bytes, which is right for exactness and paid again by every later step.
  Recognize the run once, where the instruction's lift is cached, and prove
  it there: the same operation on the same operands, each element in its
  place. That took 21% off libcrypto and nothing off the price of scalar code.
- **Hold state in the unit the code uses.** Eight cells for a register that is
  always written whole made each read, write, join and liveness set eightfold.
  One cell for it took another 17%, and halved the largest function.
- **What an instruction leaves alone is no write.** VZEROUPPER keeps the low 16
  bytes of every register. Read as a copy onto itself it gave every function
  that ends with it a result and a parameter in xmm0.

Prove such a change by running it: `neverd-fast-check` evaluates each block's
values against the lifted operations on random state. A text that looks
better proves nothing, and most of the text changes here.

### Paying for a feature in the same push

The fast route's void inference (2026-12-02) cost every architecture 1 to
2% of CPU. Most of the variants tried to trim it changed the figure by
less than the scatter of the runs. These steps found where the cost was,
and what paid for it:

- **Rebuild the base at the change's parent.** A baseline one commit
  behind charged the feature with half a percent of its predecessor's
  cost.
- **Look at what runs on the pinned core and its sibling.** Another
  session's compiler on the pinned core made one pair of profiles read
  +9% on one image and -4.5% on another. Run
  `ps -eo pcpu,psr,comm --sort=-pcpu` first, and pin to a core whose
  sibling is quiet too.
- **Split presence from work with a switch.** A variant with the feature
  built in but switched off by an environment variable gave the same text
  as the base and cost 0 to 0.9%: the cost of the code being there,
  through layout and inlining. Switching it on added the work's 0.2 to
  1.9%.
- **Inclusive time misleads where inlining changes.** One more line made
  `ValueGraph::constant` stop being inlined, and its inclusive samples
  went from 119 to 219 with no work added: the calls of `intern` it had
  been inlined into were now counted under it. Compare totals, or a group
  of functions, across such a change.
- **Pay with a lever from the same profile.** Two changes paid for the
  feature, with the text identical on 24 images. `RegisterModel::locate`,
  `cellBytes` and `cellOffset` walked the cell ranges and divided by a
  width that is no constant, once for each operand the evaluator touched.
  Per-byte and per-cell tables, filled once with the convention, make each
  a load. The value index now keeps the high half of each node's hash
  beside it, which tells most nodes apart without loading them. With the
  feature, the route ran 0.3 to 2.1% faster than the base on 12 of 13
  images, and as fast on the other.

The SIGPROF sampler loses its output, or its process, when `taskset` itself
runs under `LD_PRELOAD`: the profiling timer of `taskset` survives the
exec and may fire before the program installs its handler. Run
`taskset -c N env LD_PRELOAD=... program`, never the preload in front.

### A command of a few milliseconds

The bar of 2026-12-27 was another tool that reads a program of 16 KB in 3 ms.
The fast route took 3 ms of the 10 ms NeverD needed on one core; the rest was
the program's start, the loader, first touches and the end. What found the
time, and what removed it:

**Measure the start as part of the work.**

- **Pair the runs, alternate them, and take hundreds.** On a shared host the
  lower quarter of the wall time of 300 alternating runs repeats to about
  1%, and so do the means of user and system time; their quartiles do not,
  because the kernel counts them in ticks. Figures of two sessions cannot be
  compared.
- **Stamp the stages with `rdtsc` in the program itself,** from its first
  instruction to its last, and take fork, exec and exit from the parent. An
  empty program and a program of one function are the floor: what the second
  costs above the first is what every input pays.
- **Count instructions to rank, never to price.** Single steps rank functions
  exactly where a sampler has no samples. They count a repeated string
  instruction once per repetition, overrate tight vector code, and see
  neither faults nor cold misses. Two tools with equal counts were 20% apart:
  ours ran through 18,300 lines of code and missed the first-level cache
  256,000 times, theirs through 12,900 and 44,000.
- **Count by call, not only by function.** A profile by function hides work
  done twice. mkfontscale cost a third more for each instruction read than
  its neighbours; counts by call showed its largest function written twice, a
  fifth of the run, because its callers had been told one argument too few.
  Compare the cost for a unit of input between inputs, and open the one that
  stands out call by call. `FastDecompileStats::Rewritten` counts this case.
- **Repeat the work in one process** to tell cold from warm. Four fifths of
  the route's time stayed when it ran again, so its price is its instructions
  and their spread, not its first touches.
- **Settle the files.** What a page of code costs depends on how its file
  reached the page cache: with large folios a fault maps 16 pages for
  0.35 µs, without them for 0.9. Read every program and library to its end
  the same way before the first run, and compare copies made the same way.
- **Write to memory when comparing compute.** A tool that syncs its output
  waits 4 ms for the disk; that is its user's time and not its work. Report
  both.
- **Link both states at several displacements before believing 0.2%.** The
  interval of repeated runs does not cover where the linker put things. The
  same two states of the source read +0.20% [+0.06, +0.39] as two programs
  each, 32 bytes apart, and +0.12% [-0.06, +0.28] as five each, 1 to 20 KB
  apart. An object of padding before all others makes the displacement.

**What a start pays for.**

- **Give the short command a program of its own.** `libneverd` starts for 4
  to 5 ms. `neverd` is a small static program now that reads a plain input
  itself and becomes `neverd-cli` for everything else (`tools/neverd/entry`).
  It is position-independent: a static program at fixed addresses starts by
  registering every unwind record it has, 4 million instructions here.
- **Count relocated pages, not bytes.** A page of `.data.rel.ro` is read,
  copied and written at every start, whether the command uses it or not.
  Sort the offsets of `readelf -rW` into the symbols of `nm -S` to name the
  tables. A table of numbers costs nothing whatever its size; one whose rows
  point at texts has a relocation a row. Lay the texts behind one another in
  one constant and keep offsets (`neverd/support/ConstantNames.h`). With the
  tables gone and the pages asked for in one call, what is left costs about
  0.5 µs a page and is not worth another rewrite.
- **A constant the compiler cannot evaluate is code that runs at every
  start.** Clang and MSVC stop after about a million steps, so a table of
  more than some 100,000 characters becomes a constructor. Look for the
  object's `.init_array` after such a change, not only for its text.
- **Ask the kernel for pages in bulk where they are all written.** One
  `madvise(MADV_POPULATE_WRITE)` over the relocated part makes its pages for
  half the price of one fault each. The same over the heap gained nothing:
  the allocator did not take those pages. Committing the allocator's arenas
  whole, in small pages, took 45 `mprotect` calls off a run of 2 ms; huge
  pages cost more to clear than they saved.
- **A first run waits for every large page it touches.** Where the program is
  not in memory and its file is mapped by pages of 2 MB, each one that holds
  something the command runs is read whole, one after another. fc-cat needed
  23 of them, 49 MB, and that run took 26 ms where a later one takes 4. The
  linker places archives in the order they are named: naming the components
  in the order of their use (`LINK_COMPONENTS` of `neverd`) left 19 and took
  4 ms off, and later runs take as long as before. Reading ahead from threads
  started in `main` and reading one large page at a time (`MADV_RANDOM`)
  gained nothing that repeats. To count them, drop the file with
  `posix_fadvise`, run once and ask `mincore`. Compare files written at the
  same moment: here the other tool's first run took 10 ms just after its
  program was written and 18 two days later.
- **CPUID is no register read.** A leaf costs 0.1 to 1.3 µs. Ask once.
- **An optional library that is not there costs a search.** oneTBB looked
  for a resource manager in every directory of the loader's path, 30 system
  calls, at the first arena. `strace -c` shows it, a profile does not.
- **Do not open the input twice.** Three later stages opened the file again
  to learn what the loader already had, and a digest of all its bytes was
  computed that this command never reads.

**What a small input pays for.**

- **Size a table by what fills it.** The registers' cells were 1364 because of
  AMX tiles no such program uses, and every table indexed by a cell was four
  times as long as it had to be. The table of lifts was cleared whole for a
  program of 40 instructions.
- **A cache that admits at the second sight serves only what repeats.** In a
  small program nearly every instruction is seen for the first time, lifted
  twice and never kept. Keep it at first sight while the table has room.
- **Objects built once per pass are built four times per run.** Hand the
  calling thread's worker from one pass to the next.
- **A fact of a name is asked once per name,** not once per slot, stub and
  call that carries it.

**What gained little or nothing here,** each measured: a profile for the
route's own objects (3%), `-Os`, ordering whole functions by first use,
functions in sections of their own, prefetching the code, running each phase
over all functions before the next, a fixed-address program, lazy relocations,
a worker pool kept between passes, bodies kept unpacked, and fewer threads for
a small input.

Moving blocks inside functions is what reaches the cold misses. BOLT in its
in-place mode took a third of them and 0.2 ms of a run of 4.6. It is not used:
the program it instruments or relocates does not run, and the in-place result
depends on how the static program finds its own headers.

Forks are part of the measurement: a build takes oneTBB, mimalloc and the
others from the default branches of their forks as of its first configuration
(`.neverd-deps/snapshot.json`), so two trees of one commit may differ.

**Where it stood on 2026-12-28.** Lower quarter of the wall time in ms over
80 to 150 alternating runs (9 for the last three), NeverD first, the other
tool second, on an i9-13900H shared with other work:

| Input | Default threads, to disk | Default threads, to memory | One core, to memory |
| --- | --- | --- | --- |
| one function | 2.91 / 7.54 | 2.83 / 2.63 | 2.16 / 2.02 |
| fc-cat, 50 functions | 6.17 / 9.72 | 6.10 / 5.22 | 4.13 / 3.55 |
| getopt | 6.50 / 11.53 | 6.46 / 6.57 | 5.18 / 4.73 |
| mkfontscale | 13.11 / 19.85 | 14.13 / 15.80 | 17.58 / 18.62 |
| agetty | 12.35 / 26.11 | 14.54 / 22.89 | 24.03 / 26.96 |
| lscpu | 13.37 / 42.85 | 13.80 / 38.90 | 38.71 / 48.19 |
| sqlite | 78.4 / 324 | | |
| libcrypto | 283 / 492 | | |
| ntoskrnl | 856 / 1739 | | |

All of these are of programs already in memory. Where neither tool waits for a
disk the other one is still ahead on the smallest inputs: on one core on eight
of the fourteen measured, by 0.1 to 0.6 ms, and at default threads on four, by
0.2 to 0.9 ms. System time is level there; the rest is user time for as many
instructions over more code. 40 of the functions of fc-cat are stubs of
imports, two instructions each, and each runs through every stage: two fifths
of the run's misses for code and a sixth of its instructions. No single step
of theirs stands out. The first run after the program has left memory is
slower than the other tool's on such inputs by 5 to 10 ms, for a program of
82 MB against one of 6: functions placed by use one by one may close that, for
a list of some 900 names to keep current.

## 6. Prove the fast path exact

- **Give a memo whose exactness rests on an argument a self-checking build.**
  Build a private library whose memo, on every reuse, recomputes the answer,
  returns the recomputed one and counts the reuses that differ, and run it
  over the corpus: the old program's output with the memo's error count. The
  recurrence memo's argument (completed reach-memo entries never change,
  published reload answers are fixed) met 113 million reuses across the 608
  images and no difference (`94d00a5cc6`).
- **Bound a non-monotone solve by the step that breaks it.** The module
  address solve joins a block's earlier inputs only after one block has lost a
  fact 128 times. Over 157,189 functions the 200 that never settle lose one
  every second visit and every other function at most 22 times, so every
  function that settled keeps its exact result. A bound on changed inputs
  instead had to sit above slow but monotone ascents (522 visits of one block
  in a function that settled) and cost an oscillating function about eight
  times as many visits before it ended.
- **Parallelize an all-or-nothing solve only where every budget failure is
  hard.** Any exhausted account fails module arbitration's whole inventory, so
  its functions are solved in parallel, each capped by what the others have
  not yet charged, and charged in function order afterwards: the outcome is
  the serial one, and a failing inventory stops near its allowance instead of
  after all its work. The local-unwind solve's frame proof withholds a proof
  instead of failing when its account runs out, so it stays serial. The test
  finds the least completing budget on one thread and checks that every thread
  count completes there and fails one below.
- **Solve only what the caller reads.** EH continuation discovery solved every
  function for the returned values only catch funclets have, and ran a whole
  module local-unwind inventory on images that import no `_local_unwind`;
  ntoskrnl and Go Windows exhausted that inventory and lost the discovery.
  Scoping both changed no output and cut the Rust windows-msvc probe's wall
  time by 30%.
- **Remove the cause you name before you write it down.** The arbitration
  commit blamed the fallback's protected set for an ntoskrnl dispatch the
  fallback left unproved. A probe that kept the fallback but dropped the
  protection, the branch preservation, and both, left the dispatch unproved
  every time; one that also dropped the published-branch history proved it.
  The cause was a lost-table verdict taken before the rebuild's last resolve
  (`a3e5abd7ba`), and the wrong message was already pushed (`3533bc3bee`).
- **Identity over a corpus, not a spot check.** Hash every non-timing output,
  the whole payload and not only the text, for each view of a large sample, in
  forward and in reverse order: 2,980 of 2,980 identical both ways is the form
  of the claim. For the C writers, compare every function of the 384-binary
  corpus (60,471 functions) and the whole files of the regression inputs.
- **A memo is exact when turning it off changes nothing.** Add a switch that
  disables it and compare every output; run the sample in reverse to rule out
  history dependence. Two session-cache defects were found this way
  (`85e71477f4`, `bcbbc2926a`).
- **Tell information state from memo error.** A view rendered before the
  image's call summaries are solved may differ from the same view rendered
  after. That is one answer per state. A memo defect is two answers from one
  state.
- **Measure every kind of run the change reaches.** The deferral cut a whole
  capstone decompile by 12% and made a 250-function selection 30% slower: in
  a selection the cache keeps callee bodies, and the callee graph builds it
  removed had been keeping them for the call summaries, which then lifted the
  callees again a few at a time. The A/B of whole-image runs could not show
  it; a profile's single-thread stretches did. Selections keep the single
  pass (`c41b8090fd`).
- **Run the base twice before reading a difference.** A whole-image identity
  check of ntoskrnl differed in one function's exception region labels. Two
  runs of the unchanged build differed in the same lines: parallel C emission
  numbered those labels per worker thread (`11e29f6e8a`). An identity claim
  needs a base that matches itself.
- **Keep a failure only for a query that starts the same proof, and record
  what the proof looked at instead of arguing what it could look at.** A
  join's failed proof depends on the query through the depth it starts at,
  the steps it has left and those of the query's own definitions, still
  active above the join, that the proof happens to meet. The kept failure
  holds the depth, whether it ran out of steps and from how many, and the
  definitions it looked at; a later query takes it only at the same depth,
  with the same active ones among those definitions and, for a proof that ran
  out, no more steps left. Two looser rules left every corpus output
  identical and were still wrong: a query's own active chain makes a revisit
  cheaper, so a proof that ran out for one query can finish for another
  (`52ba72623b`).
- **For a memo inside a prover, the oracle is the prover without history.**
  That change's test generates graphs (joins, copies, displacements, masks,
  wide containers, runs of shared and of nested joins up to both limits of a
  query) and requires a batch, in both orders, to answer each query as a
  separate proof does; 2.4 million such graphs were run before it landed, and
  600 stay in the suite. One defect planted per reuse condition and per
  recording site must fail a test: two of eight were first caught only by the
  generated graphs, and each then got a case of its own.
- **Check a kept summary against its own recount, not only against the
  output.** For the reader counts above, a build that also asked a walk of
  the function each question and recounted after each fold ran the corpus:
  54,264 questions and 12,570 folds agreed. Of six planted defects, tests
  caught five. The sixth, keeping what a rewritten guard read before, changed
  no output anywhere, because the merged guard still reads those values; only
  the recount found it. Bookkeeping that cannot change an answer today still
  has to equal the recount (`1ee8b3ffa7`).
- **Prove the tests can see a wrong fast path.** Plant a small defect in it,
  such as a bound off by one or a dropped invalidation, and require a test or
  the differential fuzzer to fail. Eight plants were all caught for the name
  index; the string scan's fuzzer was accepted only after planted defects
  failed it. A test binary that links the library statically proves nothing
  when only the shared library is swapped: rebuild the binary, and rebuild
  from clean sources afterwards.
- **Identity over samples does not make a skip sound.** A skip of x87 call
  proofs in x64 functions that name no x87 register left the corpus and
  capstone byte for byte the same and cut 25%, and was wrong: a wrapper
  returns its callee's ST(0) without naming a register, which
  `X87CallStack.ProvesCrossBlockResultsBeforeExpandingLoopStates` (it
  iterates X86 and X64) showed. Before a skip, state why the skipped work
  cannot change the output, and run every suite of that area; prefer a memo
  whose dependencies are recorded to a predicate that guesses.
- The identity runs cost more machine time than the change does. They are
  still cheaper than one wrong-output report.

## 7. Compare with another tool on equal work

- Same host, same run, alternating, each tool driven the way its user drives
  it: an interactive request path, not a batch mode that skips work.
- **State what each side computes.** A tool that answers from a stale cache
  has not done the work: one served a caller's old pseudocode after its callee
  was retyped. The fair figure is the time to a correct view.
- **Report where you lose.** The statistic that still loses is the next item
  of work.
- **Start both where a user starts.** The other tool repainted nothing after a
  scripted rename and both views after its own Rename command, so its figure
  is taken from the moment its dialog is accepted. The workbench is then
  measured the same way: focus on the view, the cursor on the name, the key,
  the dialog filled and accepted, the clock started there. A call of the
  session's API after 1.5 s asleep is another regime, two to five times
  slower, with no counterpart in the other tool; report it apart.
- **Say what the figures were taken on.** Offscreen, a dialog does not always
  take the window's activation and give it back; under a window system it
  does, around every dialog, in both tools. A margin smaller than the repaint
  that follows activation is not yet a margin there.
- Decoders follow `tools/neverd-bench/decoder-comparison/README.md`: public
  APIs only, one build configuration for every library, modes that do
  different amounts of work kept apart, and acceptance differences left
  visible.

## 8. Latency paths: worker and GUI

- **Measure the real client.** A harness that modelled the GUI assumed pages
  stayed kept across an edit. The real GUI sent blank tags and received whole
  pages (`751d69c211`), and refreshed the listing twice (`085b510e74`).
- **Draw the chain of round trips for one user action.** After an edit, list
  refreshes queued ahead of the visible view's own read on a serial
  dispatcher. Letting the visible read go first took a cold pseudocode view
  from 33 ms to 12.6 ms (`d2c7d58d6e` and the priority change after it).
- **Look for synchronous durability in the interactive path.** An `fsync`
  inside an edit belongs behind the reply, with a stated recovery rule for the
  window it opens.
- **Carry what the next request will ask.** An edit that returns the reads of
  the pages its views show saves their round trips (`1a7897e82b`); renders kept
  through edits that cannot reach them answer a reopen without work
  (`9523b03d49`).
- **What is carried is paid for by whoever waits for the reply.** The lines a
  listing shows cost the edit's reply 0.2 ms warm and about 1.2 ms after a
  rest, and the pseudocode's page waits with it. Carry them where the listing
  is the view worked in, or where the other view already shows the result;
  elsewhere let the listing read them behind the reply.
- **Ask which view is worked in, not which has the focus.** An edit made
  through a dialog leaves as the dialog closes, and whether the view has the
  focus back by then differed from run to run. The window already knows the
  last analysis view used; the rule reads that.
- **Give the answer to the view its reader looks at first.** With one turn for
  every view, a listing took its carried lines ahead of a pseudocode view that
  still had the change to show: 11.5 ms where it had taken 7.6. Two turns,
  the view worked in and the views with something new first, brought it to
  9.4.
- **A synchronous repaint pays for the whole window.** `QWidget::repaint` of
  one row syncs every dirty widget of the top-level. After a dialog closed,
  the row's 9 k pixels came with 598 k of title bar and functions list, 3 to
  10 ms in half the samples. Time the repaint, and list what else it painted,
  before blaming the code in front of it.
- **Hold a view to what it asks to paint.** A test that counted paint events
  failed when the dock that holds the view updated all it holds. Count at the
  one place where the view asks its viewport to paint, and keep the comparison
  of the window's pixels with the view painted afresh.
- **Look for the session's own commands between an edit and its views.** The
  worker writes the project's files behind an edit, the file watcher answers
  300 ms later with a command, and a command that waits keeps cached answers
  from the reads behind it and a rename from being read ahead. Tests with
  several edits in a row met it one run in four.

## 9. Land it so it stays

- One cause per commit. The message says what repeated, what it cost and how
  identity was shown.
- **After a rebase, read the other side's diff of every file both sides
  changed, clean merge or not.** On 2026-11-12 one side made the demanded-bits
  mask width a variable while the other added a mask of the former fixed width
  to the same file. The two never touched the same lines, and a mask of another
  width is an assertion in a checked build and garbage in a release one
  (`2afaa4d7c8` carries the corrected form). `comm -12` of the two
  `git diff --name-only` lists names the files to read.
- **Correctness batches pass the timing gate too.** A batch that touches shared
  passes runs the alternating whole-file A/B on the regression inputs before it
  is pushed, as a merged PR does (`SKILL.md` § Measuring).
- **`dev` moves under a long verification.** Rebase onto an explicit commit,
  update each moved submodule by name, and verify in proportion to what moved:
  the full grids when a decoder, lifter, pipeline or backend file changed, the
  focused suites otherwise.

## 10. Changes to the Capstone fork

On 2026-11-12 the user told one session that its changes to Capstone must
outperform iced. The instruction was about that session's changes. Whether it
binds every change to the fork is the user's to say. When this was written
nobody had measured the fork against iced from this skill's side, so the
fork's present standing is not claimed here.

- Before changing the fork, or bumping its pointer for a change of your own,
  measure. Build two `compare` binaries, one per Capstone archive, as
  `tools/neverd-bench/decoder-comparison/README.md` describes. Then
  `measure.py --baseline <compare> --candidate <compare> --manifest <corpus>
  --metadata <build-inputs> --out <dir>` times the baseline, the candidate,
  Zydis, XED and iced on every case of the corpus in the scan, format and
  detail modes. Report the candidate against iced and against the baseline
  from the paired samples. If the baseline itself trails iced in a mode, say
  so before changing anything.
- Show field equality separately with `decoder-snapshot`, and run the fork's
  own x86 tests. NeverD's lifter reads the detail contract (opcode bytes,
  operands, access), so the decoder-contract unit binaries and the default
  route of the semantic grid run on the bumped pointer as well.
- An adaptation on NeverD's side of that contract is not a decoder change:
  `1f99eefec3` edits lifter validators only, and the harness links public
  Capstone APIs alone. Check such a change with the decompile timing A/B.
- Practice, not part of the user's sentence: one owner at a time. When
  another session is bumping the pointer, do not edit the fork beside it.

## 11. Changes to the Unicorn fork

The fork's x86 work is measured with `tests/benchmarks/x86` in the fork:
throughput, branch and state benchmarks, each row validated, and
`compare.py` for alternating rounds.

- **Link every engine the same way.** One build of the fork ran 14% to
  43% slower on 256-target branch rings through the CMake-linked benchmark
  than through a hand link of the same library; with a later build, four
  link variants measured alike. The cause was not isolated. Build each
  engine's benchmark, the reference tool's included, with one compiler
  command that differs only in the library, and never compare across link
  styles.
- **Reach the path you mean.** Short starts run in the first-pass
  interpreter, so a test of translated code must loop inside one
  `uc_emu_start` that begins at an instruction the interpreter rejects,
  such as JMP r32/r64. The first shared-dispatch test began elsewhere and
  passed under all five mutations of the code it was written for.
- **Restore mutated sources with a new timestamp.** `cp -p` keeps the old
  mtime, ninja keeps the mutated object, and later mutations stack.
- **Price TranslationBlock layout.** One extra 8-byte field cost 25% on
  engine creation, and moving `x86_linked_pc` slowed calls. Pass data that
  lives for one translation through `TCGContext`, and time `create-*` and
  `calls` after any layout change.
- **Expect wide noise on a busy host.** With other jobs on the sibling
  hyperthread, one binary varied by 1.7x between runs. Take 12 to 20
  alternating rounds and read the medians and the minimums together.
- **Confirm a small loss on a quiet core before chasing it.** Under a load
  average of 20 to 40, the 64-bit tight loops read 0.96x to 0.99x of the
  reference tool and a 64-bit 256-target ring 0.95x. On an idle
  performance core the loops tied within 0.2%, at their dependency-chain
  bound of two and three cycles per iteration, and the ring won by 1.75x.
  An unsafe build without the back-edge exit poll tied too, so the poll
  was not the cost.
- **Bound a lever with identical links.** An unsafe build with the guards
  removed was linked by hand and its baseline by CMake, so its 1.3x mixed
  the lever with the link. Build the bound and the baseline alike.
- **Pin down code layout before reading a per-call delta.** A single step
  costs 14 to 27 ns. Moving `x86_resident_scalar` by 32 bytes within a
  cache line, with its code unchanged, slowed unhooked steps by 3% to 8%,
  and inlining a 73-byte helper into `uc_emu_start` slowed single steps,
  whose path the helper does not touch, by 5% to 10%. The per-call entries
  are now aligned to 64 bytes. Time an identical copy of the binary to
  learn the noise floor (2.6% on an idle core) and compare function
  offsets modulo 64 when an untouched row moves.
- **Re-measure an unsafe bound on an idle core.** Removing `sigsetjmp` from
  observed steps measured 11% to 17% under load and 2% to 5% idle.
- **Judge a change by the weakest row of the whole board.** Inlining one
  helper into the observed-run path sped hooked short programs by 5% to 9%
  and slowed block-hooked steps, which never run that code, by 5%. The
  cause was not isolated; aligning the step entry points to 64 bytes did
  not remove it.
- **Benchmark the library the consumer builds.** NeverD compiles the fork
  with Clang, position-independent, for six guest architectures. That
  build ran single steps 7% slower than the fork's own GCC build, which
  turned a block-hooked step row from a 1.08x win into a tie.
- **Profile what a client does between calls.** 32-bit single steps ran
  9% slower than 64-bit ones with the same instruction count per step and
  the same addresses; the cost was in reading EIP back after each step,
  through a longer branch chain than RIP's.
- **Count instructions when the timer cannot be trusted.** Where `perf`
  is not permitted, a `ptrace` single-step profile of the benchmark row
  gives the same counts under any load. Divide by the number of entries
  into the run loop to get instructions per run, and diff two builds by
  function. It found 605 instructions that one new field's bookkeeping
  had added to an engine's lifetime, and a 32 KiB clear that had always
  been there. It also cleared a suspect: three short-run rows timed 1% to
  3% slower and had gained at most five instructions in 1,100, and a
  build without those five timed the same. Equal counts mean layout; a
  higher count names the function.
- **Keep locals out of a loop that holds a `sigsetjmp`.** A flag held in
  a local variable across the run loop's `sigsetjmp` slowed every short
  run by 4% to 6% on a performance core, for three more instructions per
  run. Moving the flag's field in the CPU state did not help; testing the
  field directly, with no local, did.
- **Clear a creation-time cache at its first use.** A new engine cleared
  a 32 KiB block lookup cache that a run without translation never reads.
  Clearing it at the first lookup shortened that engine's lifetime by a
  quarter. Put the check at the first use, not at the entry of the run:
  the interpreter that makes the cache unnecessary runs inside the run.
- **Leave unused state out of a copy by a bit the architecture keeps.** A
  saved context carried 8 KiB of AMX tile data that almost no guest
  touches. The state component bitmap already says when the tiles are in
  their initial state; skipping them then made a save and a restore twice
  as fast, and paid for 440 bytes the same round added.
- **Rerun the slowest rows of every board before merging.** A geometric
  mean of 1.00x hid one short-run row at 0.85x, and a loaded host showed
  branch rows at 0.65x that were level. Take the slowest rows of each
  board, not of one, and rerun them as interleaved pairs on the normal
  build and on one with 64-byte function alignment, on both core types. A
  row that stays behind on both builds gets an instruction count.
- **Time one program per core.** Four benchmark processes started
  together on one core each read two to four times too slow, and the
  minimum over repeats did not remove it.
- **Probe instruction mixes the boards do not hold.** A board with no row
  behind says nothing about an instruction it never runs. Loops of four
  instructions around one instruction each (a shift by CL, NEG, CMOVcc
  behind an addition, LAHF) showed which ones the native loop lowering
  does not admit: those loops run in ordinary translated code, several
  times slower than the admitted ones.
- **Keep cold code out of a hot translation unit.** A few lines added to
  the wrapper of the helper stores changed what the compiler inlined into
  the helper of translated 32-bit stores, which lies in the same file: a
  hooked store took 205 instructions where it had taken 197, and the
  hooked rows of every board ran 2% to 5% slower. Moving the new lines to
  a function in another file restored them. Prove it by comparing the
  object's functions with addresses and line numbers stripped: 317 of 321
  were identical afterwards.
- **A helper that calls itself costs every caller.** A new case of the
  flag helper computed its answer by calling the helper again. Every other
  call paid one instruction for it until the case moved to a function of
  its own.
- **Count on a loop that mimics the row.** A board row takes twenty
  minutes under the single-step profiler. A loop of the row's one
  operation (a hooked store and a hooked load, say) gives the same count
  per iteration in twenty seconds.
- **Quote instruction counts and performance-core times for loops that
  live in helpers.** On an efficiency core such a loop moved by a fifth
  with the link of the library, while the translated code was the same
  byte for byte.
- **Break a fast path on purpose before trusting its test.** A lowered
  loop falls back to translated code and a short store path to the long
  one, so a test that compares results passes when the new code is never
  reached. Mutate each line and each rule in turn and require a failure.
  What the mutations found in the tests themselves: a loop reached
  through a leading NOP runs its first trip, and takes its fault, in the
  entry block; the last trip of a lowered loop runs in translated code
  and repairs what a wrong store before it left stale, so a bound is
  pinned only by a run that ends in a fault right behind it; the first
  pass runs MOV, ADD and CMP without translating them, so a function that
  must be a block starts with an instruction it does not take; with a
  block hook a block does not outlive a change of the run's end address,
  so a routine is kept in translated code with a redundant segment
  prefix; and a generator whose low bit alternates gave every run the
  same carry.
- **Vary where the data lies, not only what the loop does.** A decoder
  loop took 0.6 ns a byte with its buffer in a mapping of its own and
  62 ns with the buffer on its own page, where every store looked for
  translated code under it. The boards had no such row. Time each shape
  with the buffer apart, on the next page and on the code's page.
- **Let the counts name the avoidable work.** A store beside code took 634
  instructions. By function, 194 of them were two lookups of the same
  mapping, 135 a bitmap test behind a page walk, and 170 a helper written
  for stores that need hooks. Answering the lookups and the bitmap test
  directly, in the functions that held them, left 414 and touched nothing
  else. A check of the page's tag and bitmap in front of all of it leaves
  130, in the file the next point is about.
- **A hot file can sit at the compiler's inline budget.** That check went
  into the file where the helpers of translated loads and stores are
  compiled. The boards then read four rows with memory hooks at 0.77x to
  0.91x, rows that never take the new path: the added lines had changed
  what the compiler inlines into the store helper, and a hooked store ran
  33 instructions more. One call added to the slow function still cost 8.
  Before a validation run, compare the hot object with the last landed
  round byte for byte (`objdump -dr` of the object taken out of each
  archive) and count a loop of one hooked store and one hooked load. If
  the object has to change, state the inlining with attributes first, and
  count under both compilers: Clang had left 80 more instructions in
  calls than GCC on that loop.
- **Equal instructions are not equal time.** Two builds whose helpers have
  the same code read the rows with memory hooks up to 5% apart, by where
  the linker puts them. Fourteen instructions fewer in 497 did not show
  against that with GCC. Claim an instruction count for such a change,
  and a time only where it clears the placement noise, as it did with
  Clang at 12% to 35%.
- **A comparison that masks constants does not see a moved field.** The
  object comparison of the validation run replaces hexadecimal constants,
  so a field added in the middle of the engine structure, which moves
  every offset behind it, shows nothing. Add fields at the end, and use
  the byte-for-byte comparison when identity is the claim.
- **Keep the sibling thread idle.** Two logical cores share one P-core. A
  sanitizer run on one moved the paired readings on the other by 2% to
  9%, and the same pairs read level an hour later. Run nothing of your
  own on the sibling of the core you time on, and no instruction counter
  anywhere meanwhile.
- **A test of a fast path has to end where the fast path's result
  shows.** A loop that ends in the LOOP instruction leaves the flags of
  its body, but the last trip runs in translated code and writes them
  again: only a budget that ends the run inside the next trip, in front
  of the instruction that writes the flags, reads what the fast path
  left. Mutations that the first test did not catch named each missing
  stop.
- **Time the case a new fast path still refuses.** Making byte loops
  eligible for lowering sent each trip of a loop that could not be
  entered through the entry check first: 77 ns where it had been 62,
  until the entry was made to succeed there.

## When the number does not move

- If the statistic you aimed at does not move in a balanced A/B, the change is
  not a performance change, whatever a targeted benchmark says. Land it for
  another stated reason, as the name index was for removing six symbol scans
  from each stub request, or drop it.
- Stop where the remaining levers are approximations. A fast path that cannot
  decide takes the exact path; a speedup that changes an answer is a defect.
