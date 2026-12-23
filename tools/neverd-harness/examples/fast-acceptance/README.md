# Fast: type and machine checks before publication

This is a [Harness batch](../../README.md#batch-scripts) for the actual
[Fast text checker](../../../neverd-bench/fast_text_check.py). It builds **new
local test programs**, not customer binaries. The trusted project checks out
no files, never calls a model on its own and never installs a system tool.

## Run

Use a Release `neverd`, `neverd-harness` and `neverd-harness-python`, Clang
with the three listed targets, `ld.lld` and a Python 3.11+ environment with
`unicorn` and `pyelftools` (tested with 2.1.4 and 0.32). Select that Python
as `python3` on PATH for the Harness process too. Batch scripts run with
`-I -B`, so user-site packages alone are insufficient. Configure the desired
provider in Harness, not in the project or scripts. Allow at least three
agent slots for two simultaneous repairs and the foreground.

In Harness create a fresh **empty project**, configure its provider and
close the desktop. From the repository root set `P` to that project. The
generator preserves Harness metadata and refuses to overwrite other files.
You can also generate directly in a new directory for standalone tests;
the CLI needs an initialized Harness project.

```sh
P="$HOME/nd-fast-review"
python3 -I -B tools/neverd-harness/examples/fast-acceptance/prepare.py "$P" \
  --nd "$(command -v neverd)" --guest "$(command -v neverd-harness-python)" \
  --nonce 219
neverd-harness run --project "$P" --batch batch.json \
  --attempts 6 --expert-tokens 320000 --check-timeout-ms 150000
neverd-harness run --project "$P" --batch next.json \
  --attempts 6 --expert-tokens 320000 --check-timeout-ms 150000
neverd-harness run --project "$P" --batch post.json \
  --attempts 6 --expert-tokens 320000 --check-timeout-ms 150000
```

Alternatively review `batch.json`, `next.json` and `post.json` in that
order in `/batch`. Use only a project and dependencies you trust. The
generator prepares three separate cohorts: 36 initial programs, 18 new
programs from other families and 12 more with a counted inventory loop,
real register copies of a record pointer and compound call arguments.
Change `--nonce` to vary both the compiled constants and trial states.
The default source is the repository checker, not a deliberately broken
tool. A clean run should need **no** expert calls. To qualify a prior
release, pass `--seed /path/to/fast_text_check.py` at preparation. It must
match the reviewed base outside `word_copies` and `place_arguments`.
Preparation builds each item's `proposal_guide` from the approved function
signature, its source length limit and the helpers actually loaded into its
guest. For example, only `call-slots` has the two parsing helpers. Use
`read_candidate` to retrieve the guide and the exact previous proposal.
Review the task, guide, designated seed function and bounded diagnostics
before sharing them with a provider. Experts cannot edit the installed
toolchain, original source, project seed or approved checks.

## Run three batches without restarting

For one approval and three successive publications, add `--series` to
the preparation command in a new project. This creates `series.json`
**instead of** the three separate manifests. Review that file in `/batch`
or run:

```sh
neverd-harness run --project "$P" --batch series.json \
  --attempts 6 --expert-tokens 320000 --repair-reserve-tokens 180000 \
  --check-timeout-ms 150000
```

The families and nonce order are unchanged. The cumulative gates run on
36, 54 and 66 programs respectively. The two experts retain their own
histories and spending limits throughout. Each publication must pass on
freshly generated outputs for every input seen so far. In series mode the
checker also runs `--replay` before each publication: it recompiles the
same output at `-O1` instead of `-O2` and checks 32 more executions per
function, with different boundary inputs and initial memory. At the last
gate that is 8,640 original/rewrite pairs **per suite**. A failure in a
later batch leaves the preceding release active. See [series receipts and
rollback](../../README.md#continue-across-batches). This mode is separate
from `--combined`, `--records`, `--scalars` and `--kernels`.

## Require one publication for every family

For ongoing repairs after qualification, pass `--combined` to the preparation
command in a **new** project. It generates only `all.json`: a single 66-program
release with the same two named owners. Run it with `--batch all.json` or
select `all.json` in `/batch`. A regression in any family blocks the same
publication.
There are no unseen holdouts in this mode. The type and ABI probes run once
per group, rather than once in each of three batches. Seeds are assigned in
group order; keep the same mode and nonce to reproduce a given cohort.

## Check a real aggregate return

In another empty project use the unchanged
[record fixture](../../../../unittests/lift/x86_64/test_debug_records.c).
This mode does not remove instructions, corrupt a script, fabricate a
listing or inject a candidate. It uses the same runner, updater, publication
and rollback rules as the batches above.

```sh
P="$HOME/nd-fast-records"
python3 -I -B tools/neverd-harness/examples/fast-acceptance/prepare.py "$P" \
  --records --nd "$(command -v neverd)" --guest "$(command -v neverd-harness-python)"
neverd-harness run --project "$P" --batch records.json \
  --attempts 6 --expert-tokens 320000 --check-timeout-ms 150000
```

Six builds cover x86-64 and RV64IM at `-O0`, and AArch64 and RV64IM at
`-O1` and `-O2`. Each full listing must cover all four functions. The
selected `flags_walk` listing must also pass the argument check against
the other functions. The checker strictly compiles the full output and
tests three rewritten functions: `flags_walk`, `flags_sum` and `flags_mode`.
For the aggregate-return dependency `flags_make` only, both sides use
the original leaf instructions. The rebuilt side maps those bytes alone,
not the original loop or consumers. This tests the calling convention,
not reconstruction of the leaf's second result.

The checker compares the low 32 bits of the return, return PC, stack and
4 KiB data page. It also computes the expected answer from the input
independently. For count `x`, the walk must pass `(x+i, i)` to the
constructor for `i = 0, 1, 2` and return `6*x + 15`. A call and a heading
that both lost two arguments can agree with each other and compile but
still fail this check. A successful receipt has `types=6`, `listings=12`,
`functions=18`, `machine=576` execution pairs and `calls=576` checked
constructor visits. The `typed-copies` expert may fix direct word copies,
including typed frame addresses. The project cannot rebuild the native
producer or invent arguments. If the producer loses them, publication
must fail; fix and rebuild Fast, then prepare a fresh project.

## Check scalar results and memory

The scalar batch tests **eleven different functions** at one input optimization
level (`-O1`). It uses the in-tree
[dispatch fixture](../../../../unittests/lift/aarch64/test_jumptable_enhanced_a64.c),
SQLite from the [project database build](../../../../cmake/NeverDProjectDatabase.cmake)
and musl sources from a local Zig installation. No download or source patch
is performed. Use trusted local headers and libraries. The example was tested
with Clang 22, the pinned SQLite 3.54.1 amalgamation and the `libc` directory
of Zig 0.15.2 (containing `include/generic-musl` and `musl/src`).

```sh
P="$HOME/nd-fast-scalars"
SQLITE_C=build-release/_deps/neverd_project_sqlite-src/sqlite3.c
ZIG_LIBC="$(zig env | sed -n 's/.*\.lib_dir = "\([^"]*\)".*/\1/p')/libc"
python3 -I -B tools/neverd-harness/examples/fast-acceptance/prepare.py "$P" \
  --nd "$(command -v neverd)" --guest "$(command -v neverd-harness-python)" \
  --scalars "$SQLITE_C" "$ZIG_LIBC"
neverd-harness run --project "$P" --batch scalars.json \
  --attempts 6 --expert-tokens 320000 --check-timeout-ms 300000
```

Set `ZIG_LIBC` explicitly if your distribution uses another library layout.
The example checks the amalgamation's digest. It exposes internal SQLite
helpers for linking with `SQLITE_PRIVATE=`; it does not change their bodies.

| Original routines | Targets | Independent check |
| --- | --- | --- |
| `sqlite3MulInt64` | AArch64, RV64IM | Signed overflow and conditional write-back |
| `sqlite3GetVarint`, `sqlite3GetVarint32` | All three | Byte count and decoded integer, including the ninth byte and 32-bit saturation |
| `memccpy` | All three | Return pointer and copied prefix, including unaligned addresses |
| `ceil`, `rint`, `round`, `remquo` | x86-64, AArch64 | Binary64 result bits, including ties, subnormals, signed zero and, for `remquo`, the quotient store |
| `fdim`, `fmax` | x86-64 | Positive difference and maximum, including comparisons of both signed zeros |
| `jt_large_a64` | AArch64 | All 20 cases and the default, including returns that preserve the input |

Each ELF contains a single entry. Its complete and selected listings must
agree. Each side starts from reset state; the rebuilt code links separately
and can read the original constants but not run the original instructions.
The checker compares each side with a source-derived answer, not just the
two programs with each other. A bare return is **not** a zero result.
Strict conversion diagnostics, a bad return, different bytes anywhere on
the 4 KiB page or a missing case block publication. The expected receipt is
`types=22`, `listings=44`, `functions=22`, `machine=1408` (64 pairs per ELF).
This is finite testing at round-to-nearest, ties-to-even, not exhaustive
IEEE behavior or a proof of equivalence.

As in the record batch, the shipped example allows the expert to repair
the Python conversion only. It never compiles model-supplied native source.
The rule recognizing the high half of an unsigned product is part of the
reviewed checker, not an editable skip list. A native result-selection or
printing error requires a reviewed Fast rebuild and fresh listings before
this gate can pass.

## Check numeric kernels again on replay

In a **fresh** project, use the same compiler, SQLite amalgamation and Zig
libc directory as for `--scalars`. With the two source paths set as above:

```sh
P="$HOME/nd-fast-kernels"
python3 -I -B tools/neverd-harness/examples/fast-acceptance/prepare.py "$P" \
  --nd "$(command -v neverd)" --guest "$(command -v neverd-harness-python)" \
  --kernels "$SQLITE_C" "$ZIG_LIBC"
neverd-harness run --project "$P" --batch kernels.json --check-timeout-ms 300000 \
  --attempts 6 --expert-tokens 150000 --repair-reserve-tokens 90000
```

The reserve is **part of** the 150,000-token limit, not an extension.
A checked rejection can unlock it for the same expert. Neither retries nor
new jobs after replay reset the item's charges or attempt count.

The runner converts all 14
freestanding x86-64 and AArch64 images into one output tree. The ordinary
checker covers ten images: SQLite real-to-integer conversion and integer
comparison against a double, plus musl's reduced-angle sine, cosine and
tangent kernels. The argument and result registers can be in different
banks. The mixed integer results are checked against Python integer
arithmetic as well as the original program.

The same checker receives `--replay` to qualify the other four images,
`log1p` and `log10` for each target. It must return **additional** counts:
8 listings, 4 type checks, 4 functions and 256 machine pairs, on top of
20 listings, 10 type checks, 10 functions and 640 machine pairs in the
ordinary suite. Numeric kernels use the compiled target's answer, not
the host math library: every return bit and byte of the data page must
match. The logarithms include positive infinity and quiet NaNs with distinct
signs and payloads. Finite inputs alone can miss an exceptional path that
returns the exponent bits instead of the untouched argument.
A skipped suite, missing return or changed output blocks promotion.
A failure in the extra suite makes it mandatory on subsequent repairs.
As above, a frozen listing from a faulty producer cannot be repaired by
editing a test, changing a compiler flag or submitting a numeric answer.

## What is checked in the default and combined batches

- Each input group has its own stable item and expert: `typed-copies` and
  `call-layout`. A proposal is a JSON object with a single `source` string
  replacing one complete pure Python function. The adapter parses the
  replacement, never imports it or runs it in the host interpreter. It
  evaluates transforms on plain values in the bounded, no-I/O Harness
  Python guest. The host rejects changed destinations, non-call text,
  arguments, designators and other changes outside the allowed shapes.
- The original Fast CLI logic rewrites every listing to C. For each ELF the
  checker checks the function set against its symbol table, full and single
  listings, valid omissions and nested blocks, six damaged transfers,
  compiler and argument diagnostics, and full Fast coverage. Clang then
  compiles the actual generated C for its target with strict pointer and
  integer conversions. The type group also covers pointer, floating,
  untyped, shadowed and narrow destinations; direct integer initializers;
  explicit narrowing of pointer bits without changing indexed loads;
  and four snippets through the Fast CLI. A deliberately invalid
  pointer-to-double assignment **must** remain a specific type error. The
  call group also checks ten ABI layouts, including nested and marked calls.
- Each generated function takes three integer-register arguments and
  returns a 64-bit word. A `row_` function receives an aligned record pointer
  as its first argument. Test families with stored results use real callers
  to make those results observable. No missing return is guessed.
- For x86-64, AArch64 and RV64IM the approved checker executes both the
  original ELF and the recompiled C in separate Unicorn instances. Nested
  calls stay on their own side. CPU, stack, globals and a full 4 KiB data
  page are reset before each of **32** deterministic boundary and random
  trials per function. A result requires a normal return, restored stack,
  matching 64-bit result and identical final bytes across the data page.
  A group must exercise a record write. Missing coverage, unsupported
  input, timeout, trap or fault fails; two faults never count as agreement.
  This is finite differential testing, not a proof for all inputs. It is not
  the Linux-only native `--run` path and does not change its safeguards.
  No sample or candidate machine code executes natively.
- A checker returns exact integer counts in JSON on success. The reviewed
  manifest requires these counts even on a repair trial. The runtime sends
  a failed trial back to **the same named expert**, including its failed
  candidate and diagnostic. A successful trial is staged only. After the
  updater combines the edits, every input runs again from fresh output,
  with no proposal. Only a completely verified replay moves
  `delivery/current.json`. Budget exhaustion, cancellation or a failed
  update cannot publish. A new explicitly approved run in the same chat
  can reuse named threads, not an old check result or approval.
- The generated project pins its local helper files and tool executables.
  The checker is still trusted code: matching counts alone cannot prove
  that a dishonest checker executed anything. Treat the delivered script
  as unreviewed source outside this adapter; review it before running it
  directly on a host.

## Inspect and roll back

Look for `items[].checks` and `updated` in the receipt and `scan-*.json` in
`.nd-harness/runs/<batch_id>/`. Counts refer to the final pass, not retries.
`next.json` and `post.json` consume the most recently published toolchain.
Each has its own release ID because its outputs differ, even when the
toolchain is unchanged. For a no-repair holdout, run with provider access
disabled and require `initial_passed == count`, `attempts == 0` and
`updated == false` as well as `accepted == true`.
To roll back **one** generation, use the exact current release ID:

```sh
neverd-harness run --project "$P" --batch batch.json \
  --rollback-release "$CURRENT_RELEASE_ID"
```

The opt-in integration tests need no model. Use Clang with
`__builtin_elementwise_sqrt` and the three targets above (tested with
Clang 22); set `CC` if it is not the default `clang`. They compare raw
argument bits, leading-zero counts, signed-zero square roots and the
different results of a multiply followed by an add versus an explicit
fused operation. An x86-64 round trip copies 16 bytes at all 16 source
and destination alignments. A separate IR check rejects an unjustified
alignment even if the emulator executes the resulting load or store.
The tests also cover compile-green return-value and
write-address faults, missing returns, nontermination, wrong ABI and
rejection of a pointer-name guess. A scripted loopback
protocol fixture exercises a second machine rejection and the same
expert retry through the built CLI, without inference:

```sh
NEVERD_BIN="$(command -v neverd)" \
NEVERD_HARNESS="$(command -v neverd-harness)" \
NEVERD_HARNESS_PYTHON="$(command -v neverd-harness-python)" \
python3 -I -B tools/neverd-harness/tests/fast_acceptance.py
```
