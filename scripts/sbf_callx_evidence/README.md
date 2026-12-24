# SBF CALLX coverage evidence tooling

This directory holds the analysis and witness tooling of the Solana DEX CALLX coverage
campaign. The campaign classifies the 7,574 indirect calls (`callx`) in the 72 SBF programs of
the SBF corpus qualification ([docs/sbf-corpus.md](../../docs/sbf-corpus.md)). Each call gets a
proven target, a proof that it is unreachable, an execution witness, or only a target upper
bound. The [7,538-site snapshot](../../docs/sbf-callx-snapshot.md) records the later campaign
result. The earlier 7,017-site result and the meaning of its evidence classes are in
[callx-memory-paths/REPORT.md](callx-memory-paths/REPORT.md). The commands that reproduce each
class are in [callx-memory-paths/RECOVERY.md](callx-memory-paths/RECOVERY.md). Both are written
in Chinese.

The tools are research code. They run against an evidence tree on disk, not as part of the build
or the test suites.

## Layout

The directories mirror the evidence tree `build-sbf-qualification/evidence/all-sites-2862`:

| Directory | Contents |
| --- | --- |
| `callx-memory-paths/` | Ledger builder (`build_ledger.py`, `rebuild-ledger.sh`), route searches and certification drivers, REPORT and RECOVERY |
| `callx-memory-paths/relocated/` | Relocated code-address closure (`reclose*.py`) and the exclusion and target classes built on it (`specdead.py`, `fmtguard.py`, `absint*.py`, `nichedead.py`, `asciienc.py`, `escchar.py`, `iotyped*.py`, ...), with the shape lists they read; `absint-v17.py` to `absint-v22.py` take the typed dispatch targets `iotyped*.py` writes (`AITYPED`) |
| `callx-synthetic-exec/` | Rust LiteSVM replay harness (`harness/`), synthetic-input explorers (`explore2`–`explore4`), concolic engine and sweeps (`concolic/`), witness recipes (`witness/`), mainnet seeding (`mainnet/`), trajectory projection (`projection*/`) |
| `callx-initializer-flow/` | The earlier initializer-flow round and its ledger inputs |
| `callx-coverage/`, `callx-origin-chains/`, `callx-matched-state/`, and a few modules of other earlier rounds | Modules the tools above import |

`MANIFEST.json` lists every file with two hashes:

- `frozen_sha256`: the hash of the file in the evidence tree. REPORT, RECOVERY and the ledger cite these hashes;
- `exported_sha256`: the hash of the copy here.

Files with `paths_rewritten` set differ only in path configuration (below); files with `eof_blank_lines_removed` set lost trailing blank lines. The others are byte-identical.

## Not included

- Evidence data: captured program images, register traces, certificates, ledger files (`final/`), analysis outputs (`relocated/out7/`), fixtures and archives. These stay in ignored build directories, as [CONTRIBUTING.md](../../CONTRIBUTING.md#documentation-and-local-artifacts) asks.
- The patched LiteSVM that `explore2`–`explore4` build against (`vendor/litesvm`). To rebuild an explorer:
  1. Copy the published `litesvm` 0.14.0 crate into `callx-synthetic-exec/<explorer>/vendor/litesvm`.
  2. Add a constructor `new_debuggable_with_syscalls(enable_register_tracing, syscalls)` that stores the custom syscall list before any program is loaded.
  3. In the loop that registers the built-in syscalls, skip a built-in whose name is in the custom list, so the custom syscall replaces it.

  The replay harness (`harness/`) uses the unmodified crate from crates.io. Evidence replays always use the harness.
- Source checkouts of the analysed programs.

## Running

The tools expect to run inside an evidence tree. To use this copy, sync it into the tree first:

```bash
rsync -a scripts/sbf_callx_evidence/ build-sbf-qualification/evidence/all-sites-2862/
```

Path settings:

| Variable | Meaning | Default |
| --- | --- | --- |
| `SBF_CALLX_EVIDENCE` | Evidence tree root | The tree a script sits in, from its relative position |
| `SBF_CALLX_NEVERD` | NeverD checkout providing `scripts/` and the worker binaries | Three levels above the evidence root |
| `SBF_CORPUS_ASSETS` | Program images of the corpus | `$SBF_CALLX_NEVERD/build-sbf-corpus-planning/assets` |

Some long analyses write scratch output under `/tmp`.

Requirements:

- Python 3.11 with `numpy` and `z3-solver`; PyPy speeds up `absint*.py`;
- a Rust toolchain for the harness and the explorers;
- a Release build of the NeverD worker for route certification.
