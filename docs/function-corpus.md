# Offline function corpus

The first task is to reproduce the behavior of a **known-entry** C function,
not to discover its address or guess its types. Both profiles are little-endian
x86-64 SysV or AArch64 AAPCS64 ELF. The default takes three unsigned 64-bit
arguments and returns one unsigned 64-bit value. The opt-in native profile
keeps the reviewed integer signature. Neither covers general C, pointers,
external dependencies or arbitrary ELFs. Different builds of a function and
different renderings of one build are correlated observations.

## Run a complete local example

Use a matching Release libneverd and the Python SDK in this checkout. If a
build is needed, use the [Release build workflow](../CONTRIBUTING.md#choose-a-build-profile).
These are offline Python scripts, not new `neverd` subcommands. They use
Python 3.11+, Clang, ld.lld, llvm-strip, pyelftools and Unicorn (tested with
0.33 and 2.1.4 respectively). Use a Python interpreter compatible with the
native library. The pipeline doesn't install tools. Only the separate,
optional public source fetcher below uses the network.

From the repository root, supply `NEVERD_TEST_LIBNEVERD` and put your LLVM
tools on PATH. On macOS the library is typically
`build-release/bin/libneverd.dylib`. Choose a fresh run directory:

```sh
set -e
run=$(mktemp -d)
echo "$run"
python3 -B scripts/fixtures/make_function_samples.py --output-dir "$run/sources"
python3 -B scripts/prepare_function_corpus.py --spec "$run/sources/spec.json" \
  --output-dir "$run/corpus"
python3 -B scripts/export_function_views.py --inputs "$run/corpus/inputs" \
  --library "$NEVERD_TEST_LIBNEVERD" --output-dir "$run/views"
python3 -B scripts/check_function_corpus.py --corpus "$run/corpus" \
  --views "$run/views" --output-dir "$run/checks"
```

Each stage writes to a new directory, sealing it with a versioned
`manifest.json` last. Don't put later outputs inside sealed inputs. The
reader checks the complete file inventory, not just the manifest name. A
digest binds a file to a recorded run; it does **not** certify its author.
Use only reviewed, trusted sources, compilers, libraries, receipts and SDK
output. P0 compiles local fixtures; P2 compiles trusted generated reference
and SDK C locally. Never use an untrusted corpus or views directory to submit
a candidate. Keep private inputs, reports and test vectors off training hosts.

The [generator](../scripts/fixtures/make_function_samples.py) pins
[bands.c](../tools/neverd-harness/examples/fast-acceptance/cases/bands.c)
and the standalone `volume` definition in
[packing.c](../tools/neverd-harness/examples/fast-acceptance/cases/packing.c).
These five functions are regression cases. The default adds six examples;
`--extended` instead adds five parameterizations of each of twenty new
templates (14 train, 3 valid, 3 test). These are not 100 independent
algorithms. The generator and examples are public, so a test split here
exercises partitioning, not unseen real-world generalization.

## Reviewed open-source definitions

[The catalog](../scripts/fixtures/open_integer_sources.json) records upstream
revisions, file and notice digests and inclusive source line ranges. Use a
local cache laid out as `<owner>/<repo>/<path>` or, with network access,
populate it explicitly. The optional command below uses curl to read only
pinned text files from GitHub. It checks SHA-256 before writing, rechecks
existing files and never runs upstream build scripts.

```sh
python3 -B scripts/fixtures/fetch_open_function_sources.py --cache "$run/cache"
python3 -B scripts/fixtures/make_open_function_samples.py \
  --cache "$run/cache" --output-dir "$run/review"
```

This default is **regression only**. Standalone units preserve each selected
body, changing linkage, inlining and the surrounding header environment.
[The generator](../scripts/fixtures/make_open_function_samples.py) supplies
reviewed LP64 typedefs, configuration choices and arithmetic macros. For
example, platform intrinsics may select portable C branches and assertions
are disabled. These are not production images, full-project builds or claims
about an upstream package's other configurations.

Before enabling training, review source rights and notices, the selected
input domains and [the Python expectations](../scripts/fixtures/open_integer_cases.py).
Inspect split collisions on a regression-only P0 pass, not the quality of a
decompiler's answers. A [partition](../scripts/fixtures/open_integer_partition.json)
pins the catalog SHA-256, gives every project one split and lists any whole
source exclusions with reasons. Never split a source's builds between sets.
A change to sources, tools or the build matrix can introduce new collisions;
P0 checks the actual artifacts again. Use fresh output directories:

```sh
python3 -B scripts/fixtures/make_open_function_samples.py \
  --cache "$run/cache" --partition scripts/fixtures/open_integer_partition.json \
  --allow-training --with-fixtures --output-dir "$run/combined"
python3 -B scripts/prepare_function_corpus.py --spec "$run/combined/spec.json" \
  --level O0 --level O1 --level O2 --level Os --output-dir "$run/expanded"
```

Use `$run/expanded/inputs` in P1 and `$run/expanded` in P2. The optional
`--with-fixtures` includes the original extended split and regressions in the
**same** leakage audit. Report upstream symbols, semantic families,
template configurations, builds and unique machine bodies separately. The
family assignments are a grouping policy, not a proof of distinct algorithms.
Keep `combined/upstream/`, the full sources, specification and attribution
with the dataset, separately from model-visible fields. A partition is not
a license grant. As with the templates, published source material does not
establish an unseen test distribution.

## P0: inputs, truth and partitioning

[prepare_function_corpus.py](../scripts/prepare_function_corpus.py) takes a
`neverd.function.sources.v1` JSON specification. Use the generated spec as
a runnable example. Each element of `units` represents one self-contained
translation unit with:

- a unique `id`, upstream `project`, `revision`, `family`, `source_url`,
  `license`, `usage` (training or evaluation) and frozen `split` (train,
  valid, test or regression). Use the **same** project identifier across
  forks and versions, and stable family identifiers across template variants.
  Only training-authorized units can enter train. Confirm rights before use;
  preserve license and notices as described in [Attribution](../ATTRIBUTION.md).
- `source` and `vectors` artifacts, each with a spec-relative `path` and
  SHA-256 in `sha256`. Include required typedefs and macros in the C unit.
  A vectors file maps each source symbol to nonempty, disjoint `primary`
  and `replay` arrays. Each row has `args` and `expected` integers matching
  the signature. Derive expectations independently of fixture execution.
  Missing evidence is not a zero result.
- optional `profile` (`u64x3`, the default, or `integer-lp64`), and optional
  `families`, an exhaustive symbol-to-family map for a multi-purpose unit.
  The typed profile accepts one to three integer arguments and an integer
  result, including signed and narrow widths. The Clang AST supplies the
  signature privately. There is no ABI adapter or guessed prototype.

The default matrix is `--arch x86_64 --arch aarch64 --level O1 --level Os`.
Each build supplies both truth and its stripped copy. The producer checks
[DWARF 4 body identity and runtime layout](binary-diff-benchmarks.md),
rejecting aliases, clones, fragmented, missing and overlapping bodies. It
uses the target Clang AST and preprocessed UTF-8 ranges to extract the
definition and build an anonymous, standalone reference. The default
whitelist requires all paths to return, unsigned arithmetic, bounded shifts
and literal nonzero divisors. The optional [native whitelist](../scripts/function_corpus_integer.py)
supports local scalar state, casts, structured conditionals, loops, integer
switches and selected compiler builtins. Native units fix plain char as
signed, use `-fwrapv` and make uninitialized and unsequenced diagnostics
fatal. Loops, shifts and divisors must still respect the reviewed domain.
Unsupported bodies are counted in `rejects.jsonl`.
Unacceptable files, such as an image with extra data sections or missing
permissions, fail the stage. An all-rejected run retains diagnostics but
returns nonzero.

- **Private**: `truth/`, `instances.jsonl`, `builds.jsonl`, `splits.json`,
  `rejects.jsonl` and the full manifest. Use instance ID to find the exact
  definition, reference, vectors and build ID. Build records bind the commands
  to source inputs; commands use `program.c` inside an isolated build directory.
- **Portable analysis input**: only `corpus/inputs/`. It contains stripped
  ELF files named by content digest, anonymous IDs, ISA and known entry
  addresses. For process isolation, mount just this directory read-only for
  P1. The script itself is not an OS sandbox.
- **Leakage control**: take connected components over project, family,
  source identity, normalized AST body, literal-masked shape, identical
  binary and same-ISA body bytes. A split conflict stops preparation. Keep
  one representative per exact machine body for pair publication; keep
  every build for evaluation. This does not detect arbitrary semantic clones.
  Freeze a complete spec before comparing runs, and include related sources
  in the same audit rather than splitting individual rows later.

## P1: read-only observations

[export_function_views.py](../scripts/export_function_views.py) reads
the anonymous inventory. The [Python SDK](../pluginsdk/python/README.md)
pages reachable function instructions and anchored IR/source views. Use
`--page-size` to exercise different boundaries. Each `views.jsonl` record
keeps its own status per view, instruction-to-LowIR occurrences, CFG, xrefs,
LowIR, MedIR, HighIR, HighC, LLVMC and Fast. An instruction anchor is not an
expression provenance proof. Page completion is not a complete lift, and
lifting all reached instructions is not proof of all indirect targets.

Partial, analysis-only, failed and explicitly unresolved views are not
promoted to complete examples. A missing C view is never replaced by Fast.
Fast uses a separate, disposable session: if the supplied entry isn't listed,
only its start is set in memory, without any original name, type, end address
or saved edit. The receipt distinguishes `listed` from `supplied`.
The two input fields, `asm` and `asm_ir`, contain the same assembly alone or
with MedIR. They exclude both C printers and the oracle.

## P2: behavior and admission

[check_function_corpus.py](../scripts/check_function_corpus.py) uses the
[Fast fixtures' target runner](../tools/neverd-harness/examples/fast-acceptance/machine.py)
without enabling Harness, providers, scripts or live edits. It recompiles
each standalone answer separately from the original: O2 for primary, O1
for replay. The suites have different inputs and initial pages; this is
not a controlled comparison of optimization levels. Only target code runs
under Unicorn, never as a host library. The original and candidate must
return to the sentinel, restore SP, leave the observed 4 KiB page unchanged
and produce the independently expected result at the declared width. An
8-bit result is not a 64-bit register equality; noncanonical booleans are
not normalized to true. A batch containing native functions also rebuilds
the **reference** with Clang undefined-behavior trap instrumentation for
both suites. A trap, missing result or disagreement vetoes admission. This
is finite evidence under the selected compiler flags, not a proof covering
other memory, inputs or language implementations. Use `--jobs` to opt into
more than one worker.

Only after P1 is sealed, P2 compares the ordered SDK instruction addresses,
sizes and bytes with the private half-open DWARF extent and body SHA-256.
Missing instructions, gaps (including skipped padding), overlaps and byte
mismatches are retained as `body_alignment` diagnostics, not published.
The check does not teach the SDK an end address or infer completeness
from the output of a C renderer.

`checks.jsonl` records the first failing vector, side and counts. Missing,
unsupported, timed out and failed routes remain in the original denominator.
`summary.json` reports per-route matches, compiled counts, checked/total
vectors, groups and group-macro pass rates, including breakdowns by split,
ISA and original optimization. The command returns nonzero on any non-match;
a complete report is still sealed. An interrupted run has no final manifest.

`approved/{train,valid}-{asm,asm_ir}.jsonl` contains static pairs, not chat
messages. Each record has an instance ID, ABI, anonymous signature, input
and independently checked reference target. Train and valid remain separate.
The two profiles are alternative renderings, not independent data. No test
or regression labels are published. A failing renderer is diagnostic and
cannot become the target; it does not invalidate an independently verified
assembly/reference pair. Keep the private receipts to support withdrawal
or re-generation by source ID.

### Optional isolated candidate check

Only an all-`u64x3` batch supports submissions. The trusted native C profile
does **not** broaden the accepted model language. To check one candidate
per instance, add `--candidates FILE --compiler-image
sha256:…` to P2, choosing a fresh output directory. Each JSONL row has only
`instance_id` and `expression`, for example `((a >> (b & 31)) & 255) + c`.
Omitted candidates count as skipped. The input is **not arbitrary C**.
The unsigned expression subset uses a, b, c, literals, grouping, comparisons,
conditional selection, bit operations, bounded shifts and +, - and *.
It rejects calls, statements, declarations and preprocessor directives.

Use a reviewed, pinned local Docker image with `/bin/sh`, `/usr/bin/clang`,
`/usr/bin/ld.lld` and `cat`, no declared volumes, and a local Unix socket.
No image is pulled. Each compilation gets an ephemeral, non-root,
network-disabled, resource-limited container with read-only root, private
temporary storage and no host file mounts. There is no host compilation
fallback on isolation failure. Only the resulting target ELF is emulated.

## Regression commands

```sh
python3 -B -m unittest -v scripts.tests.test_make_function_samples \
  scripts.tests.test_fetch_open_function_sources scripts.tests.test_make_open_function_samples \
  scripts.tests.test_function_corpus_source scripts.tests.test_function_corpus_integer \
  scripts.tests.test_prepare_function_corpus \
  scripts.tests.test_export_function_views scripts.tests.test_check_function_corpus \
  scripts.tests.test_function_corpus_verifier scripts.tests.test_function_corpus_candidate
PYTHONPATH=pluginsdk/python python3 -B -m unittest -v \
  pluginsdk.python.tests.test_function_views_integration
```

Set `NEVERD_TEST_LIBNEVERD` for real SDK tests and
`NEVERD_CORPUS_DOCKER_IMAGE` to a local image ID for the isolated compiler
test. Check skipped counts. Without these dependencies, unit tests alone
do not qualify the pipeline.
