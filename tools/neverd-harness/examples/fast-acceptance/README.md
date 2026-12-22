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
Only the designated seed function and bounded diagnostics should be
included in a provider-facing assignment; review them for sensitive data.
The current installed toolchain, original source, project seed and approved
checks are not editable by an expert.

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

The opt-in integration tests need no model. They include compile-green
return-value and write-address faults, missing returns, nontermination,
wrong ABI and rejection of a pointer-name guess. A scripted loopback
protocol fixture exercises a second machine rejection and the same
expert retry through the built CLI, without inference:

```sh
NEVERD_BIN="$(command -v neverd)" \
NEVERD_HARNESS="$(command -v neverd-harness)" \
NEVERD_HARNESS_PYTHON="$(command -v neverd-harness-python)" \
python3 -I -B tools/neverd-harness/tests/fast_acceptance.py
```
