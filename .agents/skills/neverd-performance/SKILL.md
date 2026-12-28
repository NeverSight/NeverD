---
name: neverd-performance
description: >
  Keep NeverD fast without changing what it computes. Use when writing or
  reviewing code on a hot path (loaders, decode/lift, Low/Med/High IR passes,
  signature matching, symbolic/MBA proofs, emulation, worker/GUI latency),
  choosing a container or index, adding a parallel loop, SIMD, cache, arena or
  threshold, evaluating a performance library, optimizing a request toward a
  stated bar or against another tool, or claiming or reviewing a speedup or
  regression. Use when the user runs /neverd-performance.
---

# NeverD performance

NeverD is semantics-first and must also be fast. A fast path computes exactly
what the portable path computes, and every speed claim is measured.

Basis: `origin/dev` 159588db82 for the inventory and 92b7f8dab1 for the
profiles (2026-10-27); the method is from the work up to 2026-11-12. `dev`
moves quickly; re-check a path before relying on a line number.

- How to take a goal to a landed change: [references/methodology.md](references/methodology.md)
- What exists today: [references/current-state.md](references/current-state.md)
- What to do next, and what was rejected: [references/remaining-work.md](references/remaining-work.md)

This skill routes; these documents own the rules:

| Topic | Owner |
| --- | --- |
| Acceleration libraries, allocator, build options | `CONTRIBUTING.md` § Process allocator, § Performance libraries |
| Thresholds, budgets, block sizes, cache retention | `CONTRIBUTING.md` § Limits, defaults and configuration ownership |
| Where measurements live | `CONTRIBUTING.md` § Documentation and local artifacts |
| Acceleration and allocator validation | `docs/testing.md` § Acceleration libraries, § Allocator validation |
| No just-in-case machinery | `docs/development-principles.md` § Speculative defenses |
| Library evaluation example | `docs/bbtree-evaluation.md` |
| Decoder comparison with Zydis, XED and iced | `tools/neverd-bench/decoder-comparison/README.md` |

## Method

Read [references/methodology.md](references/methodology.md) before optimizing
a request. It gives the case behind each line.

1. **Fix the bar**: the request, the input, the statistic and the opponent.
   Report every statistic, not only the one that improved.
2. **Trust the instrument first**: calibrated windows, balanced order with a
   control group, at least six alternating pairs inside one run, and the
   library you mean to measure.
3. **Rank by what the request waits for**: by phase and by population, CPU and
   serial wall, first use apart from steady state.
4. **Look for growth before constants**: work repeated per item, the cost per
   item as the input scales, caches that are reset.
5. **Price the lever**: measure its ceiling, experiment with a private library
   in minutes, and record the levers that failed.
6. **Prove exactness**: identity over a corpus in both orders, a disable switch
   for every memo, planted defects the tests must catch.
7. **Compare with another tool on equal work**, and report where NeverD loses.
8. **On latency paths** measure the real client and count the serial round
   trips of one user action.
9. **Land one cause per commit**. After a rebase, read the other side's diff of
   every file both sides changed, clean merge or not.
10. **Before changing the Capstone fork**, measure it against iced with
    `tools/neverd-bench/decoder-comparison`; the method's section 10 quotes
    what the user asked on 2026-11-12 and to whom.

When refactoring a lifter hot path, use a `.def` where instruction families
share a semantic decision. Keep a working architecture-specific shortcut when
the proposed rewrite only unifies file layout and its measured benefit falls
within run-to-run variation. Test the existing decoder contract with real
instruction bytes. [AArch64 access-width example](references/methodology.md#refactoring-a-lifter-hot-path)
[RISC-V and PowerPC definition-file comparison](references/methodology.md#comparing-definition-file-layouts)

When a code-generation change moves work across a branch, compare the work
executed on each path before updating assembly expectations.
[MIPS16 multiply example](references/methodology.md#moving-work-across-a-branch)

## Rules for new code

1. **Complexity before constants.** Do not scan all functions, blocks, calls or
   instructions per query. Build an index once per phase, function or image,
   for example blocks by id (`e37aec14d1`). In loops over functions, calls or
   registers, do not rebuild a derived structure per call: build it once and
   key it on every input it depends on (`7d192005b5` keys on target and
   format). Before an expensive build or proof, rule out the functions it
   cannot change with a cheap precondition (`772f5b2283`, `71208d60e9`). For
   example, `buildHighSourceFlowGraph` builds a whole guarded graph each time a
   pass calls it. A predicate over an expression visits each node once:
   composition and semantic rewriting share subexpressions, and a tree walk
   repeats them (`condReadsMemory` walked tests with the assignments before
   them composed in, 2.5% of a Rust image's CPU, 2026-12-09).
2. **Skip unread work; reuse proven facts.** Defer reconstruction until a
   consumer asks (`41fe5c5f96`, `a23c299f2a`), stop a rewrite loop that makes no
   progress (`1d0ce93dc2`), and reuse validated results across selections
   (`592434ba3f`). Recompute when a mutation can invalidate them, for example
   symbol edits.
3. **Choose containers by operation.**

   | Access pattern | Use |
   | --- | --- |
   | Small sequence, worklist | `llvm::SmallVector` |
   | Exact-key lookup | `llvm::DenseMap` / `DenseSet`; reserve when the count is known (`739fc32a3c`) |
   | Unsigned 64-bit keys, built once, queried many times | sorted `std::vector<uint64_t>` plus `neverd::sorted::lowerBound64` / `contains64` |
   | Ordered mutation interleaved with ordered queries | `std::map` / `std::set` |
   | Spatial query over rectangles | the worker's BVH pattern in `tools/neverd-worker/GraphSnapshot.cpp` |

   Hashed and parallel results never decide output order. Sort, or merge by
   index, before emitting.
4. **Reuse the existing fast primitives** (table below) before writing a new
   one. A new primitive or library needs an evaluation like
   `docs/bbtree-evaluation.md` first: fit, alternatives, cost model,
   measurement scope and validation boundaries.
5. **SIMD goes through Highway** with `HWY_DYNAMIC_DISPATCH`. Raw intrinsics are
   only for operations Highway lacks (SHA extensions, for example), behind a
   host feature check with a portable fallback (`lib/support/SHA256.cpp`).
   - Keep short inputs on an inline scalar path.
   - Never read outside the input: no padding reads and no over-reads at EOF.
   - Add no software prefetch, retained state or locks without measured
     evidence.
   - Test every Highway target, `NEVERD_ENABLE_HIGHWAY=OFF`, unaligned input
     and input ending at an inaccessible page.
   - When the design depends on branch-free code, check the disassembly. Clang's
     `__builtin_unpredictable` must appear in the conditional expression itself.
6. **Parallelism uses `neverd::parallelForEach`** or `parallelForEachWeighted`.
   Use the weighted form, heaviest first, when element costs are skewed.
   - Each worker owns the slots it writes. Shared containers are sized before
     the batch and never resized inside it.
   - Keep small batches serial. Their thresholds belong in the owning limits
     (`limits::kMinParallelIRWorkItems`, `SignatureLimits.def`).
   - Do not call oneTBB or start raw `std::thread` workers. Respect
     `workerThreadCount()` and `NEVERD_THREADS`.
   - Nested batches are legal but drain on a fresh native stack, so avoid them
     on hot inner paths.
   - Do not add whole-image or whole-selection work on the caller's thread.
     Per-function work belongs inside the existing `parallelForEachWeighted`
     batches. Interprocedural work needs a stated parallel plan, or a stated
     reason it cannot have one. Half or more of a profiled run's wall time
     already passes with one or two busy threads
     (`references/remaining-work.md`).
7. **Allocation.** Reserve when sizes are known, avoid per-element heap
   allocation in hot loops, and use a phase-scoped arena when lifetimes match
   (`std::pmr::monotonic_buffer_resource` in
   `lib/ir/low/jumptable/JumpTableResolverSlice.cpp`). **One mimalloc per NeverD process.**
   On supported builds, use the process allocator helper for every executable,
   including independently configured tools, GUI launchers and child hosts.
   Dynamic libraries (including the SDK and native plugins) must use that same
   allocator, never a second embedded override. External SDK hosts own their
   allocator. Preserve the documented opt-outs and sanitizer exclusions.
   Check the final link or imports in both build layouts, not just CMake
   options. Verify ownership of allocations made inside a real shared library
   with `NeverDWorkerAllocator` and `NeverDAllocatorTests` before timing.
8. **I/O and serialization.**
   - Map inputs with `RequiresNullTerminator=false` (`caf7af4f5c`).
   - Stream large JSON instead of building a whole DOM (`d75ead04bc`).
   - Batch repeated lookups (`a89f54a3d3`).
   - Read typed rows from the validated simdjson tape (`a5f0527ba5`).
9. **Policy values live in the owning limits header**, including
   compiler-specific values. The `SortedSearch` block in
   `include/neverd/support/Limits.h` is the model: each value carries a comment
   giving its reason.
10. **Same output under every configuration**: any thread count, acceleration
    on or off, either allocator. A fast path that cannot decide falls back to
    the exact path. It never approximates or guesses.

## Which existing facility

| Need | Use | Where |
| --- | --- | --- |
| Lower bound or membership on sorted u64 keys | `neverd::sorted::lowerBound64`, `contains64` | `include/neverd/support/SortedSearch.h` |
| Arrays of plain items kept for a later phase | `neverd::packing::Packer`, `Unpacker`: a third of the memory at the price of a copy | `include/neverd/support/ItemPacking.h` |
| Length of an ASCII text run | `neverd::strings::detail::textASCIIPrefix` | `include/neverd/support/ByteScan.h` |
| Whole-buffer UTF-8 fast path | `neverd::knownValidUTF8`; `false` means "take the exact path", not "invalid" | `include/neverd/support/ByteScan.h` |
| Parallel independent items | `parallelForEach`, `parallelForEachWeighted` | `include/neverd/support/Parallel.h` |
| Transport or MCP JSON | `parseJson` | `tools/common/transport/Json.h` |
| Patch JSON rows | simdjson DOM tape reader | `lib/patch/PatchJSON.cpp` |
| Content hash for a cache key | `llvm::xxh3_64bits` | `lib/sigs/SignatureCache.cpp` |
| SHA-256 digest | `neverd::sha256` | `include/neverd/support/SHA256.h` |
| Input bytes | `llvm::MemoryBuffer::getFile(..., /*RequiresNullTerminator=*/false)` | `lib/loader/Loader.cpp` |

## Measuring

1. **Profile first.** Run a sampling profiler on a warm Release run and
   optimize what the profile shows. Where `perf` is unavailable, use
   `tools/neverd-bench/sigprof` (see its README); `NEVERD_NATIVE_PHASES=1`
   prints each pipeline stage's elapsed time.
   - Record the hotspot's CPU share **and** its serial wall share: the time,
     by phase, during which at most two threads were busy (`report.py` prints
     it).
   - A phase with a small CPU share that runs on one thread can still take a
     large part of the wall time on a many-core host.
   - For a macOS pre-main tail, time first and repeat SDK mappings separately.
     Compare direct loading with the sum of validation and loading. Check the
     full command's P95 before changing startup. [SDK load probe](../../../tools/neverd-bench/sigprof/README.md#isolate-first-sdk-load-on-macos)
   - For warm launches, classify host load independently of launch times and
     interleave A/B pairs with an identical-binary A/A control on its own two
     inodes. This keeps both primary SDKs equally exposed. Attribute time before,
     inside and after `main` on the same slow launches.
     For an entry read spike, check its matched launches and any A/A copies
     sampled in the same round and pair. Count nonzero reads in the other probes.
     If the tail precedes `main`, use `--entry-counters` to bound CPU time,
     runnable wait and the remaining interval on those launches. Check page-ins
     and bytes read alongside an independent SDK load probe. Segment mapping,
     signature validation and initializers occupy different parts of loading.
     [Warm launch measurement](../../../tools/neverd-bench/sigprof/README.md#locate-a-warm-macos-launch-tail)
   - For a pre-main read burst, record the PID and Mach time interval so file
     I/O events can be matched to the same launch. Use `--entry-files` to
     compare private SDK, executable and dependency pages against the mapped
     system cache. Identify shared-cache images by both install path and Mach-O
     UUID. Isolate one file at a time and verify its starting residency.
     In retained macOS logs, match kernel signature messages by the exact
     file path and service messages by the child PID in the message. Check
     the boot UUID. Unified-log ticks include sleep. Use the probe's
     `continuous_minus_absolute_ticks` bounds to place the entire event
     interval between the child's absolute birth and entry ticks.
     For naturally cold files, record device and inode before launch and defer
     hashes and signature checks until the paired launches finish. Check
     residency again on immediate repeats because pages can be reclaimed.
     Keep first library validation separate from a validated file with cold pages.
     For a section-level attribution, intersect newly resident pages with Mach-O
     file offsets. Account for machine code, exports, symbols and the embedded
     signature separately when comparing layouts.
     When grouping initializer code, compare the ordered initializer targets,
     local code symbols and exports in the linked binaries. Measure the full
     command with both warm and cold SDK pages.
2. **Same-base A/B.** Build baseline and candidate from the same `origin/dev`
   commit. Use Release, the same compiler, the same dependency snapshot
   (`neverd-dependency-inputs.json`), the same allocator and the same
   `NEVERD_THREADS`.
3. **Alternate A and B runs** over many repetitions, and fix CPU affinity where
   possible. Report user+sys CPU and wall time separately. On a shared host,
   CPU time is the primary signal for compute work; wall time is the signal for
   latency and scaling.
4. **Hash all non-timing output** from both binaries. Any difference blocks the
   change.
5. **Measure both levels.** Measure the primitive and the whole request. A
   primitive win that does not reach the request is not a claim.
6. **Cover the configurations** the change touches: default and constrained
   threads (`NEVERD_THREADS=1`), `NEVERD_ENABLE_{HIGHWAY,SIMDUTF,SIMDJSON,TBB}=OFF`,
   and `NEVERD_ENABLE_MIMALLOC=OFF`.
7. **Keep raw results local.** Put raw samples, traces and summaries in ignored
   build directories. In the PR, give the base commit, commands, input
   hashes, host and paired CPU deltas. Do not commit timing tables.

```bash
# Whole pipeline, bounded; repeat alternately for A and B.
/usr/bin/time -f '%U user %S sys %e wall %M KiB' \
  build-a/bin/neverd decompile IMAGE --max-func=250 -o build-a/out.c
sha256sum build-a/out.c build-b/out.c
```

Primitive benchmarks are opt-in (`EXCLUDE_FROM_ALL`) targets:
- `neverd-acceleration-bench`, and `neverd-sorted-search-bench` with modes
  `std`, `simd`, `std-contains`, `contains` and `owner`. Both are in
  `unittests/acceleration`.
- `neverd-signature-bench`, `neverd-med-bench`, `neverd-cpu-bench` and
  `neverd-solver-bench` in `tools/neverd-bench`.
- `neverd-viewport-bench` and `pseudocode_latency_bench.py` in
  `tools/neverd-gui/benchmarks`.

`tools/neverd-bench/decoder-comparison` is a standalone experiment outside the
product build: Capstone, Zydis, XED and iced through their public APIs, with
`measure.py` for paired timings and `decoder-snapshot` for field equality. Its
README owns the build and reporting rules.

Correctness owners are `NeverDAccelerationTests`, plus the owners listed in
`docs/testing.md` § Acceleration libraries.

After merging someone else's PR, re-check performance the same way: compare
`dev` with the merge reverted against `dev` with the merge, on the same base.
Push follow-up fixes when the merge regresses.

## Review checklist

- [ ] The bar names the request, input, statistic and opponent; statistics that did not improve are reported.
- [ ] The profile names the hotspot; the A/B uses the same base; output hashes match.
- [ ] The A/B alternates in balanced order inside one run, with a control group and at least six pairs.
- [ ] No per-query scan or per-call rebuild inside loops over functions, blocks or calls.
- [ ] No new whole-image or whole-selection work on the caller's thread; the serial wall share did not grow.
- [ ] The scalar/portable path remains and is tested with acceleration off; SIMD covers every Highway target and inaccessible tails.
- [ ] Every new threshold or budget lives in its owning limits definition, with a reason.
- [ ] Output is identical across thread counts; hashed and parallel results are ordered before emission.
- [ ] Each cache is keyed on all its inputs, invalidated on mutation, and has bounded retention in limits.
- [ ] Each memo was run disabled and in reverse order with identical output, and a planted defect in the fast path fails a test.
- [ ] No speculative caches, prefetches, retries or fallbacks.
- [ ] A new library or primitive has an evaluation document, a NeverSight fork if vendored, notices, and a `NEVERD_ENABLE_*` opt-out.
