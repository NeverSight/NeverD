**Languages**: [English](python-plugins.md) | [简体中文](zh-CN/python-plugins.md) | [繁體中文](zh-TW/python-plugins.md) | [日本語](ja/python-plugins.md) | [한국어](ko/python-plugins.md) | [Français](fr/python-plugins.md) | [Deutsch](de/python-plugins.md) | [Español](es/python-plugins.md) | [Italiano](it/python-plugins.md) | [Русский](ru/python-plugins.md) | [العربية](ar/python-plugins.md)

[← Documentation Index](README.md)

# Python plugins

NeverD can load a Python file as a first-class plugin. Python plugins share the
same metadata, lifecycle, ordering, duplicate-name rules, event stream, and
session C ABI as native plugins. The supported authoring package is
`neverd-plugin`; do not import the private `_neverd_plugin` bridge directly.

`recover_bytecode(code, profile, functions, ...)` exposes the same external-rule
recovery API as C plugins and the CLI. Its `BytecodeRecoveryResult` contains
reachable coverage and optional state-ABI C. See the
[bytecode API contract](bytecode-profiles.md#c-and-python-plugin-api) and the
`examples/external_bytecode.py` plugin staged with the SDK.

For a processor that also owns its file format, disassembly and named
registers, see [architecture plugins](architecture-plugins.md).
Zenella ships enabled: open the sample, press **Space** for the CFG and
**F5** for pseudocode. Use **Plugins → Plugin manager…** to disable it or
**Register processor…** to confirm a trusted script such as Tiny8.
`neverd arch` uses Zenella unless you explicitly select `--plugin`.

## Build and runtime requirements

`Session.cpu_capabilities(configuration=None, probe_host=False)` exposes the
[CPU configuration report](cpu-execution.md) independently of a loaded image.
The optional configuration is JSON parsed by the native API. Static support and
live host availability remain distinct; probing checks initialization only.
CPU or driver emulation must be enabled in the host build.

`NEVERD_ENABLE_PYTHON_PLUGINS` defaults to `ON`. Enabled builds require a
CPython 3.10-or-newer interpreter and embedding development library discoverable
by CMake:

```bash
cmake -S . -B build -G Ninja \
  -DNEVERD_ENABLE_PYTHON_PLUGINS=ON \
  -DPython3_EXECUTABLE="$(python3 -c 'import sys; print(sys.executable)')"
cmake --build build
```

Set `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF` for a native-only `libneverd` with no
CPython link dependency. A Python-enabled build stages the matching package and
examples under `build/bin/sdk/python/`; that directory is also directly
installable with `python3 -m pip install build/bin/sdk/python`.
The embedded host finds this SDK relative to the loaded engine. A packaged
macOS app keeps the SDK in `Contents/Resources/sdk/python`. Its embedded
interpreter uses the private standard library in `Contents/Frameworks/Python.framework`,
ignoring `PYTHONHOME`, `PYTHONPATH` and site startup hooks.

For macOS 15 or later deployment targets, builds with CMake 3.24 or later and
a compatible linker can defer the shared CPython library’s native initializers
until the first call into Python. This requires an `@rpath` install name:
a delayed absolute path would still open the build machine’s Python after
relocation. The library remains a required dependency of Python-enabled builds.

## Write a plugin

One module declares exactly one decorated class:

```python
from neverd_plugin import Event, Plugin, PluginType, Session


@Plugin(
    name="Analysis Report",
    version="1.0.0",
    author="Your team",
    description="Reports basic information about the loaded binary",
    type=PluginType.PROCESSOR,
)
class AnalysisReport:
    def on_init(self, session: Session) -> int | None:
        print(session.architecture)
        return None

    def on_run(self, session: Session, arg: int) -> int | None:
        print(session.file_path, session.function_count)
        return 0

    def on_event(self, event: Event) -> int | None:
        print(event.type.name)
        return None

    def on_term(self) -> None:
        pass
```

All hooks are optional. `None` means success; an integer result must fit a C
`int`. Metadata versions use strict SemVer. Names must be non-empty UTF-8, and
all metadata is rejected if it contains an embedded NUL.

The repository examples are
[`minimal.py`](../pluginsdk/python/examples/minimal.py) and
[`analysis_report.py`](../pluginsdk/python/examples/analysis_report.py), plus
[`semantic_optimizer.py`](../pluginsdk/python/examples/semantic_optimizer.py)
for the proof-gated optimization APIs.

## Load and inspect plugins

The C API can load a specific `.py` file deterministically or scan a directory:

```c
if (!neverd_plugins_load_file(session, "plugins/report.py")) {
  const char *message = neverd_last_error(session);
  /* log message */
  neverd_free_string(message);
}

neverd_plugins_init(session);
int result = neverd_plugins_run(session, "Analysis Report", 0);
neverd_plugins_term(session);
```

`neverd_plugins_list_json` identifies each entry with `"kind":"python"` or
`"kind":"native"`. Directory discovery is sorted by canonical path and accepts
native libraries and Python files in the same directory. Duplicate canonical
paths and duplicate plugin names are errors.

## Session and event API

`Session` revalidates its host capability before every C call. Its typed surface
includes file/architecture/format metadata, bitness and table counts, function
views, loading and analysis, byte reads, disassembly, decompilation, and common
queries. `session.raw` exposes every declaration in `neverd_plugin.abi` for
advanced operations:

```python
count = session.raw.session_call("neverd_plugins_count")
version = session.raw.owned_string("neverd_version")
object_bytes = session.raw.session_borrowed_bytes("neverd_roundtrip_obj")
```

The raw ABI declares `neverd_x86_legacy_source_v1` for the explicit
[`protected-legacy-v1` source route](x86-legacy-segments.md). Use
`session.raw.owned_string` for its returned C and a `ctypes.c_void_p` output
cell for the independently owned manifest, freeing that cell with
`neverd_free_string` in `finally`. The JSON length bounds the request; no NUL
terminator is required. This exports runtime-backed C; execution still needs
the matching C++ state, memory and profile embedding.

The raw ABI also declares `neverd_byte_patches_snapshot_v1` and the paired
`neverd_byte_patch_snapshot_free_v1`. The returned ctypes pointer owns the rows
and raw byte payloads independently of the session. Release it in `finally`
with the paired function from the same host. The `OWNED_OBJECT` ABI annotation
distinguishes this lifetime from strings and borrowed buffers. The high-level
`Session.byte_patches` property continues to return the existing JSON-compatible
Python objects. The metadata-only `neverd_byte_patch_ranges_snapshot_v1` has
`OWNED_OBJECT` ownership and a paired
`neverd_byte_patch_range_snapshot_free_v1` release. Its ctypes rows contain only
address and size, with the same independent lifetime and file-offset ordering.
`Session.byte_patch_ranges` keeps its existing JSON-compatible return values.

The low-level ABI also declares `neverd_function_presentation_json`,
`neverd_metadata_items_json` and `neverd_sha256_hex` as owned strings.
`neverd_visit_metadata_items` uses `MetadataVisitorV1`; its item, field and string
pointers are borrowed only during the callback. Copy any retained facts there;
the callback must not throw, block or reenter the session.

`neverd_embedded_objects_json` and `neverd_computed_strings_json` return owned
JSON strings through `session.raw.session_owned_string`. The former reports
validated embedded ELF metadata without executing its contents; the latter
reports strings conditional on the listed function-entry inputs, without
changing the literal-string catalogue. `neverd_forget_function_analysis`,
called through `session.raw.session_call`, discards prepared analysis and views
for the next requested entry while retaining immutable image facts and edits.

### Bounded symbolic path exploration

For native LowIR functions, `session.symbolic_explore` returns typed path
outcomes, block traces, resource use, and optional predicates:

```python
result = session.symbolic_explore(
    0x401000,
    max_paths=64,
    max_steps=1 << 16,
    max_block_visits=3,
    include_expressions=True,
)
if not result.exact:
    print(result.unmodelled_ops)
for path in result.paths:
    print(path.outcome, path.blocks, path.predicate)
```

`complete` is false when a path, step, loop, or unresolved-branch bound stops
the walk. `exact` additionally requires that no operation was conservatively
replaced by unknown state; unsupported LowIR operations, calls without
summaries, and stores through unresolved addresses are counted in
`unmodelled_ops`. EVM and SBF sessions do not expose native LowIR exploration.

### Verified LowIR concolic branch flips

`session.lowir_concolic` follows one native LowIR trace from explicit
entry-register byte ranges and returns only solver-generated candidates that a
fresh replay verifies at the same control-decision occurrence:

```python
from neverd_plugin import ConcolicRegisterSeed

report = session.lowir_concolic(
    0x401000,
    [ConcolicRegisterSeed(offset=56, bytes=4, value=0)],
)
for flip in report.flips:
    if flip.candidate_id is not None:
        print(report.candidates[flip.candidate_id].seed)
```

The register offset is NeverD's architecture register-file byte offset, not a
native pointer or register number. Seed widths are 1 through 8 bytes; ranges
must not overlap and every value must fit its declared width. The report is
always non-exhaustive. `trace_complete` says the selected concrete route
terminated; `trace_exact` additionally requires a complete lift and no opaque,
unmodelled, call-havoc, or memory-havoc effect. UNSAT, solver limits,
projection refusal, replay refusal, and candidate limits remain typed flip
results rather than exceptions. Local argument errors raise `TypeError` or
`ValueError`; native request and schema failures raise `NeverDError`.

### Memory-safety scan

`session.scan()` runs both analyzers and returns their findings and coverage in one report. Use `analyzer="audit"` or `analyzer="hunt"` to select one. [Unified scan guide](memory-safety-scan.md).

```python
report = session.scan(max_paths=64, max_steps=1 << 16)
print(report["verdict"], report["analyzers"])
```

On EVM and SBF inputs, the selected analyzers report `unsupported`.

### Strict binary sanitizer publication

`session.sanitize()` runs the experimental all-sites-or-refuse
`binary-sanitizer-v1` transaction and returns a frozen `SanitizeResult` only
after validating a complete authenticated publication receipt.

The SDK probes publication ABI v1 before the native transaction can mutate the
namespace. It rejects malformed terminal tuples, unknown receipt values,
incomplete success, and inconsistent guarantees with `SanitizeError`; a failed
call's `status` and available incomplete `receipt` remain attached to that
exception. `PUBLISH_INDETERMINATE` and `PUBLISHED_INCOMPLETE` mean a destination
may exist and must be inspected before use or retry.

Native authenticated publication is currently Darwin-only. An absent output is
created exclusively. An empty plan may instead authenticate the already loaded
source and return a read-only `NO_CHANGE` receipt; a guarded plan cannot replace
that source. A distinct existing output is preserved because v1 has no
replacement CAS, and no receipt claims crash durability. Non-Darwin calls fail
before lifting, guard generation, candidate creation, or namespace mutation.
The Darwin create-exclusive operand binding is transaction-local and
access-control-confined: it does not defend against the same effective uid,
root/DAC-bypass authority, or a filesystem that lies about its semantics.
The held destination-directory object may be renamed after it is opened, so a
complete receipt authenticates publication in that object but not continuous
or post-return ownership of the original pathname.
`SanitizePublicationReceipt` is an attestation summary rather than a durable,
independently verifiable path binding; code that later reopens the pathname must
keep an external anchor and authenticate the reopened object again.

There is no Python native whole-process replay method. The C++
`NativeProcessReplayAdapter` is only a fail-closed phase-0 availability/factory
boundary: every host currently reports all executor capabilities false and
returns no operations table.

### Proof-gated synthesis and LLVM optimization

`synthesize_expression` is deliberately separate from the legacy MBA-only
`simplify_expression`. A changed result is exposed only after the solver reports
`ProofStatus.EQUIVALENT`; counterexamples, incomplete proofs, and exhausted
search budgets leave the original expression unchanged while preserving their
distinct outcomes and work counters. `ProofStatus.INVALID` identifies a
malformed proof question and remains distinct from budget-driven
`ProofStatus.UNKNOWN`; both fail closed.

Expression synthesis accepts `solver="z3"` and `solver_timeout_ms=1000` when
the native library was built with `NEVERD_ENABLE_Z3=ON`. The default is
`solver="builtin"`; an unavailable explicit backend is an error. See
[bitvector proof backends](solver.md) for resource limits and local validation.

`optimize_llvm_ir` parses textual LLVM IR, optimizes a transaction clone with
NeverD's semantic fixed point and the selected standard LLVM pipeline, verifies
the result, and returns only the committed module:

```python
from neverd_plugin import (
    LLVMOptimizationLevel,
    OptimizationMode,
    ProofStatus,
    optimize_llvm_ir,
    synthesize_expression,
)

rewrite = synthesize_expression(
    "(x >> 4) + ((x >> 2) >> 2)", exhaustive=True
)
if rewrite.changed:
    assert rewrite.proof_status is ProofStatus.EQUIVALENT

module = optimize_llvm_ir(
    llvm_ir,
    mode=OptimizationMode.DEEP,
    llvm_level=LLVMOptimizationLevel.O2,
    enable_synthesis=True,
    exhaustive=True,
)
print(module.output_ir, module.semantic_rewrites, module.proof_queries)
```

Budget fields let production callers bound MBA work and arity, synthesis search
and SAT work, and LLVM convergence. For `simplify_expression`, explicit
`exhaustive=True` selects the unlimited MBA arity/work policy and removes the
native parser's nesting and width policy ceilings. For `synthesize_expression`,
it removes parser, search-work, and SAT ceilings while preserving the caller's
grammar. For `optimize_llvm_ir`, it removes convergence, search-work, and SAT
ceilings. Python adds no further expression limit; memory-safety and IR
representation bounds still apply. The equivalent C entry points are
`neverd_simplify_expr`, `neverd_synthesize_expr`, and `neverd_optimize_llvm_ir`,
with typed result disposers and versioned JSON adapters.

The six immutable event variants are `BINARY_LOADED`, `BINARY_CLOSING`,
`FUNCTION_SELECTED`, `ADDRESS_CHANGED`, `ANALYSIS_DONE`, and `PATCH_APPLIED`.
Payload strings are copied during the callback; fields unrelated to a variant
are `None`.

Never store a `Session` for use after termination. The native capsule is
invalidated before `on_term` starts and before the native session can be freed.
A later call fails with `RuntimeError` rather than dereferencing stale memory.

## Errors, isolation, and trust

Python exceptions never unwind through C++. NeverD captures the full formatted
traceback and exposes it through `neverd_last_error`. Each canonical plugin path
loads under a unique module name; termination removes the module, and a later
reload gets fresh module/class state. CPython is initialized once, the bootstrap
GIL is released, callbacks acquire the GIL on any host thread, and NeverD never
finalizes an interpreter it may share with another component.

Plugins execute arbitrary Python in NeverD's process and can call the complete C
API. Load only trusted files. This is an extension boundary, not a sandbox.

## Authoring, tests, and packages

For editor and type-checker support, install the pure-Python package or point
`PYTHONPATH` at the source tree:

```bash
python3 -m pip install -e pluginsdk/python

PYTHONPATH=pluginsdk/python python3 -m unittest discover \
  -s pluginsdk/python/tests -v
python3 -m mypy --config-file pluginsdk/python/pyproject.toml \
  pluginsdk/python/neverd_plugin
PYTHONPATH=pluginsdk/python python3 scripts/check_python_plugin_sdk.py
```

The audit requires exact parity between every exported C declaration and its
`ctypes` signature/ownership rule. It also checks output-language values,
CMake/package versions, CI feature flags, action pins, artifact flow, and PyPI
OIDC policy. Native adapter tests are `NeverDPluginRuntimeTests`; embedded
Python tests are `NeverDPythonRuntimeTests` and `NeverDPythonPluginTests`.

The `Python Plugin SDK` workflow builds one wheel and source distribution,
installs both into clean environments, and uploads the verified artifacts.
Publishing runs only for a published GitHub release through the approval-gated
`pypi` environment and Trusted Publishing; no long-lived PyPI token is used.
