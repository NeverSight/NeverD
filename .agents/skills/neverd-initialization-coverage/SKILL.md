---
name: neverd-initialization-coverage
description: Verify byte initialization and output evidence in NeverD scans of owned native programs. Use for runtime-indexed or backwards reads, partial writes, local stack loads, returned bytes, indexed_read_output or UNKNOWN, and cold-start regressions on those ELF controls.
---

# Verify read initialization coverage

Use the native static audit to answer a byte-level question. Identify the source address, the number of bytes consumed, and which writes can reach that read. A bounds check establishes where those bytes are. Initialization requires evidence of their prior contents.

## Establish an observable control

1. Pick a small program whose source and storage contract you know. Record the compiler target, flags, binary hash and NeverD revision. Use a returned value or another ordinary observable use to keep the load in the compiled program.
2. Run `neverd scan <binary> --analyzer=audit`. Capture the JSON and exit status. Check the format, architecture, Audit state, `coverage_complete` and any `uninitialized_read` findings.
3. Compare programs that differ in one property. The repository has Win64 controls for the following cases. Each has one direct read and finishes with aggregate `SAFE`.

| Ordinary operation on a caller field | Expected Audit evidence |
| --- | --- |
| Read a word with unknown incoming contents | One `outside_or_unresolved` |
| Store a constant word, then immediately read its first byte | One `preceding_constant_store` |
| Store one byte, then read the whole word | One `outside_or_unresolved` |

For local stack storage, compare a covered load with a read before the write. Inspect the finding's instruction address and verdict. A read spanning the entry stack pointer also depends on caller storage. When the compiler removes or reorders the operations, inspect the machine MedIR consumed by Audit before changing an expectation.

## Check a runtime index and its output

Use a fully initialized input for the native reference run. Record the compiled function, its input extent and its output contract. For a backwards lookup, account for the largest distance, the smallest distance and the whole load width. Use the same compiled function object for the scan and the reference executable.

Read `analyzers.audit.indexed_read_output`. On a single retained indexed load, the nonzero bucket in each histogram answers the corresponding question. For an image with several reads, the counters summarize the inventory. Use a function-sized control to check an individual case.

| Compiled control | Written before read | Reaches function output |
| --- | --- | --- |
| Initialize a word, copy a byte from a bounded runtime distance to the returned cursor | YES | YES, returned storage |
| Return the selected initialized byte in a scalar | YES | YES, returned value |
| Fully replace the only copied byte at an independent returned address before exit | YES | NO |
| Use the selected byte to compute the returned address, then overwrite the copied byte | YES | UNKNOWN |
| The allowed source range extends beyond the known write | UNKNOWN | UNKNOWN |
| A width-changing address view hides the identity of the original buffer | UNKNOWN | UNKNOWN |
| Apply arithmetic to an initialized byte before returning it | YES | UNKNOWN for whole-byte transport |
| A recognized native indexed load vanished from machine MedIR | UNKNOWN | UNKNOWN, with `unmatched_native` |

For a native ELF control, run both `binaries/indexed/<profile>-append.elf` and `<profile>-caller.elf` under `unittests/safety/fixtures/elf-profiles`. Each has one indexed load. Require `YES/YES` and one `returned_storage` for append, and `UNKNOWN/UNKNOWN` for caller. The caller control uses initialized storage in its reference execution. Its binary supplies no prior write inside the scanned function.

| Profile | Inspect in the compiled append function |
| --- | --- |
| MIPS n32, big and little endian | Check the lanes of both partial-word stores at every alignment, including their endian-specific endpoints. Follow the low-word arithmetic to a sign-extended `v0` and include the final delay-slot store. The address proof is scoped to Linux n32 user ELFs with user-range load segments and a GNU stack header. |
| PPC32 | Recover the signed bound from the register carrying the OR mask. Follow the updated cursor into `r3`. |
| RISC-V ILP32D and LP64D | Check the union of four single-byte writes, the final store and the live cursor in `a0`. A validated alignment guard preserves these bytes on normal return. |

One unresolved indexed read contributes `UNKNOWN` to the scan verdict unless an independent finding establishes `UNSAFE`. Zero indexed reads leave this property's verdict `UNKNOWN`. Verify both the JSON and the CLI exit code. For normal library inputs, compare output bytes or a known return value against a reference even when the static result is inconclusive. Standalone musl `memrchr` reads caller-supplied bytes. Its runtime result can be checked exactly while its static write evidence stays unknown.

## Check a copy through native calls

Run `neverd scan` on each profile's `*-lookup.elf`. Match `function_va`, `call_va` and `callee_va` to the wrapper and inspect its physical arguments and the bodies of `memmove` and `memcpy`. Check the full source width at every allowed distance and destination alignment.

| Profile | Required machine evidence |
| --- | --- |
| MIPS n32 in both byte orders | Follow the partial-word initialization, count in the delay slot and complete sign-extended return pointer. For `copy2`, check both original lanes at distances two and three. |
| PPC32 | Follow the linked call, nested call, return-address save and reload in the caller's linkage area, stack restoration and returned cursor in the successor block. |
| RISC-V ILP32D and LP64D | Verify the direct tail transfer preserves the wrapper's incoming link and stack. Trace the full pointer returned in `a0` back to the destination. |

| Fixture suffix | Written before read | Reaches output |
| --- | --- | --- |
| `lookup` | YES | YES |
| `lookup-caller`, whose input the harness initializes | UNKNOWN | UNKNOWN |
| `lookup-return-base`, which returns a different address | YES | UNKNOWN |
| `lookup-constant`, whose local `memcpy` writes a constant | UNKNOWN | UNKNOWN |
| n32 `copy1` and `copy2`, with identical bounded starting addresses | YES | YES |
| n32 `copy2-partial` or `copy2-changed`, with a missing source write or a replaced second byte | UNKNOWN | UNKNOWN |
| RISC-V `lookup-callee-return`, whose callee copies the original byte and returns the next address | YES | UNKNOWN |

Inspect `call_sites[].read_context` for the load inside each callee. On the original musl 1.2.5 n32 lookups, expect 16 cases in both byte orders. The source is one to four bytes behind the destination. A one-byte copy makes these ranges disjoint, so `memmove` delegates to `memcpy`. In `memcpy`, an unaligned source takes the byte load at `0x20178` and the store at `0x2017C` in 12 cases. A word-aligned source takes `0x205EC` and `0x205F0` in four cases. Both stores reach the returned buffer. The other 52 load sites in `memcpy` and six data loads in `memmove` are unreached for this call. Two additional `memmove` loads restore private stack slots. Match the function VA, read VA and op sequence when inspecting a site. A different caller can select different paths. The unrestricted inventory still has 60 unknown reads and the call contributes one `YES/YES`, so the image verdict is `UNKNOWN` with exit 1.

To see which machine load supplies the byte at a particular call, select the call, then read its per-function evidence from the saved scan report.

```sh
jq '.analyzers.audit.indexed_read_output.call_sites[] | select(.call_va == "0x20820") | .read_context' report.json
```

Check that `lookup-return-base` retains the same source sites with `YES/UNKNOWN`. An unproved source or an exhausted path budget must publish no partial context. If one instruction also reloads a private slot, use its `also_stack` flag when interpreting its output evidence. For n32 `copy2`, check eight distance/alignment cases. A single loop load can supply two bytes in one case, so count distinct cases per load and check both destination bytes in the reference run. For the original PPC32 and RISC-V lookups, expect two native source-load addresses with 12 and four cases respectively.

With LLVM 22.1.6, LLD and the QEMU user emulators for PPC, RV32, RV64 and both n32 byte orders on PATH, run `python3 build.py musl-1.2.5.tar.gz --verify --output /tmp/indexed-lookup` from the fixture builder directory. Compare the 30 rebuilt ELF hashes to the checked-in fixtures. Each reference links the same native objects as its scan ELF and checks the returned pointer and every buffer byte for 256 indices at eight alignments. [Fixture builder](../../../unittests/safety/fixtures/elf-profiles/indexed/musl/build.py)

For timing comparisons, validate the complete JSON and exit status for each build before measuring, then check each timed launch against that build's approved result. Require identical reports on existing proofs. For newly covered calls, verify the native source origins and compare the unrestricted library inventory across builds. Report timing changes for the new proofs and the unchanged controls separately. A build that stopped during lifting did less work. Measure the default CLI in a new process with `NEVERD_THREADS=1`, using the same file hashes and alternating build order. Report wall and child CPU P95 with paired intervals. Record automatic thread selection separately. Time lifting and heap summaries on a loaded session. To isolate the indexed call proof, lift the ELF once and time all distance and alignment cases together. Compare the LP64D tail call with ILP32D, PPC32, both n32 byte orders and a musl `memrchr` control.

To reproduce a CLI profile with an SDK harness, enter through `runWithLargeStack`. A small host stack can move a serial pipeline phase to a new worker and charge its startup to the scan. For stack-slot costs, count address queries and distinct operand occurrences during the reaching-write analysis. A repeated operand can have the same frame offset while different writes reach two reads. Check a pair of reads separated by a store through a narrower view of the same register. When symbolic bank reads dominate, exercise a retained prefix followed by an unread gap and bytes first read by a sibling state, in both byte orders. [Symbolic state tests](../../../unittests/symbolic/SymExecTests.cpp)

The original call covers four distances at four alignments. Check the step budget just below and at the number of executed LowIR operations. Only the low two pointer bits are fixed for each alignment. A branch on a higher unknown bit must stay unresolved unless the symbolic proof determines its outcome. [Local call proof](../../../lib/safety/IndexedCallCopy.cpp)

## Interpret the result

Read `analyzers.audit.direct_read_initialization`. Each direct MedIR load or supported read-modify-write visited contributes to exactly one counter. `local_stack` means the local reaching-write check handled the read. Findings give its individual outcome. `outside_or_unresolved` leaves the bytes' prior state open. A nonzero `bounded_index_store` counts a load covered across its full runtime index range. The direct-read inventory counts operations in lifted functions. Catalog call effects have separate checks. An absent object means Audit did not enter this pass.

Apple records CVE-2026-113910 in Compression as a memory initialization issue. The article describes a read inside an output buffer while part of that buffer still held prior contents. [Author's account](https://willenborg.dev/blog/self-copy/) · [Apple security update](https://support.apple.com/en-asia/149227)

For a routine filling a caller's output buffer, identify who initialized the source bytes on every relevant path and which bytes reach the returned output. If the evidence ends at an incoming pointer or a runtime-dependent range, record that boundary alongside the aggregate verdict. A single observed constant store establishes only its covered load. An observed uninitialized read alone does not establish that bytes reach an external consumer.

## Verify a change

For PPC32 and MIPS n32, run the linked arithmetic control in both scan modes. Its integer branch selects either a call followed by a double addition or a double multiplication. Check the exit status, completed audit, direct stack reads and empty findings. With zero indexed reads, the indexed-output verdict stays `UNKNOWN`. Lift the same ELF with `--no-opt` and verify both function definitions and the double call operand. Compare the rebuilt code against the original under all four rounding modes, checking result bits and FPSCR or FCSR on both branches. Include signed zero, subnormals, infinities and NaNs. [Arithmetic control](../../../unittests/safety/fixtures/elf-profiles/arithmetic.c)

On PPC32 check the scalar FPR operands of `fadd` and `fmul`, including the different encoded source fields. On n32 follow the full eight-byte entry FPR through its private spill to every original return in both byte orders. Exercise a wrong slot, a partial reload, a missing restore and a path that observes the saved bytes. Require `UNKNOWN` when that evidence fails. [Linked scan checks](../../../tools/neverd-worker/tests/memory_safety_elf_profiles_test.py)

For cold-start P95, report the three arithmetic ELFs separately when a baseline exits early. Verify the full report and exit code expected for each side before comparing those timings. Use identical musl ELF and report hashes to measure the cost on the previously covered inputs.

Run the direct-read cases in `NeverDSafetyTests` and the native scan adapter test. Compare the integrated CLI, worker and Python SDK reports for the same control. For a hot-path change, alternate baseline and candidate Release builds on the same input hashes. For musl `memrchr`, time a fresh CLI process and a scan of an already loaded SDK session separately. Record P95 wall time, child CPU time, repetitions and a paired interval. The no-input startup control and a timed library load help locate a cold-only difference.

When SDK loading dominates a macOS scan, group the signed library's `dyld_info -fixups` entries by source table. Bound each array by its compiled row count and stride. Unnamed pointers can follow its last row before the next symbol. A catalog for another target can contribute launch work even when the scanner never queries it. For a change to its storage, compare every decoded row in source order, including absent and empty strings, duplicate names and architecture-specific fields. Time the first C import and Objective-C selector queries on real arm64 and x86-64 Mach-O images alongside the full ELF scans. If the pointer count falls and full-scan P95 regresses against the paired controls, retain the original representation and record both measurements. [SDK load measurements](../../../tools/neverd-bench/sigprof/README.md#isolate-first-sdk-load-on-macos)

For a sub-millisecond cold-start difference, freeze the original two Release runtimes and add a byte-identical copy of one as a noise control. Keep each CLI beside its SDK. On macOS, check the loaded path with `DYLD_PRINT_LIBRARIES=1` in a separate invocation. Time ordinary launches with `NEVERD_THREADS=1`, record the file-cache policy and verify every report and exit status. In independent windows, rotate the versions through the same directory slots and balance all launch orders within each window. Compare the CPU and wall P95 differences with paired block-bootstrap intervals and the identical-copy differences. A change of sign across windows with intervals spanning zero leaves the regression unconfirmed. If an older build needs `DYLD_LIBRARY_PATH`, record it and include a clean-environment control in the original build layout. [Relocated scan test](../../../tools/neverd/tests/macos_relocated_scan.py)

When one n32 lookup stands out in a mixed run, repeat the original builds with the same launcher on that ELF alone and in the original image mix. Record host load for each window. If an identical-copy difference is as large as the reported change, give each build two copies on distinct inodes and rotate the four CLI/SDK pairs through the same paths. For the slowest wall-clock launches, compare child CPU and elapsed time minus child CPU with the other build in the same round. That remainder includes launcher overhead and time waiting to run. Time the first SDK load and the scan in a loaded session separately to locate a repeatable change. [macOS launch timing](../../../tools/neverd-bench/sigprof/README.md#locate-a-warm-macos-launch-tail)

If the original installations and rotated copies give different CPU results, run both original installations and both byte-identical copies on the same ELF in each round. Estimate the version difference within each layout and the interval for the difference between those estimates. To separate CLI and SDK costs, first check that each pairing loads and returns the expected full report and exit code. If the new CLI requires a symbol missing from the old SDK, the old CLI with the new SDK can serve as the common comparison when it passes those checks.

Release CLIs built in different macOS worktrees can have different hashes because CMake embeds the build directory in `LC_RPATH`. Check the paths with `otool -l`. To verify the cause, relink each CLI with the other build's search path and compare both SHA-256 hashes to the original executables. If both hashes match their swapped counterparts, use the same CLI with each SDK to measure the version difference. Keep the original release-pair timings alongside this control.

When a macOS SDK load retires more instructions, sample CPU and instruction counts at the add-image callback for the SDK's UUID. dyld delivers this callback after binding and before the SDK's initializers run. Repeat with the allocator used by the CLI. For a linker change, compare the exports and ordered initializer names, then time the stock CLI on the same ELF and the full corpus.

For a mixed corpus, run each linked image the same number of times per build. Report the P95 across all timed scans, the musl ILP32D P95 and both original n32 lookup P95s. Report the median of the per-image P95 changes separately. Keep `--version` outside the corpus as a startup control. Record whether other work occupied the host when interpreting wall time. [macOS launch measurements](../../../tools/neverd-bench/sigprof/README.md)

When a real scan spends time screening internal callees for returns, count range decodes per callee. Replay the observed call order with a fresh proof index and compare every answer. Check the full CLI P95 on the same inputs, including a leaf with no internal calls.

For PowerPC and RISC-V call discovery, compare decode success, instruction length, address and bytes with disassembly text and operand detail enabled and disabled. Include truncated prefixes, both PowerPC byte orders and compressed RISC-V. Check the native call targets and the full scan report on the linked programs. [ELF integer target tests](../../../unittests/lift/ELFIntegerTargetTests.cpp)

For heap lifetime summaries, count evaluations by function entry. Use an entry with no internal callers that both drops an allocation and passes another to a release wrapper through a second function. Check the reported allocation address in caller-first and callee-first order. For an indirect or unresolved call, verify that the original uncertainty survives. [Allocation lifetime tests](../../../unittests/safety/AllocLifetimeTests.cpp)

If profiling points to MedIR return inference, count which functions actually query the floating-point forwarding, branch-operand and body-read indexes. A musl copy can populate all three without querying any of them. When deferring that work, compare the inferred type, signedness, defined byte count and x87 return flag on the same IR. Exercise the declared float call through cyclic PHIs. In the loop control with a branch-tested integer counter, expect a float result when only the return reads the sum and an integer result when the body also stores it. [Return inference controls](../../../unittests/lift/core/MedCallingConvTests.cpp)

When constant propagation appears in a cross-target scan profile, count definitions, literal inputs and operand replacements in each invocation. Replay the same pre-pass function from the real scan and compare every operation input and PHI argument, including width, SSA version and address provenance. Include a literal supplied by a PHI, a constant carried through a width change, an unseeded cycle and a run that exhausts its work budget. [MedIR constant propagation controls](../../../unittests/lift/core/MedConstantPropagationTests.cpp)

The report contract, proof implementation and machine-code controls are maintained here. [Scan report](../../../docs/memory-safety-scan.md) · [Static audit](../../../lib/safety/AllocLifetime.cpp) · [Indexed byte proof](../../../lib/safety/IndexedReadOutput.cpp) · [MedIR tests](../../../unittests/safety/AllocLifetimeTests.cpp) · [Native adapter tests](../../../tools/neverd-worker/tests/memory_safety_scan_test.py)
