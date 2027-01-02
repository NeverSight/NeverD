**Languages**: [English](README.md) | [简体中文](docs/zh-CN/project.md) | [繁體中文](docs/zh-TW/project.md) | [日本語](docs/ja/project.md) | [한국어](docs/ko/project.md) | [Français](docs/fr/project.md) | [Deutsch](docs/de/project.md) | [Español](docs/es/project.md) | [Italiano](docs/it/project.md) | [Русский](docs/ru/project.md) | [العربية](docs/ar/project.md)

<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/neverd-logo-dark.svg">
  <img src="docs/assets/neverd-logo-light.svg" width="72" alt="NeverD">
</picture>

# NeverD

**The AI-friendly binary analysis & decompilation engine — 1:1 lift, built on LLVM**

PE · ELF · Mach-O · EVM · Solana SBF &nbsp;|&nbsp; x86-64 · i386 · AArch64 · ARM32 · EVM256 · SBF &nbsp;|&nbsp; C + Python SDKs

[![AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/Standard-C%2B%2B20-brightgreen.svg)](#building)
![Platform](https://img.shields.io/badge/Platform-macOS%20%7C%20Linux%20%7C%20Windows-informational.svg)
[![SDK](https://img.shields.io/badge/SDK-C%20%2B%20Python-orange.svg)](#sdk-and-plugins)

[Documentation](docs/README.md) · [Android](docs/android.md) · [iOS](docs/ios.md) · [Roadmap](docs/roadmap.md) · [Contributing](CONTRIBUTING.md)

</div>

---

<!-- i18n-section: acceptable-use -->

## Acceptable use

AI-assisted reverse engineering can now reconstruct client protections well enough to publish a reproducible break, which leaves the maintainers of those clients a harder defense. To protect the client-security ecosystem, do not use NeverD to publish methods, code or write-ups that break, disable or destroy client protections.

For security work, use NeverD only to analyze malware or Claude Code. Do not use it to break into a system, disrupt or destroy a service, steal data or credentials, or otherwise harm network security. You must follow the laws that apply to you and bear the consequences of misuse; the authors and contributors do not.

NeverD is released under the [GNU AGPL version 3](LICENSE). This notice does not change that license, including its warranty disclaimer and limit on liability.

<!-- i18n-section: overview -->

## Overview

NeverD is a native and smart-contract analysis and decompilation engine built on **1:1 instruction-level lifting**: semantics are hand-written, so every supported instruction keeps its observable behavior in the output. It loads **PE**, **ELF**, **Mach-O**, legacy **EVM** bytecode and Solana **SBF** programs, and produces **LLVM IR**, **C**, **Rust** for SBF, **Solidity** for EVM or, on native targets, a **rewritten binary**. Native code is decoded with [Capstone](https://www.capstone-engine.org/); EVM and SBF use dedicated, version-aware decoders and staged IR.

- **Fails loudly** — strict mode is on by default: an instruction without a lifter throws `UnliftedInstruction`; it is never skipped, guessed or silently turned into a `NOP`.
- **One pipeline, several exits** — `lift` → LLVM IR · `decompile` → C / Solidity / Rust · `patch` → rewritten PE / ELF / Mach-O (section trampolines or in-place overwrite).
- **Built for AI and integrators** — the CLI, integrators and agents share one engine, **`libneverd`**, through a pure C API with deterministic errors and structured C, LLVM IR and JSON output. None of them links Capstone, LLVM or internal C++ directly.
- **Analysis toolkit** — debug info, signatures, plugins and optional obfuscation passes.
- **Guest execution** — bounded processes, Android native libraries, [Linux and Android kernel functions and modules](docs/linux-kernel.md) and x64 Windows drivers run on Unicorn (x64/ARM64 software execution) or, on matching hosts, KVM (Linux), WHP (Windows) or HVF (macOS). See [CPU execution and guest workloads](docs/emulation.md).

<!-- i18n-section: supported-targets -->

## Supported targets

| | **x86-64** | **i386** | **AArch64** | **ARM32** |
|---|:---:|:---:|:---:|:---:|
| **PE** (Windows) | ✓ | ✓ | ✓ | ✓ |
| **ELF** (Linux / Android) | ✓ | ✓ | ✓ | ✓ |
| **Mach-O** (macOS / iOS) | ✓ | ✓ | ✓ | ✓ |

Every cell is implemented, though integration depth differs; see the [architecture coverage matrix](docs/architecture.md#support-and-test-depth). Mach-O i386 uses thin relocatable objects because modern macOS cannot link historical i386 executables. A static library (`.a` or `.lib`) loads one object member at a time, chosen with `--archive-member`. PlayStation Vita programs and libraries that are not encrypted (SELF or ELF) load as ARM32 code, and the system functions they import get their published names.

The other targets each have their own guide:

| Target | Scope | Guide |
|--------|-------|-------|
| **MIPS** ELF | Disassembly, CFG recovery, C and LLVM output. Admitted functions recompile to relocatable ELF, and `neverd patch --relink` rebuilds fixed-address executables, PIEs and shared libraries. PlayStation 2 R5900 files (EABI, n32 and o32) decompile with their integer core, the Emotion Engine's multiplies and 128-bit loads and stores. | [MIPS](docs/mips.md) |
| **RISC-V** ELF, UEFI PE, ESP app image | Experimental. ELF supports little-endian RV32 (ILP32, ILP32D) and RV64 (LP64, LP64D) with M, A, C and selected Zba, Zbb, Zbs, Zbkb, Zcb, Zicond, Zicntr, Zihpm and Zicsr features. Linked RV32 and RV64 EFI images use the integer ABI with M, A, C and Zicsr. ESP32-C2, ESP32-C3, ESP32-C6 and ESP32-H2 app images load as RV32IMC or RV32IMAC under the integer ABI. | [RISC-V and PowerPC](docs/riscv-powerpc.md) |
| **PowerPC** ELF, Wii U module | Experimental. PPC32 System V and PPC64 ELFv1 / ELFv2, big- and little-endian: a scalar integer subset, PPC32 scalar floating point, POWER10 prefixed instructions and part of VMX. Wii U programs and libraries (RPX, RPL) load as PPC32. | [RISC-V and PowerPC](docs/riscv-powerpc.md) |
| **SPARC** ELF | Experimental. SPARC32 (V8, V8+) and SPARC64 (V9), big-endian: an integer subset with delay slots, register windows, PLT imports and GCC’s position-independent code. | [SPARC](docs/sparc.md) |
| **Xtensa** ELF, ESP app image | Experimental. Little-endian ESP32 and ESP8266 code under the windowed and CALL0 ABIs, and ESP32, ESP32-S2 and ESP32-S3 app images: register windows, literal pools, zero-overhead loops, single-precision floating point, atomics and the processor's own registers. | [Xtensa](docs/xtensa.md) |
| **AVR** ELF | Experimental. 8-bit AVR microcontroller executables for the avr2 to avr6 cores, as avr-gcc and Clang link them: 16-bit register-pair operations, the stack frame, flags, skips and program memory. | [AVR](docs/avr.md) |
| **Game Boy Advance** cartridge | Experimental header detection, ROM mapping and reachable ARM/Thumb code analysis. | [Cartridge analysis](docs/game-boy-advance.md) |
| **Motorola 68000** ELF and flat binaries | Experimental integer lifting and C output for big-endian objects, static executables and linear Mega Drive cartridges. Flat images also support explicit 68010 and 68020 selection. | [68000 analysis](docs/architecture-details.md#motorola-68000) |
| **Cell SPU** ELF | Experimental support for static big-endian ELF32 images in local storage. C output covers integer and floating-point operations. Device access requires external helpers. | [Cell SPU](docs/architecture-details.md#cell-spu) |
| **EVM** | All 150 assigned opcodes through Fusaka → LLVM `i256`, C23 `_BitInt(256)` and Solidity. | [EVM](docs/evm.md) |
| **Solana SBF** | v0–v4 ELF programs → LLVM, portable C11 and safe Rust. | [Solana SBF](docs/sbf.md) |
| **Android / iOS** | Experimental `neverd mobile`: APK, DEX and smali → Java; IPA, `.app` and Mach-O → C, Objective-C and Swift; JSON reports. | [Overview](docs/mobile.md), [Android](docs/android.md), [iOS](docs/ios.md) |

RISC-V, PowerPC, SPARC, Xtensa and AVR support strict lifting, CFG recovery, structured C and LLVM output; native rewriting is not available for them yet.

<!-- i18n-section: how-it-works -->

## How it works

```text
Binary (PE / ELF / Mach-O)
  → Loader + DebugInfo
  → Capstone decode
  → LowIR     architecture-neutral NdOps · CFG
  → MedIR     types · ABI · calls · memory · SSA
       │
       ├─ lift        MedIR → LLVM IR
       ├─ decompile   MedIR → HighIR → C
       │              MedIR → LLVM IR → opt → C   (--llvm)
       └─ patch       MedIR → LLVM IR → codegen → binary

EVM (raw / hex / compiler artifact)
  → runtime normalization + hardfork-aware decode
  → EVM LowIR → EVM stack-SSA MedIR → recovered EVM HighIR
       ├─ lift        → verified LLVM i256/i512
       └─ decompile   → C23 _BitInt(256) or Solidity reconstruction

Solana SBF ELF (v0-v4)
  → version-aware legacy/strict loader + verifier
  → SBF LowIR → normalized MedIR → recovered SBF HighIR
       ├─ lift        → verified LLVM i64 runtime ABI
       └─ decompile   → portable C11 or safe stable Rust
```

| Stage | Role |
|-------|------|
| **LowIR** | ~80 `NdOp` opcodes + CFG |
| **MedIR** | Types, calling conventions, memory model, SSA |
| **HighIR** | Structured control flow (`if` / `while` / `for`) |
| **LLVM** | Optimize, emit C, or generate machine code |

<!-- i18n-section: quick-start -->

## Quick start

```bash
# Build (the first build also compiles the LLVM fork; see Building)
git submodule update --init --recursive
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build

# Lift, decompile, patch
./build/bin/neverd lift -o out.ll binary
./build/bin/neverd decompile -o out.c binary
./build/bin/neverd patch --hello -o patched binary

# EVM, Solana SBF, Android
./build/bin/neverd decompile --language=solidity contract.evm -o contract.sol
./build/bin/neverd decompile --language=rust program.so -o program.rs
./build/bin/neverd mobile app.apk -o recovered-android

# Inspect
./build/bin/neverd info binary
./build/bin/neverd funcs binary
./build/bin/neverd disasm --func 0x401000 binary
```

<!-- i18n-section: cli-install -->

## CLI Installation & Update

Install or update the standalone CLI on Linux or macOS:

```bash
curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh
```

Install or update the standalone CLI on Windows PowerShell:

```bash
irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
```

Windows CLI and desktop ZIPs contain `bin/` at the archive root. For a manual install, extract the entire ZIP into an empty folder dedicated to NeverD. Updates replace that folder.

The default channel is nightly. Pin a channel or a published tag with `NEVERD_CHANNEL=stable` or `NEVERD_VERSION=v3389.0.1`. After install, `neverd update` downloads the matching CLI archive for this install.

The CLI package also includes the Harness terminal workspace and the runtime it needs. Run `neverd-harness-tui` or its short alias `ndh-tui` to open it.

Starting with nightly `v3389.0.1-nightly.20270101`, the standalone macOS CLI is signed with Developer ID and notarized by Apple. The `curl ... | sh` installer uses `neverd-<version>-cli-macos-arm64.tar.xz`, and `neverd-<version>-cli-macos-arm64.zip` is available for manual download. Installations with `curl ... | sh` work directly. If you download the ZIP manually in a browser, you no longer need to run `xattr`: macOS verifies the notarization online on first run.

CLI packages do not bundle the signature database on any platform; it is downloaded on demand.

**Using an AI assistant:** Paste the path printed after `AI skill:` into a prompt like this:

> Read `<path-to-SKILL.md>` and show me how to identify a binary’s format and architecture with NeverD.

If you unpacked the archive manually, use `bin/skills/neverd-cli/SKILL.md` under the extracted directory. Keep `references/` next to the file. The installer does not register the skill or change your assistant’s settings.

An interactive `neverd update` prints the same path to stderr after the portable install is replaced. If an older CLI performed the update, the first interactive text command shows the path once, provided the matching CLI archive is still in the update cache. JSON output, redirected streams, CI and unattended updates (`--yes` or `--apply`) neither show nor consume this reminder.

<!-- i18n-section: building -->

## Building

**Requirements:** CMake ≥ 3.20 · Ninja · a C++20 compiler · Git submodules (including the LLVM fork and Capstone)

The first build compiles the LLVM submodule together with NeverD and often takes 30–60 minutes. Later builds are incremental. The presets in `CMakePresets.json` are `release`, `relwithdebinfo` and `debug`.

| Output | Description |
|--------|-------------|
| `build/bin/neverd` | Unified CLI |
| `build/bin/libneverd.*` | Engine shared library |
| `build/bin/sdk/` | Canonical C SDK include root; keep the `neverd/sdk/` hierarchy, as in `<neverd/sdk/NeverDCAPI.h>` |
| `build/bin/sdk/python/` | Typed Python plugin package and examples |
| `build/bin/signature/` | Bundled signature libraries |
| `build/bin/skills/neverd-cli/SKILL.md` | Offline CLI skill and local references |

Run the tests with:

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --target check-neverd
```

`check-neverd` runs every test; `check-neverd-semantic` runs only the Unicorn semantic roundtrips. [Testing NeverD](docs/testing.md) covers focused targets, CTest labels, fixture requirements and the cross-format rewrite grid.

| CMake option | Default | Description |
|--------------|---------|-------------|
| `NEVERD_BUILD_SHARED` | `ON` | Build `libneverd` |
| `NEVERD_ENABLE_PYTHON_PLUGINS` | `ON` | Embed CPython 3.10+ plugin support |
| `NEVERD_BUILD_PLUGINS` | `OFF` | Build the example plugins |
| `BUILD_TESTING` | `OFF` | Build the unit tests |
| `NEVERD_ENABLE_SEMANTIC_TESTS` | `ON` | Unicorn-dependent semantic tests (when `BUILD_TESTING=ON`) |

If Gatekeeper blocks a self-compiled macOS build because of quarantine, run `xattr -dr com.apple.quarantine <path>` on that build before launching it.

<!-- i18n-section: desktop-workbench -->

## Desktop workbench

The optional [desktop workbench](docs/gui.md) follows the classic interactive-disassembler layout and shortcuts, with disassembly, graph, pseudocode, IR, hex and list views, a Visual Studio Code-style theme, 11 UI languages and `.nddb` project databases. Analysis runs in a separate Qt-free worker, so CLI-only builds stay independent. The [qualification record](docs/gui-qualification.md) lists supported workflows and the platform validation still required before release.

![NeverD desktop workbench in the dark theme: function list, AArch64 disassembly, pseudocode and Output window](docs/assets/neverd-workbench.jpg)

**Desktop installation.** Download the desktop packages from [GitHub Releases](https://github.com/NeverSight/NeverD/releases). Starting with nightly `v3389.0.1-nightly.20270101`, macOS has two desktop packages:

- **Signed and notarized (recommended):** `neverd-<version>-macos-arm64.pkg` is signed with Developer ID and notarized by Apple. Install it directly, with no Gatekeeper warning and no `xattr` step. It does not include the large signature database. The first time you apply signatures, the desktop workbench offers to download the database from GitHub into `~/Library/Application Support/NeverD/signature`; this requires an internet connection. If `NEVERD_SIGNATURE_DIR` is set to a directory containing an existing signature database, NeverD can read it from there instead.
- **Unsigned:** `neverd-<version>-macos-arm64.tar.xz` is not signed but includes the signature database, so it works offline. Before launching it for the first time, run `xattr -dr com.apple.quarantine <path>`.

On Linux and Windows, the full desktop packages continue to include the signature database.

**Windows installation.** Choose `<arch>` = `x64` or `arm64` to match your computer. Both desktop packages include the signature database.

- **Installer (recommended):** Run `neverd-<version>-windows-<arch>-setup.exe`. By default, it asks for administrator permission and installs for all users in `%ProgramFiles%\NeverD`. You can instead install only for the current user in `%LOCALAPPDATA%\Programs\NeverD`. It creates Start menu shortcuts for NeverD and NeverD Harness and, by default, desktop shortcuts and a PATH entry for the command-line tools. The built-in updater upgrades installed copies automatically using the newer setup package; running a newer installer also upgrades in place. To uninstall, use Windows Settings → Apps; user data in AppData is preserved.
- **Portable ZIP:** Extract the entire `neverd-<version>-windows-<arch>.zip` into an empty folder and run `bin\neverd-gui.exe` or `bin\neverd-harness-gui.exe`. The ZIP does not create shortcuts.
- **PowerShell CLI:** Install only the standalone command-line tools, including the terminal workspace, with `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

The Windows packages are currently unsigned. When you first run an installer downloaded in a browser, Windows SmartScreen may show an unknown-publisher warning. Select **More info → Run anyway** once. The installed applications do not show this warning again. Installing the CLI with the PowerShell command does not trigger SmartScreen.

<!-- i18n-section: cli -->

## CLI

`neverd --version` prints the NeverD version and the LLVM version used to build it.

Use [Object Inspector](docs/object-inspector.md) to inspect stored artifact fields with `neverd objdump` or preview and export a structured copy with `neverd objedit`.

```text
neverd <command> [options] <binary>
```

`neverd --help` lists every command, and `neverd <command> --help` its options.
`neverd --check-update` reports the current release and whether a newer one is
available. `neverd update` downloads and verifies that release for this install.

<!-- i18n-section: pipeline -->

### Pipeline

| Command | Output | Description |
|---------|--------|-------------|
| `lift` | `.ll` | Lift to LLVM IR |
| `decompile` | `.c` / `.sol` / `.rs` | C, EVM Solidity or SBF Rust, selected with `--language` |
| `decompile --check-all` | counts | Default C for every loaded function; each body is dropped once checked |
| `decompile --llvm` | `.c` | Via LLVM IR and the optimizer |
| `decompile --stack-layout` | `.c` | Show the full stack layout instead of compact locals in C text, also with `--llvm` |
| `decompile --func ADDR --stack-offset-names` | `.c` | Name standalone locals by [entry-SP offset](docs/gui-stack-frame.md), e.g. `local_C` at SP − 12 |
| `decompile --devirtualize` | `.c` + optional JSON | Experimental x64 interpreter recovery; needs `--func`; see the [contract and examples](docs/interpreter-recovery.md) |
| `fast-decompile` | `.c` | Fast pseudocode for reading; not recompilable |
| `decompile --inline-asm` | text / JSON | Read-only listing inside the function signature; `--asm-syntax=auto|intel|att` on x86; `--language=c` forces C |
| `wasm` | `.c` / JSON | [WebAssembly binary modules](docs/wasm.md) |
| `cil` | `.c` / JSON | [Managed .NET assemblies](docs/cil.md) |
| `bytecode` / `bytecode-observe` | `.c` / JSON | [External decoder profiles and bounded observations](docs/bytecode-profiles.md) |
| `web` | JSON | [Offline JavaScript, source maps, archives and packages](docs/web-analysis.md) |
| `java` | Java / JVM IR / bytecode / JSON | [Class files and multi-release JARs](docs/jvm-recovery.md) |
| `python` | `.py` / JSON / native components | [CPython and PyInstaller artifact recovery](docs/python-recovery.md) |
| `lua` | `.lua` / `.luau` / JSON | [Lua, LuaJIT and Luau source recovery](docs/lua-recovery.md) |
| `mobile` | `.java` / `.c` / `.m` / `.swift` + JSON | Experimental: [Android](docs/android.md), [iOS](docs/ios.md) |
| `patch` | binary | Rewrite machine code |
| `patch-bytes` | binary | Preview, apply, revert or export in-place byte patches |
| `ne` | listing / C | [16-bit NE modules](docs/ne.md) |
| `unpack` | binary | [Unpacking packed executables](docs/unpack.md) |

For inspection, `decompile --func` (default C) and the workbench's C and
LLVM-to-C pages keep a partial view when an instruction prevents a full lift.
It shows instruction-local pseudocode and marks the refused sites with inline
assembly and their addresses. An unknown length stops that path, not other
known blocks. This listing is not recompilable C. `--check-all`, whole-unit
output and native lifting still report the original refusal.

```bash
# Pseudocode in the program's own language (C++, Rust, Go or C)
neverd decompile --language=source -o out.rs rust-binary
neverd decompile --language=cpp -o out.cpp cpp-binary
neverd decompile --language=go --func main.main go-binary

# Optional transformations for one native function (ordinary HighC skips them)
neverd decompile --func main --symbolic-simplify -o enhanced.c binary
neverd decompile --func main --llvm --llvm-opt=O3 -o optimized.c binary
neverd decompile --func main --llvm --llvm-opt=custom \
  --llvm-passes=instcombine,early-cse,simplifycfg,dce -o cleaned.c binary

# Read-only native instructions inside the function signature
neverd decompile --func main --inline-asm --asm-syntax=intel -o main.asm binary

# Interpreter recovery
neverd decompile program --func vm_entry --devirtualize --vm-control=r10 \
  --recovery-report recovery.json -o recovered.c
```

```bash
neverd patch --hello -o patched binary
neverd patch --from-ir repl.ll -o patched binary
neverd patch --from-source repl.c --entry replacement --func 0x401000 -o patched binary
neverd patch --mode inplace -o patched binary
neverd patch --subst --flatten --mba -o patched binary
```

Source patches can use Clang, NeverC ordinary mode or GCC through the [verified source/object profiles](docs/source-patching.md). Native objects keep the producer's machine code; compiler/runtime compatibility and exception propagation are checked per profile.

For a 32-bit ARM binary that omits a function's ARM/Thumb mode, assert the entry mode before decompiling. Repeat the option for other entries, using `:arm` where appropriate:

```bash
neverd decompile --arm-function-mode=0xADDRESS:thumb -o output.c binary
```

An assertion that conflicts with verified binary metadata fails loading; a valid one affects only its own entry. The C API exposes the same pre-load setting as `neverd_session_set_arm_function_mode()`.

<!-- i18n-section: analysis -->

### Analysis

| Command | Purpose |
|---------|---------|
| `info` / `dashboard` / `headers` | Metadata and overview |
| `funcs` | Discovered functions |
| `identify` | Ways NeverD can load a file, as the load dialog does |
| `disasm` | Disassemble a function by name or address with `--func`; add `--instruction` and a hexadecimal address to inspect its recovered LowIR |
| `objdump` / `objedit` | [Object Inspector](docs/object-inspector.md) |
| `isa` | [Explain machine instructions in the 11 interface languages](docs/instruction-reference.md) |
| `ir` | [Explain LowIR and MedIR operations in the 11 interface languages](docs/ir-reference.md) |
| `sym-explore` | Bounded native LowIR path exploration (`--func`; JSON output) |
| `concolic` | Replay-verified LowIR conditional-branch seeds |
| `simplify` | [Simplify a bitvector expression](docs/solver.md) |
| `optimize-ir` | Optimize textual LLVM IR transactionally |
| `scan --gguf` | [Inspect local models, compare tensors and verify a separate GGUF rebuild](docs/model-scan.md) |
| `scan` | [Check object lifetime, initialization, bounds and format strings (JSON)](docs/memory-safety-scan.md) |
| `hex` | Hex dump at an address |
| `cfg` / `callgraph` | CFG / call graph (JSON; DOT or SVG optional) |
| `paths` | Call paths between functions through waypoints |
| `calltree` | Callers and callees of a function, to a chosen depth |
| `xrefs` | Cross-references |
| `switches` | Switch jump tables from whole-program analysis |
| `types` | Local types, layout and source rendering |
| `items` | Define or list data items |
| `operands` | Show operand numbers in a chosen base, or list those formats |
| `function-edits` | Create, delete or list function edits |
| `analysis-sections` | [List, add or remove analysis image sections](docs/analysis-sections.md) |
| `strings` / `search` | Strings / byte or text search |
| `imports` / `exports` / `symbols` / `relocs` | Tables |
| `segments` / `sections` / `entrypoints` | Layout |
| `diff` | Compare two binaries (`-a` / `-b`) |
| `lineage` | [Trace functions across retained binary comparisons](docs/binary-diff-lineage.md) |
| `bench` | Benchmark harness (JSON timings) |
| `sigmaker` / `sigmaker --verify` | `.pat` generator from static libraries |
| `emulate` | [Guest process emulation](docs/process-emulation.md) |
| `emulate-driver` | [Windows driver emulation](docs/driver-emulation.md) |
| `execution` | [Control one persistent workload with JSON lines](docs/runtime-modules.md) |
| `cpu-capabilities` | [Query CPU configuration, capabilities and backends](docs/cpu-execution.md) |
| `x87-capabilities` | [Report scoped x87 semantic capabilities](docs/x87-semantics.md) |
| `translate-object` | [Compile a bounded x86-64 subset to an audited AArch64 object](docs/architecture-details.md) |
| `debug` | [Remote debugging](docs/remote-debugging.md) |
| `sigs` | Signature patterns (`--auto`) |
| `modules` | Inspect or validate explicit runtime module resources |
| `rename` / `annotate` / `bookmarks` | Session markup |
| `export` | Export results |
| `arch` | [Disassemble a file, show its CFG or generate pseudocode with a Python processor plugin (Tiny8 and Zenella examples)](docs/architecture-plugins.md) |
| `plugins` | List or run plugins |
| `setup-git` / `merge-project` | Set up git sharing and three-way merge for NeverD projects |

Most analysis commands accept `--json`. `sigs --auto` picks the bundled signature set that matches the format, architecture and bitness (see [signature selection](docs/signature-selection.md)). `sigs --fetch` installs it in `signature/` beside the program (beside the `.app` on macOS). Only certificate-signed macOS releases install into Application Support. `sigs --fetch` shows the download size and asks for confirmation on a terminal; pass `--yes` to download without asking, which is required when standard input is not a terminal. Large parsed libraries are cached under the user cache directory; `NEVERD_SIGNATURE_CACHE` names another directory, or `off` disables the cache.

<!-- i18n-section: sdk-and-plugins -->

## SDK and plugins

Integrators use the **pure C API** of `libneverd`:

| Header | Role |
|--------|------|
| `NeverDCAPI.h` | Session, lift, decompile, patch, IR / CFG, annotations |
| `NeverDPlugin.h` | Dynamic-library plugin ABI |

```c
neverd_session_t s = neverd_session_create();
neverd_session_load(s, "binary.exe");
neverd_session_analyze(s);

const char *c = neverd_decompile(s, 0x401000);
neverd_free_string(c);
neverd_session_destroy(s);
```

For EVM, `neverd_decompile_all_ex(..., NEVERD_OUTPUT_SOLIDITY, ...)` selects Solidity explicitly; the legacy `neverd_decompile_all` still emits C. See the [EVM C API examples](docs/evm.md#c-api).

Native shared libraries and Python `.py` files share one plugin lifecycle and are discovered in `<neverd-dir>/plugins`, `~/.neverd/plugins` and `$NEVERD_PLUGIN_PATH`. Build the native example with `-DNEVERD_BUILD_PLUGINS=ON`; the [native plugin guide](docs/plugins.md) covers the descriptor, callbacks, build steps and ABI rules. Python support is on by default and can be removed with `-DNEVERD_ENABLE_PYTHON_PLUGINS=OFF`; the [Python plugin guide](docs/python-plugins.md) covers its typed SDK and package workflow.

Register local stdio MCP servers and process plugins once in the
[Harness Tool Center](docs/harness-tools.md). Grant access to Harness and
external clients separately. Each client needs only one entry for the MCP
gateway.

<!-- i18n-section: contributing -->

## Contributing

Development is integrated on the **`dev`** branch. [CONTRIBUTING.md](CONTRIBUTING.md) covers setup, Release versus Debug builds, style, targeted tests and pull-request expectations. The [architecture](docs/architecture.md), [architecture details](docs/architecture-details.md), [implementation principles](docs/development-principles.md), [testing](docs/testing.md) and [testing details](docs/testing-details.md) guides map common changes to the code and test suites that own them.

<!-- i18n-section: license -->

## License

NeverD is licensed under the [GNU AGPL version 3 only](LICENSE). When you redistribute covered code or adaptations, including AI/LLM-assisted reuse and LLVM-based code transformations, retain its copyright, license and warranty notices and the project attribution and source in [NOTICE](NOTICE). [Attribution and citation](ATTRIBUTION.md) describes the requirements, scope and examples; for traceable references, cite the source file and the exact version or commit. [CITATION.cff](CITATION.cff) provides software citation metadata, but citation does not replace license compliance.

LLVM components keep their Apache-2.0 WITH LLVM-exception license, and Capstone and the other [third-party sources](third_party/README.md) keep their own licenses.
