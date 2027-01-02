**Languages**: [English](README.md) | [简体中文](zh-CN/README.md) | [繁體中文](zh-TW/README.md) | [日本語](ja/README.md) | [한국어](ko/README.md) | [Français](fr/README.md) | [Deutsch](de/README.md) | [Español](es/README.md) | [Italiano](it/README.md) | [Русский](ru/README.md) | [العربية](ar/README.md)

[← NeverD project](../README.md)

# NeverD Documentation

Project overview and build/CLI notes live in the repository README. Contributor-facing design and test references are indexed here.

Install or update the standalone CLI on Linux or macOS with `curl -fsSL https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.sh | sh`. On Windows PowerShell use `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`. Pin `NEVERD_CHANNEL=stable` or `NEVERD_VERSION=v3389.0.1`, then run `neverd update`. Starting with nightly `v3389.0.1-nightly.20270101`, the standalone macOS CLI is signed with Developer ID and notarized by Apple. The `curl ... | sh` installer uses `neverd-<version>-cli-macos-arm64.tar.xz`, and `neverd-<version>-cli-macos-arm64.zip` is available for manual download. Installations with `curl ... | sh` work directly, and a ZIP downloaded manually in a browser no longer needs `xattr`, because macOS verifies the notarization online on first run. CLI packages do not bundle the signature database on any platform; it is downloaded on demand. The CLI package also includes the Harness terminal workspace and the runtime it needs. Run `neverd-harness-tui` or its short alias `ndh-tui` to open it.

**Desktop installation.** Download the desktop packages from [GitHub Releases](https://github.com/NeverSight/NeverD/releases). Starting with nightly `v3389.0.1-nightly.20270101`, macOS has two desktop packages:

- **Signed and notarized (recommended):** `neverd-<version>-macos-arm64.pkg` is signed with Developer ID and notarized by Apple. Install it directly, with no Gatekeeper warning and no `xattr` step. It does not include the large signature database. The first time you apply signatures, the desktop workbench offers to download the database from GitHub into `~/Library/Application Support/NeverD/signature`; this requires an internet connection. If `NEVERD_SIGNATURE_DIR` is set to a directory containing an existing signature database, NeverD can read it from there instead.
- **Unsigned:** `neverd-<version>-macos-arm64.tar.xz` is not signed but includes the signature database, so it works offline. Before launching it for the first time, run `xattr -dr com.apple.quarantine <path>`.

On Linux and Windows, the full desktop packages continue to include the signature database.

**Windows installation.** Choose `<arch>` = `x64` or `arm64` to match your computer. Both desktop packages include the signature database.

- **Installer (recommended):** Run `neverd-<version>-windows-<arch>-setup.exe`. By default, it asks for administrator permission and installs for all users in `%ProgramFiles%\NeverD`. You can instead install only for the current user in `%LOCALAPPDATA%\Programs\NeverD`. It creates Start menu shortcuts for NeverD and NeverD Harness and, by default, desktop shortcuts and a PATH entry for the command-line tools. The built-in updater upgrades installed copies automatically using the newer setup package; running a newer installer also upgrades in place. To uninstall, use Windows Settings → Apps; user data in AppData is preserved.
- **Portable ZIP:** Extract the entire `neverd-<version>-windows-<arch>.zip` into an empty folder and run `bin\neverd-gui.exe` or `bin\neverd-harness-gui.exe`. The ZIP does not create shortcuts.
- **PowerShell CLI:** Install only the standalone command-line tools, including the terminal workspace, with `irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex`.

The Windows packages are currently unsigned. When you first run an installer downloaded in a browser, Windows SmartScreen may show an unknown-publisher warning. Select **More info → Run anyway** once. The installed applications do not show this warning again. Installing the CLI with the PowerShell command does not trigger SmartScreen.

**Mobile support (experimental CLI):** `neverd mobile` supports [Android](android.md) APK, DEX, and smali inputs for Java recovery, and [iOS](ios.md) IPA, `.app`, and Mach-O inputs for native C and supported Objective-C/Swift source recovery. JSON reports describe recovery results and coverage. Start with the [mobile overview](mobile.md), then use the platform guides for commands and limitations.

English guides live directly in `docs/`. Translations are grouped in language
directories: `ar/`, `de/`, `es/`, `fr/`, `it/`, `ja/`, `ko/`, `ru/`, `zh-CN/`,
and `zh-TW/`. Each language directory contains a `README.md` documentation index,
a `project.md` project overview, topic guides, `CONTRIBUTING.md`, `ATTRIBUTION.md`,
and `roadmap.md`. Shared images remain in `assets/`.

| Document | Description |
|----------|-------------|
| [README (English)](../README.md) | Overview, quick start, build, SDK, CLI |
| [Contributing](../CONTRIBUTING.md) | Development setup, build profiles, workflow, style, and PR expectations |
| [Architecture](architecture.md) | IR routes, component boundaries, strict lifting, support depth, and where to edit |
| [Architecture details](architecture-details.md) | Instruction, format and backend contracts behind the architecture guide |
| [Implementation principles](development-principles.md) | Validation, error ownership and speculative defenses for implementation and review |
| [Instruction reference](instruction-reference.md) | Local, model-free explanations of machine instructions in the 11 interface languages |
| [IR reference](ir-reference.md) | Local, model-free explanations of LowIR and MedIR operations |
| [Wide integer arguments without a C prototype](neverd-highc-unprototyped-arguments.md) | Keep a complete integer carrier when HighC falls back to an unprototyped call |
| [Common terminal continuations](neverd-highir-common-terminal-continuations.md) | Share equivalent HighIR terminal continuations after an optional prefix |
| [Guarded address bases](neverd-highir-guarded-address-bases.md) | Name a decoded address base when a guard already tests it against zero |
| [Shared indirect call targets](neverd-highir-shared-indirect-call-targets.md) | Keep a computed indirect-call target that guards or arguments still use |
| [Literal XOR equality](neverd-mba-literal-xor-equality.md) | Invert a literal XOR in fixed-width equality, including flattened operands |
| [Observed flag consumers](neverd-mba-observed-flag-consumers.md) | Project single observed flag windows in the shared MBA simplifier |
| [Structured exits in HighC and LLVMC](neverd-structured-exception-exits.md) | Read guards, loops and exception-scope exits in structured C |
| [x87 semantic contracts](x87-semantics.md) | Instruction recognition, representation, numerical behavior, capability queries and current limits |
| [x87 capability inventory](x87-capabilities.md) | Generated inventory of implemented x87 routes, numerical precision and architectural state |
| [Object Inspector](object-inspector.md) | Shared CLI, workbench and SDK for on-disk fields, physical ranges and validated copies |
| [Binary comparison](binary-diff.md) | Structural comparison of native functions, blocks and instructions, plus saved reports |
| [Version comparison graphs](binary-diff-lineage.md) | Combine saved `.nddiff` reports into a version graph without the original binaries |
| [Offline function corpus](function-corpus.md) | Known-entry ELF function pairs, read-only SDK views and independent execution checks |
| [Source and native object patches](source-patching.md) | Compiler choice, native objects, bindings, exceptions, transactions and verified profiles |
| [Source patch contracts](source-patching-details.md) | Compiler, binding and validation history behind the source-patch guide |
| [Offline model security scan](model-scan.md) | GGUF, sharded Safetensors, companion templates, ONNX structure and local baselines |
| [Offline web analysis](web-analysis.md) | C++ artifact/source/binding/map inspection, metadata policy, SDK and current qualification |
| [Primitive JavaScript rewrites](web-source-rewrite-profile.md) | Explicit passes, local substitution checks, exact inverse and receipt-bound local export |
| [Bun standalone profile](web-bun-profile.md) | Qualified ELF, thin Mach-O and PE extraction for x64/ARM64, original ranges and pinned fixture provenance |
| [ASAR extraction profile](web-asar-profile.md) | Packed/unpacked capture association, integrity states, member consumers and native Unicode dependency |
| [Electron evidence profile](web-electron-profile.md) | Captured entry paths, manifest/source scope, window/bridge evidence and IPC channel candidates |
| [HTML source profile](web-html-profile.md) | Bounded C++ script inventory, captured local references and original inline-source anchors |
| [MIPS analysis](mips.md) | MIPS32/64 ELF profiles, delay slots, integer ABI, validation and TP-Link firmware example |
| [RISC-V and PowerPC](riscv-powerpc.md) | RISC-V and PowerPC ELF, EFI and module profiles, validation and current limits |
| [SPARC](sparc.md) | SPARC32 and SPARC64 ELF integer subset, delay slots and register windows |
| [Xtensa](xtensa.md) | Xtensa ELF and ESP app images, register windows, literal pools and current limits |
| [AVR](avr.md) | 8-bit AVR ELF executables, register pairs, stack frames and program memory |
| [Game Boy Advance cartridges](game-boy-advance.md) | Linear cartridge and explicit multiboot recognition, cartridge I/O that keeps GPIO loads dynamic, ARM/Thumb entry, header inspection and save-library IDs |
| [Motorola 68000](architecture-details.md#motorola-68000) | Experimental integer lifting and C output for big-endian 68000 ELF objects, static executables and linear Mega Drive cartridges. Flat images also support explicit 68010 and 68020 selection |
| [Cell SPU](architecture-details.md#cell-spu) | Experimental support for static big-endian ELF32 images in local storage. C output covers integer and floating-point operations. Device access requires external helpers |
| [16-bit NE modules](ne.md) | Segmented NE listings, routine C output and current limits |
| [Testing](testing.md) | Test suites, generated fixtures, Unicorn roundtrips, and incremental commands |
| [Testing details](testing-details.md) | Suite coverage, fixtures and validation evidence behind the testing guide |
| [Desktop workbench](gui.md) | Classic disassembler layout, worker separation, project databases, localization and MCP connections |
| [Stack frame corrections](gui-stack-frame.md) | Compact and full stack layout, pointer locals, alignment and project frame corrections |
| [Arrays, alignment and enum operands](gui-data-presentation.md) | Make array, make alignment and enum operand edits in the workbench |
| [Instruction navigation](gui-instruction-navigation.md) | Immediate and instruction-sequence search, one-instruction inspection and physical register navigation |
| [NeverD Harness](../tools/neverd-harness/README.md) | Project conversations, model protocols, delegated analysis, portable memory and the GUI chat plugin |
| [Harness Tool Center and MCP gateway](harness-tools.md) | One catalog for local MCP servers and process plugins, with separate grants for Harness and external clients |
| [Harness and Workbench architecture](harness-architecture.md) | Investigation across objects, verified evidence links and review of live project changes |
| [Analysis image sections](analysis-sections.md) | Add materialized code/data through the C ABI, worker, CLI and workbench; native views and project persistence |
| [Library recognition](library-recognition.md) | Evidence-backed STL, ATL/MFC, COM and libc identities, profiles and reversible C folds |
| [Automatic signature selection](signature-selection.md) | Bundled FLIRT pack selection for `sigs --auto`, the SDK and the workbench |
| [Microsoft Windows type libraries](microsoft-windows-types.md) | Generate Windows user and kernel type libraries from the SDK/WDK with retained declaration priority |
| [Reproducible type-library dates](type-generation-reproducibility.md) | `SOURCE_DATE_EPOCH` for generated type-library notice dates |
| [Desktop qualification](gui-qualification.md) | Supported workflows, verification evidence and platform release requirements |
| [Interpreter source recovery](interpreter-recovery.md) | Experimental x64 interpreter specialization, control contexts, source routes, local evidence, and explicit refusal boundaries; nested loop proof proposals; explicit discovery budgets and versioned C API; exact native-to-LLVM proof API |
| [Windows exception reconstruction](windows-exception-reconstruction.md) | SEH/C++ unwind support matrix, IR contract, native patch rules, and PE validation |
| [CPU execution and guest workloads](emulation.md) | Backend selection, guest environments, native validation and current limits |
| [CPU execution](cpu-execution.md) | Validated configuration, capability queries, backend availability and typed CPU outcomes, independent of guest OS |
| [Remote debugging](remote-debugging.md) | Drive a program under a GDB remote stub such as gdbserver, lldb-server or QEMU |
| [Offline QEMU save inspection](qemu-save-snapshot.md) | Read a completed libvirt save for captured CPU/APIC fields, selected device state and bounded RAM reads |
| [Bitvector proof backends](solver.md) | Optional Z3 proofs, fail-closed synthesis, independent solver tests and query export |
| [Linux and Android kernel images and modules](linux-kernel.md) | Boot wrappers, stripped symbols, kernel providers, module linking and bounded i386 scalar calls plus x86-64 and arm64 calls |
| [Released Android GKI kernels](android-gki-kernels.md) | Released Android GKI 5.10–6.18 process, I/O and module contracts |
| [Guest process emulation](process-emulation.md) | Explicit Linux ELF64 process profile, startup stack, system calls, bounded output, CLI/C/Python and current limits |
| [Offline Linux network contracts](linux-network-contracts.md) | Explicit resolver, TCP/UDP, poll and epoll inputs for guest process workloads |
| [Live Linux process observations](linux-live-proc.md) | Bounded proc views over the modeled process, including maps, tasks and live descriptor links |
| [Explicit Linux device transactions](linux-device-contracts.md) | Descriptor-owned ioctl transactions and read-only mapping snapshots supplied as analysis inputs |
| [Android native emulation](android-native-emulation.md) | Bounded API 28 native-library profiles, explicit inputs and observable failures |
| [Android application snapshots](android-application-runtime.md) | Application, class-loader and JNI runtime inputs for bounded Android native workloads |
| [Android log readers](android-log-reader.md) | Explicit liblog snapshots, text and event writes, and abort transcripts |
| [Android directory creation](android-directory-creation.md) | Bounded noatime tmpfs directory provider for explicit parent snapshots |
| [macOS/iOS process environments](darwin-emulation.md) | Mach-O startup, explicit device/simulator platforms, Darwin BSD services and page rules |
| [macOS HVF](macos-hvf.md) | Host-native hardware execution, entitlements, packaging and validation |
| [Windows driver emulation](driver-emulation.md) | Bounded x64 WDM/KMDF lifecycle, requests, hardware scenarios, SEH, PnP subsets, backend selection and limits |
| [Preemptible driver scheduling](driver-scheduling.md) | Optional deterministic preemption and virtual time for x64 Windows drivers |
| [Memory-safety scan](memory-safety.md) | Heap-lifetime and copy-overflow analysis: identity contract per format, sink/source catalog, verdicts, budgets, and JSON schema |
| [Native memory-safety scan](memory-safety-scan.md) | CLI and workbench commands for lifetime, initialization, bounds and format-string checks |
| [Process-plugin SDK](process-plugin-sdk.md) | Standalone Python helper, protocol and independent examples |
| [Tools layer](tools-layer.md) | Exact plugin calls, frozen consumer steps and operation records |
| [GUI process plugins](gui-plugins.md) | Manager, menu placement, task results and process-provider protocol |
| [NPH process-plugin host](plugin-host.md) | Shared owners, task admission, protocol and process lifetime |
| [Native plugins](plugins.md) | Pure-C descriptor ABI, callbacks and events, build/link workflow, discovery, and compatibility rules |
| [Java artifact recovery](jvm-recovery.md) | JVM class versions, JAR selection, typed IR and method-level Java recovery |
| [Python artifact recovery](python-recovery.md) | CPython version matrix, PyInstaller components, native routing and source qualification |
| [Lua source recovery](lua-recovery.md) | Lua, LuaJIT and Luau source recovery and current limits |
| [WebAssembly](wasm.md) | Decompile WebAssembly binary modules to C, with current limits |
| [.NET assemblies](cil.md) | Decompile CLI assembly methods to C, with current limits |
| [External bytecode profiles](bytecode-profiles.md) | Caller-specified instruction languages, encoding profiles and bounded observations |
| [Python plugins](python-plugins.md) | Typed authoring SDK, embedded host, lifecycle, loading, safety, tests, and publishing |
| [Architecture plugins](architecture-plugins.md) | Open a file with bundled Zenella or register Tiny8 for disassembly, control flow and F5 pseudocode |
| [Mobile overview](mobile.md) | Android and iOS support, input/output formats, quick start, and links to platform guides |
| [Android Java recovery](android.md) | Supports APK (including multidex), DEX, and smali → Java; CLI options, JSON reports, verification, and recovery limits |
| [iOS source recovery](ios.md) | Supports IPA/.app/Mach-O → native C and supported Objective-C/Swift sources; artifact selection, JSON coverage reports, verification, and recovery limits |
| [EVM decompilation](evm.md) | EVM inputs, hardforks, staged IR, C/LLVM host ABI, Solidity reconstruction, and limitations |
| [Solana SBF decompilation](sbf.md) | SBF v0-v4 ELF rules, staged IR, syscalls, C/Rust/LLVM backends, and host contracts |
| [Pinned Solana SBF corpus qualification](sbf-corpus.md) | Authenticated program inventory, CALLX evidence ledger and qualification commands |
| [Roadmap](roadmap.md) | Status: native formats, EVM, and Solana SBF implemented |
| Localized documentation | Use the language links above to open each language's index and project overview |
| [Unpacking packed executables](unpack.md) | Recovery of packed PE32+ images by observing a bounded guest process: entry rules, rebuilt image, identification and limits |
| [Explicit runtime modules and persistent execution](runtime-modules.md) | Caller-supplied binary and debug files, transactional guest mappings and JSON-lines execution |
