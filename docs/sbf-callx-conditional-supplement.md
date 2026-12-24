# SBF CALLX: conditional evidence for the last 36 snapshot keys

The [frozen ledger](sbf-callx-snapshot.md) credits 7,538 sites. This
[supplement](sbf-callx-conditional-supplement.json) covers the other 36
in 19 programs: **13 conditional targets and 23 conditional exclusions**.
Together these account for 7,574 distinct image-hash/slot pairs across 72 SOs.
This is an inventory of evidence, **not** a 100% target-resolution rate.

A target identifies one guest entry under the stated conditions. It need
not be the only target under other conditions. An exclusion has a null
target and depends on the model used to rule out the call. Neither a
feasible-looking suffix nor a missing trace proves entry reachability.
None of the 36 sites has a new execution witness.

| Query or offline analysis | Targets | Exclusions | Cumulative sites |
| --- | ---: | ---: | ---: |
| Frozen historical evidence | — | — | 7,538 |
| Release worker: relocated closure | 0 | 10 | 7,548 |
| Release worker: selected call routes | 4 | 0 | 7,552 |
| Offline reserve invariant | 0 | 3 | 7,555 |
| Experimental Orca interpretation | 6 | 4 | 7,565 |
| Offline C++ checks over MedIR | 3 | 6 | 7,574 |

At the time of this supplement only the first two additions used the public
worker alone. The other 22 required separate checks and additional premises.
The conditions are local to each result; the table does not assume they
hold simultaneously or promote any result to a default call edge.

The subsequent [native qualification query](sbf-callx-qualification.md)
recovers the same targets and exclusions for these 36 keys, including the
22 above, without consulting the supplement. It uses its own native
derivations. The reports and assumptions below describe the original run.

## Release worker

The [relocated closure](sbf-corpus.md#guarded-calls-in-the-relocated-closure)
requires verbatim image code addresses and access to vtable entries through
addresses inside their tables. The native guard check raised its exclusion
count from 383 to 420. Of those 37 additions, 27 already had other evidence.
Only the 10 previously bound-only sites appear here, including Orca
Whirlpool slot 1303. No pending guard counts as an exclusion.

`callx-route` resolves Jupiter Perps 26279 and 26380 to 15785, Pump Swap
127278 to 138702, and Meteora DAMM v1 12077 to 3735. The latter also needs
frame discipline. These are selected guest-call paths, not loader-rooted
execution traces. No callback address or register origin was supplied.
Passing over the producer instead loses the target or prevents an earlier
call edge from being proved.

The paired Release run for [#3166](https://github.com/NeverSight/NeverD/pull/3166)
used the same 72 SOs, two jobs, 60 seconds per request, 8 GiB RSS, 512 MiB
output and 8 MiB scratch flow. Of 432 requests, 431 passed. The conditional
`lifinity-v1` context query timed out at 60.063 seconds and was not filled in.
Only the 25 relocated-closure reports per mode changed. Context coverage
remained **1,491/7,574 default** and **1,416/7,445 conditional** on the 71
completed images (1,416/7,574 overall; default 1,460/7,445 on that subset).
The separate entry closure excludes 70 sites; MedIR excludes eight. These
counts overlap and must not be added.

## Offline assumptions

- **Reserve.** Byreal, PancakeSwap and Stabble CLMM require the validated
  indirect-edge bounds, independent frames and no aliases between private
  table state and writes through keys, buffers or helpers. Growth remaining
  plus item count stays at least capacity. The checked reserve path requires
  a post-insertion count above capacity, incompatible with in-place rehash.
- **Orca Whirlpool.** In addition to typed dispatch, 13 earlier paired-object
  loads require aligned Rust vtables with a contiguous run of at least five
  methods covering the queried method. None is a credited site. The
  experimental analysis had no unresolved calls, retained the previous
  decisions, and agreed with 256 traces (864,566 rows). It did not settle
  1303; the independent release proof did.
- **OpenBook v2.** The experimental whole-program run failed validation:
  two unresolved calls, 31 missing depth records and seven value discrepancies.
  It contributes nothing. A separate check starts at 107069 and 107319,
  follows the slice producers and formatter, and requires the borrowed
  parts and live private frame cells to survive intervening effects. The
  only tags derived at 108809 are 0 and 2; reaching 108914 needs 1.
- **MetaDAO Futarchy.** Slots 139242 and 139809 require disjoint vector
  headers and payloads across growth, copy and cleanup. For 152809 the
  checker tracks the tag of a fresh heap object and also requires an
  independently validated indirect-edge bound excluding entry at 152789.
  The relocated closure alone admits that entry.
- **Omnipair and Tessera.** The reader checks follow the allocation and
  error constructors, including inline bump allocations. They require
  fresh heap objects and valid byte-vector capacities below the sign bit.
  A capacity must not be mistaken for the tagged error variant.
- **Other routes.** For Meteora DAMM v1 19661 and Moonit 46342 the selected
  paths require a private spill at frame offset −520 and −512 respectively.
  This is stronger than the public frame-discipline option. Heaven 139288
  requires the borrowed error and its method table to survive formatting.
  These three results do not exclude alternative routes.

The last nine C++ cases ran twice with identical decisions. Removing
the relevant memory, type or allocation facts admitted the excluded site
or lost the route target in every negative control. The seven images'
793 traces (4,104,110 rows) were cross-checked where applicable. Some
branches were never observed; agreement does not establish the assumptions.

## Checking the counts

Start with the [snapshot verification](sbf-callx-snapshot.md#verify-the-accounting).
The JSON rows must exactly match the frozen ledger's
`relocated_closure_target_bound` keys, not just its count. Each row names
the image SHA-256, CALLX slot, source, disposition and target slot if any.
The receipt digest identifies the corresponding worker output, reserve
ledger, Orca validation or shared offline check report. Several rows can
share a receipt. The private inputs, traces and experimental workers are
not part of this supplement. Checking the counts does not rerun those
proofs or supersede the snapshot's historical validation caveats.
