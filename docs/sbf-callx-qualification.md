# Native conditional CALLX qualification

The opt-in `callx-qualification` query produces **one decision per raw CALLX**
from a loaded SBF image. In the 72-image DEX corpus it accounts for **7,574
of 7,574 sites: 6,684 conditional targets, 890 conditional exclusions, 0
unresolved**. This is not a count of unique targets, executed calls or
unconditional CFG edges. In particular, a method used by one receiver need
not be the method used by a different receiver at the same instruction.

## Run it

Use the [Release corpus build and verified cache](sbf-corpus.md#build-and-run).
Start with a new output directory. For example, with the original budgets:

```sh
python3 scripts/build.py build-sbf-qualification --target neverd-sbf-corpus \
  NeverDSBFAnalyzerTests --parallel 4
ctest --test-dir build-sbf-qualification -C Release \
  -R '^SBFCallXQualification\.' --output-on-failure

python3 scripts/run_sbf_corpus.py \
  --worker build-sbf-qualification/bin/neverd-sbf-corpus \
  --cache /path/to/sbf-assets --output /path/to/new-results \
  --kinds callx-qualification --jobs 2 --timeout 60 \
  --memory-bytes 8589934592 --scratch-flow-bytes 8388608 --retain-sources
```

The runner checks image identity, applies the normal loader and cluster
profile, and sums the C++ worker's counters. The per-request output cap is
512 MiB. Read `summary.callx_qualification` in `report.json`. Check
`measured_queries` as well as the site counts: a failed or missing request
is **not** a successful image with zero unresolved sites. The 72 include
`scorch`, with no CALLX. Each measured image has
`output.callx-qualification.json` when sources are retained.

For a single image, use its loader and cluster profile. For example:

```sh
build-sbf-qualification/bin/neverd-sbf-corpus program.so \
  --kind=callx-qualification --loader=loader-v3 --cluster=mainnet-beta \
  --max-input-bytes=67108864 --max-output-bytes=536870912 \
  --scratch-flow-bytes=8388608 --output=qualification.json
```

The C++ entry point is
[`qualifyCallX`](../include/neverd/sbf/analysis/SBFCallXQualification.h)
on an `SBFProgram` analyzed through MedIR. It requires a closed relocated
address inventory and reports an error for an unsupported version or
missing MedIR. It takes **no** path, trace, register snapshot, supplied
target set or prior report. The ordinary `callx-contexts`, entry closure,
relocated closure and selected-path interfaces keep their own contracts.
The new query does not patch the program or remove dynamic fallback.

## Read a decision

Join image SHA-256 from the corpus result with `slot` (instruction index,
not byte offset). The schema-1 `sites` array is in instruction order.
The counts form a partition, not overlapping coverage metrics:

- A row with `target_slot` identifies a guest entry for the stated route or
  binding. Zero is a valid slot. It does not claim that the route starts at
  the loader entry or is realizable for any particular transaction.
- A row without a target and with a completed exclusion proof rules out
  the call under that model. A list of possible methods is not a proof.
- `proof: "unresolved"` means neither decision was obtained. Never interpret
  a missing target alone as an exclusion.

For a separate, read-only comparison with trusted entry observations, see
[Compare recorded entries with conditional targets](sbf-corpus.md#compare-recorded-entries-with-conditional-targets).
Visiting the selected destination elsewhere in a trace does not confirm
the edge at this site.

`witness` is the whole instruction sequence for `selected_route`; for
other rules it lists proof locations such as constructors, adapters, guards
and call sites, **not** a sequence to execute. `input_calls` records
incoming calls or helper expansion. `allocations`, `capacity_loads` and
`private_effects` locate the allocation commits, header facts and effects
across which facts were retained. Empty lists may be omitted. The shared
`borrowed_methods` list records materializations narrowed to an adapter's
specific method. The report is an analysis result, not a standalone proof
checker.

### What the C++ analyses check

| Proof | Count | Evidence and scope |
| --- | ---: | --- |
| `selected_route` | 2,945 | Search backwards for producers, then replay from unknown inputs with the frame pointer. Verify branches with known outcomes, exact guest entries and matched returns. A passed-over call must return normally. |
| `formatter_binding` | 3,514 | Select a constructed argument and installed writer, follow actual data/table loads, moves, spills, constructors and method offsets. The binding itself is a premise. |
| `formatting_receiver` | 174 | Bind a materialized receiver to a writer layout established by two paired method uses. No incoming edge to the method is inferred. |
| `payload_binding` | 51 | Recheck a producer's drop route, borrow the pre-drop table, then require the matching representation, tag test, data argument and method load in a decoder. |
| `relocated_closure`, `entry_closure` | 420, 32 | Use the existing closed inventories, in that order. Open entry transfers do not authorize entry exclusions. |
| `borrowed_dispatch`, `projected_dispatch` | 84, 69 | Recompute reachable entries with checked adapter uses or method-field demand. Keep independent and packed address sources. |
| `reserve_guard`, `capacity_guard` | 3, 1 | Check every incoming reserve inequality, or verify the resize destination and refute the sentinel on normal returns before closing the error arm. |
| `result_guard`, `scalar_guard` | 106, 2 | Check normal result stores or returned values and contradict the consumer's guard. |
| `local_guard`, `field_guard`, `parts_guard` | 56, 68, 8 | Cover all incoming paths to a guarded call with local, private-field or borrowed-argument facts. |
| `vector_guard`, `box_guard`, `tagged_guard`, `null_drop_guard` | 8, 15, 7, 11 | Check private headers, allocation and variant paths, or a zero drop word on all paths into a drop test. |

[Route search](../lib/sbf/analysis/SBFCallXRouteSearch.cpp) may try another
arm, a nonempty initializer or a prefix found for a sibling call. It never
imports the previous machine. [Path replay](../lib/sbf/analysis/SBFCallXPath.cpp)
checks the complete candidate again, including any earlier indirect call
entered along the way. The private
[transfer](../lib/sbf/analysis/SBFCallXRouteFacts.cpp) is enabled only for
qualification. A branch that skips the initial producer is included when
it is the producer's only incoming edge and the producer is not itself
an entry. If two guards contradict each other, search may revisit an
earlier choice. It must replay the replacement from the beginning.

A constructor may reload an input field already checked via a helper's
out parameter. When a unique caller prefix includes that guard, search can
include a short return path through the helper. Replay compares the input
base, byte displacement and load width. An unchanged private spill can
carry the check to the caller and a widened copy to the constructor. A mask
preserves this identity only if it keeps every bit of the original field.
This checks the chosen return, not all possible returns from the helper.

Two constructors can share a continuation that checks a saved caller
argument. A short route starting at one constructor can miss the guard
that selected it. For a tagged result, search can replay a longer route
from the caller's function entry and check that the continuation reads
the same private stack word. Matching immediates alone are not enough.
If a skipped guest call hides the value, search can open its direct calls
and check the returns. A branch contradicted by replay inside an opened
call can be retried on its other edge. Unknown calls, possible overwrites
or a path that cannot return do not justify this preference. The reported
target must also follow from ordinary route replay, without the separate
saved-word check. A later invocation of the same bump allocator can try
the initialized-cursor arm after an earlier successful commit. This is a
search preference, not an assumed heap value: both replays must accept
the revised path and the sequence of allocation commits must be unchanged.
Neither preference proves the target for every invocation.

To pass over a call to a known indirect method, that method must have a
control-flow path to an EXIT in the same invocation. This is necessary,
not sufficient, for a normal return. A diverging method can still be the
**final** target. When ranking checked candidates for a caller with a
continuation to EXIT, search prefers a method with an exit path before
comparing route lengths. The report selects one witness, not every target.
Unknown comparisons and opaque returns remain conditions on the witness.

The route search avoids calls already ruled out by the guard checks,
including on return paths through helpers. If a later proof rules out
an intermediate call, the conflicting route is withdrawn, not counted as
an exclusion. In the 72 images, none of the 2,945 selected routes crosses
an excluded CALLX. This consistency check does not establish that every
route is executable from the loader entry.

Conversely, a [guarded slice](../lib/sbf/analysis/SBFCallXSlice.cpp)
cannot ignore incoming paths just because a search limit is reached.
Unfinished predecessors contribute unknown inputs at a cut, or the proof
is abandoned. An incomplete attempt never supplies a negative decision.
`incomplete_slices` counts abandoned attempts, not sites: a later complete
proof may succeed. `instruction_visits` and `visit_budget_exhausted`
describe the bounded qualification search, not decoding time or the work
of the two existing closures. Search and evidence limits live in
[`SBFAnalysisLimits.def`](../include/neverd/sbf/analysis/SBFAnalysisLimits.def).
An oversized report fails rather than returning truncated evidence.

### Conditions

`enabled_premises` lists what the query may use, not a claim that every
result needs every premise. A C++ caller can disable individual additional
premises in `CallXQualificationOptions`. A different proof may still work.
In addition to the [relocated-address contract](sbf.md#conditional-callx-caller-evidence):

- `borrowed_formatting` limits the non-returning formatting use to its
  argument adapters. Positive bindings select the stated argument, receiver
  and writer together. `formatting_receivers` additionally permits binding
  an installed trait implementation to that writer layout.
- `projected_methods` requires method addresses confined to rows to be
  dispatched via the corresponding same-activation base and field. A new
  independently named row starts a separate object. When tracing a
  method through a frame spill, a possible overwrite via another register
  keeps all method offsets in play.
- `private_frames` requires the identified private spills, references
  and header facts to survive opaque effects. This is stronger than
  ordinary route frame discipline. For a checked input, the private
  cells of the route's first automatic frame must be disjoint from the
  input field. A known overlapping store invalidates the spill. Passing
  over a call or writing outside that frame ends input tracking. Ordinary
  `callx-route` replay does not use this premise.
- `fresh_allocations` treats successful bump commits as fresh aligned
  objects. `borrowed_payloads` permits borrowing a pre-drop payload in a
  decoder of the same representation. Neither supplies a method address.
- `valid_table_headers` requires an insert-only table with growth remaining
  plus item count at least capacity. `valid_byte_vectors` requires capacity
  below the sign bit, distinct from the error sentinel.

## Corpus cross-check

This is a new measurement, not the [7,538-site snapshot](sbf-callx-snapshot.md)
plus a list of exceptions. Only **after** running the worker were the raw
image/slot keys compared with the frozen inventory. All 36 keys in the
[conditional supplement](sbf-callx-conditional-supplement.md) matched their
previous target or exclusion. The 22 formerly requiring offline work
break down as follows:

| Group | Targets | Exclusions |
| --- | ---: | ---: |
| Reserve invariants | 0 | 3 |
| Orca Whirlpool | 6 | 4 |
| Other private routes, vector, box and parts guards | 3 | 6 |

### Earlier cross-check (validator-prefix repair)

Independent saved register traces were used only for a post-run check.
Across 5,893 traces (37,691,431 rows), 74,891 CALLX observations covered
2,301 distinct sites. None was excluded. All 379 events with an identical
complete selected instruction sequence agreed on the target. Allowing
a passed-over call to stand for an observed callee execution with a
matching return gave 2,912 matches at 1,043 sites (including the 379),
again with no target mismatch. Counting only the final edge, the selected
target occurred at 2,175 observed sites in this **fixed** trace set; at
the other 126 it did not.

In that revision, 126 of the original 129 gaps retained their targets. Two targets changed
in the same Moonit caller: slot 20054 selected 9173 instead
of 8923, and 20064 selected 9276 instead of 8940. The old routes required
incompatible unsigned cursor guards. In addition, the second assumed a
normal return through a method without an exit path. An entry replay
observed both revised calls in order, including the intervening return.

The third change was Meteora DBC slot 82135, from 76861 to 74820.
The old suffix alone could select mode 2. The preceding validator returns
a copy of the mode byte to the caller, which rejects that mode before
the constructor reloads it. Offline entry executions with modes 0 and 1
both observed 74820 before a later guest error; mode 2 stopped earlier.
The entry executions took a different allocation branch than the selected
route. Separate local executions reproduced the whole selected route.

Additional offline checks distinguish an execution from the loader entry
from a replay that starts inside the guest. In particular, a formatter
constructor and a separately invoked writer can exercise a binding without
showing that an entry path connects them. A matching target through a
different arm corroborates the edge, not the selected sequence. Neither
these checks nor absence from the fixed trace set changes the premises
of a qualification result.

### Rechecking the original 129 observations

On the pinned 72 images, the worker made 6,684 conditional target decisions
and 890 conditional exclusions. The original gap set comprised 129 sites
where the previously selected target had not appeared in the fixed traces:
104 kept the same evidence and target, 15 kept the target with revised
evidence, and 10 changed target. Saved inputs were used **after** qualification.

For these 129 decisions, loader-entry executions corroborated
54 selected edges (31 with a successful execution; 23 before a later guest
error). For the other 75, uninterrupted local execution supported the
selected edge, but no loader-entry trace showed that edge. This does not
mean the call site itself was never reached. For the 63 selected routes,
60 complete sequences matched recorded execution after folding only guest
calls with observed, matched returns.
For the other 3, the target appeared on a different route. Formatter binding
locations are not an instruction sequence and are not included in these counts.
