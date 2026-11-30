---
name: neverd-initialization-coverage
description: Verify byte initialization and output evidence in NeverD scans of owned native programs. Use for runtime-indexed or backwards reads, partial writes, local stack loads, returned bytes and interpreting indexed_read_output or UNKNOWN.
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

## Check a local n32 call chain

Run `neverd scan` on the big- and little-endian `*-lookup.elf` fixtures. In `indexed_read_output.call_sites`, match `function_va`, `call_va` and `callee_va` to the compiled wrapper. Inspect the partial stores before the call, the one-byte size set in the delay slot, and the actual local `memmove` and `memcpy` bodies. The proof covers every allowed distance and alignment on normal return. A missing body, unresolved branch or exhausted budget leaves the call unresolved.

| Fixture suffix | Written before read | Reaches output |
| --- | --- | --- |
| `lookup` | YES | YES |
| `lookup-caller`, whose input the harness initializes | UNKNOWN | UNKNOWN |
| `lookup-return-base`, which returns a different address | YES | UNKNOWN |
| `lookup-constant`, whose local `memcpy` writes a constant | UNKNOWN | UNKNOWN |

Inspect `call_sites[].read_context` for the load inside each callee. On the pinned musl 1.2.5 fixtures, expect 16 cases in both byte orders. The source is one to four bytes behind the destination. A one-byte copy makes these ranges disjoint, so `memmove` delegates to `memcpy`. In `memcpy`, an unaligned source takes the byte load at `0x20178` and the store at `0x2017C` in 12 cases. A word-aligned source takes `0x205EC` and `0x205F0` in four cases. Both stores reach the returned buffer. The other 52 load sites in `memcpy` and six data loads in `memmove` are unreached for this call. Two additional `memmove` loads restore private stack slots. Match the function VA, read VA and op sequence when inspecting a site. A different caller can select different paths. The unrestricted inventory still has 60 unknown reads and the call contributes one `YES/YES`, so the image verdict is `UNKNOWN` with exit 1.

To see which machine load supplies the byte at a particular call, select the call, then read its per-function evidence from the saved scan report.

```sh
jq '.analyzers.audit.indexed_read_output.call_sites[] | select(.call_va == "0x20820") | .read_context' report.json
```

Check that `lookup-return-base` retains the same source sites with `YES/UNKNOWN`. An unproved source or an exhausted path budget must publish no partial context. If one instruction also reloads a private slot, use its `also_stack` flag when interpreting its output evidence. With LLVM 22.1.6, LLD and both n32 QEMU user emulators on PATH, run `python3 build.py musl-1.2.5.tar.gz --verify --output /tmp/n32-lookup` from the fixture builder directory. Compare the eight rebuilt ELF hashes to the checked-in fixtures. Each reference executable links the same object as its scan ELF and checks the returned pointer and all buffer bytes for 256 indices at eight alignments. [Fixture builder](../../../unittests/safety/fixtures/elf-profiles/indexed/musl/build.py)

For timing comparisons, require both builds to finish the same proof. Check the complete JSON and exit status for every launch. When adding context evidence, validate each new origin and compare all pre-existing fields across builds on all four cases in each byte order. A build that stopped during lifting did less work. Measure the default CLI in a new process with `NEVERD_THREADS=1`, using the same file hashes and alternating build order. Report wall and child CPU P95 with paired intervals. Record automatic thread selection separately. Use a loaded session to time lifting, heap summaries and the indexed call proof when attributing a change.

To reproduce a CLI profile with an SDK harness, enter through `runWithLargeStack`. A small host stack can move a serial pipeline phase to a new worker and charge its startup to the scan. For stack-slot costs, count address queries and distinct operand occurrences during the reaching-write analysis. A repeated operand can have the same frame offset while different writes reach two reads. Check a pair of reads separated by a store through a narrower view of the same register.

The original call covers four distances at four alignments. Check the step budget just below and at the number of executed LowIR operations. Only the low two pointer bits are fixed for each alignment. A branch on a higher unknown bit must stay unresolved unless the symbolic proof determines its outcome. [Local call proof](../../../lib/safety/IndexedCallCopy.cpp)

## Interpret the result

Read `analyzers.audit.direct_read_initialization`. Each direct MedIR load or supported read-modify-write visited contributes to exactly one counter. `local_stack` means the local reaching-write check handled the read. Findings give its individual outcome. `outside_or_unresolved` leaves the bytes' prior state open. A nonzero `bounded_index_store` counts a load covered across its full runtime index range. The direct-read inventory counts operations in lifted functions. Catalog call effects have separate checks. An absent object means Audit did not enter this pass.

Apple records CVE-2026-113910 in Compression as a memory initialization issue. The article describes a read inside an output buffer while part of that buffer still held prior contents. [Author's account](https://willenborg.dev/blog/self-copy/) · [Apple security update](https://support.apple.com/en-asia/149227)

For a routine filling a caller's output buffer, identify who initialized the source bytes on every relevant path and which bytes reach the returned output. If the evidence ends at an incoming pointer or a runtime-dependent range, record that boundary alongside the aggregate verdict. A single observed constant store establishes only its covered load. An observed uninitialized read alone does not establish that bytes reach an external consumer.

## Verify a change

Run the direct-read cases in `NeverDSafetyTests` and the native scan adapter test. Compare the integrated CLI, worker and Python SDK reports for the same control. For a hot-path change, alternate baseline and candidate Release builds on the same input hashes. For musl `memrchr`, time a fresh CLI process and a scan of an already loaded SDK session separately. Record P95 wall time, child CPU time, repetitions and a paired interval. The no-input startup control and a timed library load help locate a cold-only difference.

The report contract, proof implementation and machine-code controls are maintained here. [Scan report](../../../docs/memory-safety-scan.md) · [Static audit](../../../lib/safety/AllocLifetime.cpp) · [Indexed byte proof](../../../lib/safety/IndexedReadOutput.cpp) · [MedIR tests](../../../unittests/safety/AllocLifetimeTests.cpp) · [Native adapter tests](../../../tools/neverd-worker/tests/memory_safety_scan_test.py)
