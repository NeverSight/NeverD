**Languages**: [English](roadmap.md) | [简体中文](zh-CN/roadmap.md) | [繁體中文](zh-TW/roadmap.md) | [日本語](ja/roadmap.md) | [한국어](ko/roadmap.md) | [Français](fr/roadmap.md) | [Deutsch](de/roadmap.md) | [Español](es/roadmap.md) | [Italiano](it/roadmap.md) | [Русский](ru/roadmap.md) | [العربية](ar/roadmap.md)

[← Documentation Index](README.md)

# NeverD Roadmap

This document outlines major planned directions for NeverD beyond today’s native PE / ELF / Mach-O pipeline. The same principles apply everywhere: **1:1 instruction-level lifting**, **strict fail-loud semantics** (unsupported ops error instead of silent gaps), and a shared **four-stage IR** feeding lift / decompile / patch.

---

## 1. Native format completeness

Finish container-level support for targets the loaders already partially recognize, so the support matrix matches what users can actually lift end-to-end.

| Item | Notes |
|------|--------|
| PE AArch64 | Windows ARM64 images: unwind/`.pdata`, trampolines, rewrite roundtrip |
| PE ARM32 (Thumb-2) | Windows on ARM is Thumb-only; decode/emit must honor that mode |
| Mach-O i386 | Apply common clang relocations; thin objects first |

**Status:** Complete. Format-level coverage is locked by
[`COFFARMFormatTests.cpp`](../unittests/lift/format/COFFARMFormatTests.cpp),
[`MachOI386RelocationTests.cpp`](../unittests/lift/format/MachOI386RelocationTests.cpp),
and the PE/Mach-O cases in
[`PatchFormatTests.cpp`](../unittests/lift/format/PatchFormatTests.cpp). Mach-O i386
uses PIC and no-PIC thin objects because modern macOS hosts cannot link
historical i386 executables.

### Design principles

- Do not mark a format×arch cell supported until format-level tests pass (load → lift → decompile / patch)
- Keep existing ELF / PE x86 / Mach-O arm64+x64 behavior unchanged
- Prefer one image-level instruction mode (e.g. Thumb vs ARM) over scattered heuristics

---

## 2. EVM bytecode decompilation

Extend NeverD from native ISAs to **Ethereum Virtual Machine (EVM)** contract bytecode — lift EVM opcodes into the same IR stack and emit C, Solidity-oriented source, and LLVM IR for audit and analysis.

### Goals

- **EVM loader** — accept raw runtime bytecode and common artifact wrappers (e.g. deployed code, creation vs runtime split)
- **Opcode lifter** — hand-written 1:1 semantics for the EVM instruction set; unknown/new opcodes fail loud under strict mode
- **Stack & memory model** — recover EVM stack machine state into MedIR variables / memory ops
- **Control-flow recovery** — JUMP / JUMPI → CFG; structured HighIR where possible
- **Storage & calldata** — model `SLOAD`/`SSTORE`, calldata, returndata, and common ABI call patterns
- **Decompile outputs** — compilable C23 and Solidity-oriented state machines,
  with explicit host-effect contracts, plus verified LLVM IR
- **CLI / C API** — `neverd decompile` / session APIs work on EVM inputs the same way as native binaries

**Status:** Legacy opcode decoding and lifting from Frontier through Fusaka are
complete and regression-covered. The implementation covers all assigned legacy
opcodes, raw/hex/artifact inputs, creation-to-runtime extraction, strict and
relaxed analysis, C23/LLVM/Solidity backends, and CLI/C API integration. Source
reconstruction remains an ongoing, conservative analysis: selectors, events,
types, standards, names, and dynamic control flow are reported only when the
available evidence supports them, never as original-source identity or complete
ERC compliance. Canonical function selectors, per-standard ABI variants, and
successful return shapes are kept separate so a shared ERC selector cannot
invent a standard or borrow an incompatible return type. Amsterdam is an
explicit opt-in Review/development target;
`latest` remains Fusaka. EOFv1/EIP-7692 is unscheduled and EIP-3540 is Stagnant,
so neither is represented as finalized mainnet behavior. See
[EVM decompilation](evm.md) for the host
ABI and the intentionally explicit limits around dynamic jumps, external host
effects, heuristic high-level naming, and EOF bytecode.

### Why EVM in NeverD?

- Auditors already need faithful recovery of on-chain logic; approximate decompilers hide semantics
- Reusing Low → Med → High → LLVM keeps one engine for native and contract analysis
- Fail-loud lifting matches NeverD’s native contract: no silent “unsupported opcode → skip”

---

## 3. Solana eBPF (SBF) decompilation

Support **Solana’s eBPF / SBF** on-chain programs — lift SBF machine code into NeverD IR and decompile with the same strict semantics.

### Goals

- **SBF / sbpf loader** — load Solana program ELF objects (and related packaging as needed)
- **eBPF/SBF lifter** — 1:1 hand-written semantics for the Solana BPF ISA subset; strict errors on gaps
- **Account & CPI awareness** — recover common Solana runtime patterns (account infos, syscalls, CPI) where they appear as calls/intrinsics
- **CFG & structured output** — same pipeline as native: LowIR → MedIR → HighIR / LLVM → C
- **CLI / C API** — uniform session load / analyze / decompile entry points

**Status:** Complete for the current Anza `sbpf` v0-v4 contracts. The
implementation supports legacy section/relocation ELFs and strict
program-header-only ELFs, a complete versioned instruction database, strict
verification, staged Low/Med/High IR, syscall/CPI/account observations,
verified LLVM, portable C11, safe stable Rust, CLI/C API integration, and an
independent bounded raw-bytecode semantic oracle. v4 is tracked from upstream;
whether it can be deployed or executed on a particular cluster still depends
on that cluster's feature activation. See [Solana SBF decompilation](sbf.md).

### Why Solana eBPF in NeverD?

- On-chain SBF is a first-class audit target alongside EVM
- BPF-shaped ISAs fit NeverD’s existing CFG + SSA MedIR approach
- One C SDK for native + contract bytecode reduces tool fragmentation for security research

---

## 4. Memory-safety scan

Analyse a lifted binary for heap-lifetime defects (leak, double free, use after
free) and dangerous-copy overflows, reporting structured JSON with a bounded
solver model for a proven overflow. The analysis runs on the format-neutral IR
and the shared identity view, so **PE, ELF, and Mach-O are co-equal targets**,
and it reuses the in-house symbolic execution and bitvector solver — no
external solver or container.

| Item | Notes |
|------|--------|
| `audit` track | Heap lifetime defects plus local-stack initialization analysis |
| `hunt` track | Sink catalog + argument prefilter + destination capacity + solver witness |
| Reachability evidence | Known-entry control status plus an independent attacker-control fixed point and exact root/call-chain witness |
| Identity contract | Per-format sink resolution (PE IAT, ELF PLT, Mach-O dyld bind) and PDB / DWARF / MAP name sources |

**Status:** Phase 1 is implemented for PE, ELF, and Mach-O. P0 includes
closed-world heap-lifetime and dangerous-copy analysis plus additive schema-v1
`process-input-v1` replay for exact literal environment values and the first
supported `read(0)`-family standard-input consumption; other input kinds remain
non-replayable with a reason. P1 covers stack/global overflow, uninitialised local reads, and format
strings. Unknown or partially applicable call effects remain UNKNOWN.
The current interprocedural slice adds schema-v1 `reachability.status` and
`reachability.attacker_control` without changing the independent safety
`verdict`; it reports `application`, `image`, or `export` roots, exact internal
call chains, and fail-closed UNKNOWN states. Its `max_call_depth` and
`max_summary_iterations` budgets are available through the C API, `neverd scan`, and `Session.scan()`.
Verdict and identity coverage is locked by
[`unittests/safety`](../unittests/safety) (catalog, scanner, argument
prefilter, object model, hunt, audit) and an end-to-end
[`SafetyIntegrationTests.cpp`](../unittests/safety/SafetyIntegrationTests.cpp)
that runs the mandatory PE/ELF/Mach-O × x86-64/AArch64 fixture matrix on every
host. See
[Memory-safety scan](memory-safety.md).

P2 work is deliberately decomposed into versioned boundaries:

| Plan | Scope | Status |
|------|-------|--------|
| `lowir-concolic-v1` | Hybrid/concolic LowIR exploration and seed generation beyond one bounded finding proof | Experimental; replay-verified register seeds on PE/ELF/Mach-O × x86-64/AArch64 |
| `binary-sanitizer-v1` | Runtime checks inserted into a rewritten native binary | Experimental on Darwin: all-sites-or-refuse counted-write guards with authenticated create-exclusive or same-source no-change publication |
| `process-replay-v1` | Broader whole-process replay for argv, files, network input, and repeated reads beyond the current `process-input-v1` evidence adapter | Phase 0 boundary only: plan/coordinator validation and fail-closed native availability; no host has native replay operations |

The concolic adapter is a separate analysis surface, not an expansion of the
Phase-1 safety-report acceptance contract. The experimental sanitizer is
published through `neverd_session_sanitize`, `neverd patch --sanitize=strict`,
and Python `Session.sanitize`. On non-Darwin hosts it refuses before lifting,
guard generation, candidate creation, or namespace mutation. Darwin publication
v1 either creates an absent destination with one authenticated no-replace
operation or, for an empty plan targeting the loaded source object, returns a
read-only no-change receipt. A distinct existing destination is preserved: v1
has no replacement compare-and-swap or crash-durability claim. C, CLI, and
Python accept success only with a complete coherent receipt; indeterminate or
published-but-incomplete outcomes require destination inspection. The receipt
authenticates the held destination-directory object for the transaction, not
continuous or post-return identity of the original pathname if that directory
is renamed; it is an attestation summary rather than a durable path binding.

The `NativeProcessReplayAdapter` phase-0 query validates an immutable execution
request and the physical occurrence map without opening or launching the target.
Its capability contract is all-or-nothing: every current host reports all
capabilities false, and the factory returns no callback table. Linux remains
backend-incomplete; macOS lacks supported public primitives for held-object
execution, an arbitrary-target pre-code sandbox, and race-free process-tree
containment. The plan vocabulary and platform-neutral coordinator therefore do
not constitute a native replay claim.

---

## 5. Engine & product hardening (ongoing)

Cross-cutting work that unblocks the items above and improves today’s native engine.

| Area | Direction |
|------|-----------|
| Lifter coverage | Close remaining native opcode gaps without relaxing strict mode |
| Semantic tests | Expand Unicorn / roundtrip coverage as new ISAs land |
| Plugin ABI | Maintain the [native plugin ABI](plugins.md) as an in-process extension contract; Loader and UI values remain metadata until explicit host APIs exist |
| Docs / matrix | Update README support tables only after tests land |
| Linux kernel contracts | Prioritize formal Android GKI 5.10–6.18 releases, then general Linux variants; verify each service against pinned source and keep unsupported semantics explicit |

The [released GKI contract matrix](android-gki-kernels.md) covers eight
branches. The process model includes local pidfd transfers, signals and
thread exit events, shared descriptors, vectored reads and writes, pipes,
event counters, timer descriptors and cooperative private futex queues.
[Kernel images and modules](linux-kernel.md) support x86-64 and arm64
function calls with explicit providers, plus 32-bit scalar calls on i386.
Kernel metadata queries can recover
the embedded build configuration. Full boot, device execution, foreign
task lifetime notifications and broader syscall coverage remain open.

---

## Timeline

Native format completeness, legacy EVM decoding/lifting through Fusaka, and
Solana SBF decompilation are regression-covered. Conservative EVM source
reconstruction remains ongoing. Memory-safety Phase 1 and the current
known-entry reachability slice are also regression-covered. No release dates
are committed. Progress will be tracked here.

| Feature | Status |
|---------|--------|
| Native format completeness (PE ARM*, Mach-O i386) | Complete — regression-covered |
| EVM legacy decoding/lifting | Complete through Fusaka — regression-covered |
| EVM source reconstruction | Ongoing — evidence-backed and conservative |
| Solana eBPF (SBF) decompilation | Complete — v0-v4, C, Rust, and LLVM; regression-covered |
| Memory-safety scan | Phase 1 plus known-entry reachability complete; `lowir-concolic-v1` and Darwin `binary-sanitizer-v1` publication are experimental; native `process-replay-v1` remains unavailable behind a fail-closed phase-0 adapter |
| Engine & product hardening | Ongoing |
