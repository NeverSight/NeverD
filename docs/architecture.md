**Languages**: [English](architecture.md) | [简体中文](zh-CN/architecture.md) | [繁體中文](zh-TW/architecture.md) | [日本語](ja/architecture.md) | [한국어](ko/architecture.md) | [Français](fr/architecture.md) | [Deutsch](de/architecture.md) | [Español](es/architecture.md) | [Italiano](it/architecture.md) | [Русский](ru/architecture.md) | [العربية](ar/architecture.md)

[← Documentation Index](README.md)

# NeverD Architecture

This guide maps the code NeverD owns: how a binary flows through the engine, which component owns each decision, and where to make a change. LLVM, Capstone and Unicorn keep their own architecture. Detailed contracts for individual instructions, formats and backends are in [architecture details](architecture-details.md).

<a id="contents"></a>
<!-- i18n-section: contents -->
## Contents

- [System boundary](#system-boundary)
- [IR representations and routes](#ir-representations-and-routes)
- [Component map](#component-map)
- [Strict lifting contract](#strict-lifting-contract)
- [Format and ISA ownership](#format-and-isa-ownership)
- [Support and test depth](#support-and-test-depth)
- [Where to edit](#where-to-edit)
- [Directory layout](#directory-layout)
- [Source and object replacement](#source-and-object-replacement)
- [CPU execution](#cpu-execution)

<a id="system-boundary"></a>
<!-- i18n-section: system-boundary -->
## System boundary

```mermaid
flowchart LR
  CLI["tools/neverd CLI"] --> CAPI["libneverd C API"]
  SDKUser["SDK user or plugin"] --> CAPI
  CAPI --> Session["sdk::Session"]
  Session --> Loader["format loader"]
  Loader --> Image["BinaryImage"]
  Image --> Pipeline["Pipeline"]
  Pipeline --> Low["LowIR"]
  Low --> Med["MedIR"]
  Med --> High["HighIR"]
  High --> HighC["structured C"]
  Med --> LLVM["LLVM IR"]
  LLVM --> LLVMOut["LLVM IR or LLVM-derived C"]
  LLVM --> Codegen["target codegen"]
  Codegen --> Rewriter["PE / ELF / Mach-O rewriter"]
  Rewriter --> Patched["patched binary"]
```

Every client reaches the engine through the public C API in `include/neverd/sdk/NeverDCAPI.h`. The CLI in `tools/neverd` parses commands and creates a `neverd_session_t`. Engine state lives in `lib/sdk/capi/SessionImpl.h`. `neverd_session_load` selects a loader and builds a `BinaryImage`, and IR operations run `lib/pipeline/Pipeline.cpp` on demand. The `neverd` executable links `neverd_shared`, which keeps the component archives and their LLVM and Capstone dependencies private.

The Qt workbench sends project writes and browsing to one `neverd-worker` and runs source, IR and graph reads in up to two disposable read-only workers. All workers use the same C API, so the split adds no separate engine semantics. See the [desktop workbench](gui.md).

Build-time policy sits at the executable boundary:

- `cmake/NeverDMimalloc.cmake` selects the process allocator. `libneverd`, plugins and component archives use the host's allocator, and applications that embed the SDK keep their own.
- `cmake/NeverDPerformance.cmake` owns the acceleration providers. Components reach the shared oneTBB scheduler through `neverd_task_scheduler`.
- `cmake/NeverDForks.cmake` resolves NeverSight dependency branches through `scripts/build.py` before each build and freezes one source snapshot for compilation.

<a id="ir-representations-and-routes"></a>
<!-- i18n-section: ir-representations-and-routes -->
## IR representations and routes

| Stage | Purpose | Owner |
|-------|---------|-------|
| **LowIR** | Architecture-neutral `NdOp` operations, basic blocks, CFG and jump tables | `lib/ir/low` |
| **MedIR** | Types, calling conventions, memory and stack model, flags and SSA-like data flow | `lib/ir/med` |
| **HighIR** | Structured expressions and control flow for readable C | `lib/ir/high` |
| **LLVM IR** | Optimization, LLVM-derived C, code generation and binary rewriting | `lib/backend/llvm` |

`LowIR -> MedIR` is shared. After that the route depends on the command:

- Default decompilation uses `MedIR -> HighIR -> C`, printed by `lib/backend/c/HighC`.
- `lift`, `decompile --llvm` and `patch` use `MedIR -> LLVM IR` and skip HighIR. `lib/backend/c/LLVMC` prints C from LLVM IR.
- `neverd fast-decompile` is a separate route in `lib/fast`. It reuses the loader, decoder and lifters but builds no MedIR or HighIR. Its output is for reading only.
- The experimental [interpreter recovery](interpreter-recovery.md) stage specializes strictly lifted LowIR before MedIR. Its evidence stays separate from native instructions and patch certificates.

MedIR can follow an incoming pointer through a full-width stack spill and a matching reload in the entry block or either direct arm of its first branch. A plain thread-guard read or a disjoint store leaves that evidence intact. Overlapping writes kill the affected slots; an unknown write, an unproved call or a control-flow join stops the proof. The spill alone says nothing about the pointee.

A translation lookup can forward an incoming string as the format of a variadic call. Source parameter recovery uses the imported message role for that string. It infers a separate substitution type only at the matching call, with consistent read-only formats from direct callers and no conflicting use. A private stack spill transfers uses to its original parameter, not ownership of the storage. These observations never certify a native ABI or change the variadic declaration.

For formatted stream calls, an exact operand list or a matching fixed prefix can establish the `FILE *` parameter independently of the substitutions. Both C emitters leave the `FILE` typedef to `<stdio.h>` when included.

HighIR normally keeps a promoted integer at entry when a caller may not have extended the low byte. For a non-exported x86-64 ELF function, a byte-only equality test and distinct, consistently extended direct-call arguments can refine that source parameter. A byte local can also mirror a sign- or zero-extended load: only a complete liveness check allows its comparisons to read the wider local instead. This preserves the original memory read and takes no new one.

`PipelineOptions::allowsAnalysisRecovery` separates display recovery from binary output. Display routes may keep tentative bodies, which LowIR, MedIR and HighIR mark `AnalysisOnly`. Patching, LLVM lifting and interpreter specialization stay strict, so a successful display does not qualify a function for patching or native exception handling.

<a id="component-map"></a>
<!-- i18n-section: component-map -->
## Component map

Each component is a static archive created by `add_neverd_component_library`. Public headers mirror these directories under `include/neverd`.

<a id="core-pipeline"></a>
<!-- i18n-section: core-pipeline -->
### Core pipeline

| Directory | Responsibility |
|-----------|----------------|
| `lib/loader` | Format detection, PE/COFF, ELF and Mach-O loading, `BinaryImage` and function discovery |
| `lib/decode` | Capstone and native decoding, dispatch to lifters |
| `lib/lift` | Hand-written instruction semantics for each ISA |
| `lib/ir` | Common types, LowIR, MedIR, HighIR and intrinsics |
| `lib/pipeline` | Function detection and orchestration of every IR route |
| `lib/backend/c` | HighC and LLVMC rendering, plus C++, Rust and Go spellings |
| `lib/backend/llvm` | MedIR-to-LLVM lowering |
| `lib/backend/codegen` | Code generation, PE/ELF/Mach-O patching and in-place rewriting |
| `lib/pass` | LLVM IR transformation, simplification and obfuscation passes |
| `lib/fast` | Fast decompilation value model and printer |
| `lib/sdk` | Public C ABI, sessions, queries, persistence and plugins; aggregates the engine into `libneverd` |
| `lib/support` | Shared helpers and SHA-256 |

<a id="types-symbols-and-libraries"></a>
<!-- i18n-section: types-symbols-and-libraries -->
### Types, symbols and libraries

| Directory | Responsibility |
|-----------|----------------|
| `lib/debug` | DWARF, PDB and linker-map debug information |
| `lib/types` | Local type library, PDB type import and type rendering |
| `lib/sigs` | Signature parsing, databases and matching |
| `lib/libc` | Call models for C library routines |

See the [local types boundary](architecture-details.md#local-types-boundary), [Microsoft Windows type libraries](microsoft-windows-types.md) and [reproducible type-library dates](type-generation-reproducibility.md).

<a id="analysis-and-proofs"></a>
<!-- i18n-section: analysis-and-proofs -->
### Analysis and proofs

| Directory | Responsibility |
|-----------|----------------|
| `lib/analysis/core` | Shared analysis, finite domains and proof orchestration |
| `lib/analysis/llvm` | LLVM import, scalar equivalence and loop recovery |
| `lib/analysis/arch` | ISA-specific recovery adapters; native interpreter recovery is implemented for x64 only |
| `lib/analysis/bytecode` | External bytecode validation and lowering, including JVM, Lua and Python |
| `lib/symbolic` | Symbolic execution, bounded path exploration and MBA simplification |
| `lib/solver` | Bit-vector encoding and SAT solving, including the optional Z3 backend |
| `lib/concolic` | Concolic branch flips with replay |
| `lib/safety` | Heap-lifetime audit and copy-overflow hunt |
| `lib/diff` | Structural binary comparison |

An inconclusive solver result never authorizes a rewrite. See [bitvector proof backends](solver.md).

<a id="execution-and-other-inputs"></a>
<!-- i18n-section: execution-and-other-inputs -->
### Execution and other inputs

| Directory | Responsibility |
|-----------|----------------|
| `lib/emulation` | Optional CPU execution and guest OS models |
| `lib/translate` | Experimental x86-64-to-AArch64 translation |
| `lib/modules` | Caller-declared runtime modules |
| `lib/unpack` | Recovery of packed executables |
| `lib/patch` | Interactive byte patches, assembly and export |
| `lib/evm` | EVM analysis and emission |
| `lib/sbf` | Solana SBF analysis and emission |
| `lib/dalvik` | Shared DEX decoding and bounded execution |
| `lib/model` | Offline model scanning |
| `lib/web` | Offline web artifact analysis |
| `lib/plugin` | Process-plugin host |
| `lib/tools` | Tool calls above the plugin host |

<a id="strict-lifting-contract"></a>
<!-- i18n-section: strict-lifting-contract -->
## Strict lifting contract

Decoders and lifters start in strict mode. If an instruction decodes but has no lifter, the lifter throws `UnliftedInstruction` with its address, mnemonic and operands. Never skip, guess or replace such an instruction with a `NOP`, and never catch the exception just to keep going. Illegal encodings fail decoding even with strict lifting off.

For inspection, `decompile --func` and the workbench keep a partial C view around a refused instruction and mark its address. An unknown length stops only that path. This view is not recompilable, and `--check-all`, whole-unit output and native lifting still report the refusal.

Function admission requires decoded instruction and control-flow evidence. Missing unwind metadata does not rule out an entry, and admitting code grants no authority to rewrite exceptions.

To fix a refusal:

1. Reproduce it with the smallest fixture for that architecture.
2. Add the semantics in `lib/lift/<ISA>`.
3. Check the LowIR shape in `unittests/lift`.
4. Add a Unicorn roundtrip in `unittests/semantic` when the instruction has observable behavior.

<a id="format-and-isa-ownership"></a>
<!-- i18n-section: format-and-isa-ownership -->
## Format and ISA ownership

Loading and rewriting live apart:

| Format | Loading and input relocations | Patching and output relocations |
|--------|-------------------------------|---------------------------------|
| PE/COFF | `lib/loader/COFF` | `lib/backend/codegen/COFF` |
| ELF | `lib/loader/ELF` | `lib/backend/codegen/ELF` |
| Mach-O | `lib/loader/MachO` | `lib/backend/codegen/MachO` |

Lifters live in `lib/lift/<ISA>` for X86, AArch64, ARM, MIPS, RISCV, PowerPC, SPARC, Xtensa, AVR, M68K and SPU, with declarations in `include/neverd/lift`. Target-specific LLVM emission is in `lib/backend/llvm/<ISA>` and code generation in `lib/backend/codegen/<ISA>`.

Put new target-specific rules for shared passes in per-target tables instead of inline architecture checks:

- ISA facts are `TargetRegInfo` traits in `lib/ir/<ISA>/TargetRegInfo<ISA>.cpp`.
- Calling-convention rules are `CallArgumentConvention` entries in `lib/ir/med/abi/<ISA>/MedCallConvention<Name>.cpp`, registered in `MedCallConvention.cpp`.
- Functions that never return are listed per runtime under `include/neverd/libc`.

Other targets have their own guides: [MIPS](mips.md), [RISC-V and PowerPC](riscv-powerpc.md), [SPARC](sparc.md), [Xtensa](xtensa.md), [AVR](avr.md), [Game Boy Advance](game-boy-advance.md), [16-bit NE](ne.md), [EVM](evm.md) and [Solana SBF](sbf.md). Managed and bytecode inputs also have their own guides: [Java artifact recovery](jvm-recovery.md), [Python artifact recovery](python-recovery.md), [Lua source recovery](lua-recovery.md), [WebAssembly](wasm.md) and [.NET assemblies](cil.md). Motorola 68000 contracts and the other instruction rules are in [architecture details](architecture-details.md#motorola-68000). See also [Cell SPU](architecture-details.md#cell-spu). User-facing explanations of instructions and IR operations are in the [instruction reference](instruction-reference.md) and the [IR reference](ir-reference.md). See the [x87 semantic contracts](x87-semantics.md) for query ownership and current limits.

<a id="support-and-test-depth"></a>
<!-- i18n-section: support-and-test-depth -->
## Support and test depth

Every cell of the README support matrix is implemented, but no cell has exhaustive coverage of every opcode, ABI edge case or toolchain. `unittests/semantic/probe/patchfull/PatchFullSubstRTTests.cpp` covers the rewrite backend for all 12 cells. Integration depth varies:

| Format | x86-64 | i386 | AArch64 | ARM32 |
|--------|--------|------|---------|-------|
| PE/COFF | Linked fixture | Backend grid | Linked fixture | Linked Thumb fixture |
| ELF | Linked fixture + roundtrip | Object pipeline + roundtrip | Linked fixture + roundtrip | Linked fixture + roundtrip |
| Mach-O | Linked fixture\* | PIC/no-PIC object pipeline\* | Linked fixture\* | Backend grid |

- **Linked fixture**: a linked executable goes through the loader, pipeline and patching.
- **Object pipeline**: a relocatable object goes through loading, every IR stage and decompilation, without linking or running a patched binary.
- **Backend grid**: representative IR goes through the rewrite code generator and is compared in Unicorn, without that format's loader.
- `*`: Mach-O fixtures need a host toolchain for the target. Modern macOS cannot link i386 executables, so i386 uses thin objects.

See the [testing guide](testing.md) for commands.

<a id="where-to-edit"></a>
<!-- i18n-section: where-to-edit -->
## Where to edit

| Change | Start here | Verify with |
|--------|------------|-------------|
| Add or fix an instruction | `lib/lift/<ISA>`; the public lifter header if dispatch changes | `unittests/lift` and a roundtrip in `unittests/semantic` |
| Add an `NdOp` | `include/neverd/ir/NdOps.h`, then every consumer of the operation | `NeverDLiftTests` and relevant `NeverDSemanticTests` cases |
| Change CFG or function discovery | `lib/ir/low`, `lib/loader/discovery`, `lib/pipeline/PipelineFuncDetect.cpp` | CFG and jump-table lift tests, focused transform suites |
| Add a PE input relocation or unwind rule | `lib/loader/COFF` | `COFFARMFormatTests` or a new loader fixture |
| Add a PE output relocation or patch rule | `lib/backend/codegen/COFF` | `PatchFormatTests`, `RewriteCodegenRTTests` and the PE backend grid |
| Change ELF or Mach-O behavior | `lib/loader/<Format>` or `lib/backend/codegen/<Format>` | Matching format tests and the rewrite grid |
| Change MedIR or ABI recovery | `lib/ir/med` | Calling-convention lift tests and cross-ISA roundtrips |
| Change structured control flow | `lib/ir/high` | `NeverDCFGLoopXformTests` and structured-C tests |
| Add an LLVM transform | `lib/pass/ir` and `include/neverd/pass/ir` | Focused transform suite, plus `NeverDPatchFullTests` if patch output changes |
| Add a C API operation | `include/neverd/sdk/NeverDCAPI.h` and `lib/sdk/capi/NeverDCAPI*.cpp`; `SessionImpl.h` only for state | SDK and CLI tests; keep `neverd_last_error` and allocation conventions |
| Add a CLI command | `tools/neverd/NeverDCLIOptions.cpp`, `NeverDCLI.h`, `tools/neverd/cmd/NeverDCmd*.cpp` and dispatch in `neverd.cpp` | `unittests/semantic/common/CLIEndToEndTests.cpp`, `tools/neverd/tests/unified_cli_test.py` |
| Change memory-safety analysis | `lib/safety`, `include/neverd/safety`, `include/neverd/sdk/NeverDCAPISafety.h` | `NeverDSafetyTests` and `NeverDSafetyIntegrationTests` |
| Add a semantic regression | A focused file in `unittests/semantic`, registered in `unittests/semantic/CMakeLists.txt` | Build its test binary, then run `ctest -R` |

Keep edits narrow. Do not touch unrelated loaders, lifters or backends only for uniformity.

<a id="directory-layout"></a>
<!-- i18n-section: directory-layout -->
## Directory layout

- Put architecture-specific implementation under its component in `X86/`, `ARM/` or `AArch64/`. `X86/` covers i386, x64 and x87. Keep shared dispatchers and interfaces at the component level.
- The C renderer keeps architecture helpers in `render/<architecture>/` and shared interfaces in `render/HighC/` and `render/LLVMC/`.
- Execution, analysis and unpacking code uses `arch/<target>/`.
- Group format code by ELF, COFF and Mach-O, including format-owned encodings and unwind records.
- Put architecture-specific tests in `x86/`, `x86_64/`, `x86_32/`, `arm32/` or `aarch64/`.

Moving files does not change component targets, exported symbols or instruction semantics.

<a id="source-and-object-replacement"></a>
<!-- i18n-section: source-and-object-replacement -->
## Source and object replacement

`SourcePatchCompiler` owns compiler identity and artifact selection. `validateSourcePatchTarget` admits source and supplied IR, and `bindSourcePatch` authenticates IR entry mappings. `PatchObject` owns native sections, relocations and FDE ranges. `COFFSourceImage` installs compiler-produced PE output. Both paths publish through the `publishSourcePatch` transaction. See [source patches](source-patching.md) and, for SEH and C++ unwinding, [Windows exception reconstruction](windows-exception-reconstruction.md).

<a id="cpu-execution"></a>
<!-- i18n-section: cpu-execution -->
## CPU execution

`lib/emulation` runs guest code independently of any guest OS. Build it alone with `NEVERD_ENABLE_CPU_EMULATION`, or with `NEVERD_ENABLE_DRIVER_EMULATION` to add the x64 Windows driver environment.

| Directory | Responsibility |
|-----------|----------------|
| `core/` | Memory, faults, registers and shared execution rules |
| `arch/` | x64 and ARM64 state, instruction admission and page tables |
| `backends/` | Unicorn, KVM (Linux), WHP (Windows) and HVF (macOS) |
| `abi/` | Guest calling conventions |
| `runtime/` | CPU sessions and workload budgets |
| `os/` | Windows, Linux, Android and Darwin models |

For checked contracts, `auto` picks the host's hardware backend when the ISA matches and Unicorn otherwise. Unavailable hardware is an error, and execution never switches backends after an effect. Linux ARM64 KVM and Windows ARM64 WHP still have validation gaps.

See [CPU execution](cpu-execution.md), [emulation](emulation.md), [process emulation](process-emulation.md), [Darwin emulation](darwin-emulation.md), [macOS HVF](macos-hvf.md) and [driver emulation](driver-emulation.md). See also [remote debugging](remote-debugging.md), [Android native emulation](android-native-emulation.md), [released Android GKI kernels](android-gki-kernels.md), [Linux and Android kernel images and modules](linux-kernel.md), [runtime modules](runtime-modules.md), [unpacking](unpack.md), [driver scheduling](driver-scheduling.md) and [offline QEMU save inspection](qemu-save-snapshot.md).
