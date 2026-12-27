# NeverD product capability map

This is a product orientation, not a command recipe. NeverD is a semantics-first
C++/LLVM binary and artifact analysis suite. CLI and desktop workbench share
the engine, with SDK and plugin interfaces for integration. Support varies
by product build, platform, input and architecture.

| Family | What it covers |
| --- | --- |
| Native executable objects | PE/COFF, ELF, Mach-O, libraries, embedded objects, headers, sections and structured metadata. The `identify`, `info` and `objdump` interfaces respectively describe loader candidates, loaded-object summary and stored structure. |
| Native architectures | x86-64, i386, AArch64 and ARM32; additional MIPS, RISC-V, PowerPC, SPARC, Xtensa and AVR profiles have differing coverage. |
| Native intermediate representations | LowIR, MedIR, HighIR and LLVM IR are distinct representations; the fast pseudocode view is for reading, not a guarantee of compilable source. |
| Language and runtime artifacts | JVM, CPython, Lua, CIL, WebAssembly and other bytecode; mobile Android and iOS artifacts. Source recovery is not equivalent to the original source. |
| Contract and embedded programs | EVM and Solana SBF; firmware and embedded image formats, mobile packages and selected console/disc formats. |
| Web and model artifacts | Web and desktop application archives, package metadata and model-file structure, including GGUF. Model metadata alone cannot establish model safety. |
| Engineering and analysis | Built-in `isa` and `ir` instructional references (no input artifact or external model required), symbolic reasoning and equivalence, comparison and reporting, translation, rewriting, emulation and debugging. Availability is not authorization; some paths are experimental or unsupported. |
| Integration | CLI, GUI, SDK, plugins and separate components such as Harness and MCP. A standalone CLI archive need not contain the separate GUI or Harness applications. |

## Offline web and desktop application artifacts

The unified CLI registers the `web` command and dispatches it to the offline
web engine. This is a distinct feature family, not a native executable-only
mode. The web engine handles the following documented profiles:

| Artifact family | Documented scope |
| --- | --- |
| JavaScript and HTML | Script, module and CommonJS syntax; source structure, lexical bindings, static module evidence and local HTML script/import-map records. |
| Source maps and bundles | Source Map v3 (including selected indexed maps), stored source locations and basic webpack 5 bundle profiles; discarded names and unmapped ranges remain unknown. |
| Desktop web applications | Electron ASAR and manifest evidence; selected NW.js, VSIX, Tauri, Wails, CEF and WebView resource layouts. |
| Standalone JavaScript distributions | Selected Bun, Node SEA, nexe and pkg producer/container profiles; stored JavaScript and assets, not a general V8 cache or native-code recovery guarantee. |
| Local archives and packages | ZIP32, selected tar/gzip layouts, npm manifests and lockfile versions 1–3, stored bytes, checksums and declared provenance. |
| Local evidence reports | Source structure and already captured observations, with explicit coverage and unresolved fields; no live network access implied. |

These are offline, profile-specific capabilities. Recognition of a GUI framework
or JavaScript container does not establish universal support for that framework.
Static source and package declarations do not establish browser activation,
runtime routing, effective configuration, publisher authenticity, or original
unminified source. A source view or readable copy is not a proof of runtime
equivalence. The installed version determines which profiles are present.

## Script, bytecode and managed-runtime interfaces

The following are actual command or product entrypoint names, not inferred
from filename extensions. Coverage is operation- and version-dependent.

| Interface | Accepted or documented artifact families | Limits |
| --- | --- | --- |
| `neverd java` | JVM class files, JARs including multi-release archives, and attached Java source; Java rendering, bytecode and IR views. Class-file format coverage is documented from early 45.x through major 71, with qualified Kotlin metadata. | Format recognition, instruction decoding and successful source reconstruction are distinct. Preview releases and unsupported semantics can refuse. |
| `neverd python` | Python source, CPython PYC and marshalled code with version evidence, PyInstaller onefile/onedir/CArchive/PYZ, and native-extension metadata; selected Ren'Py Python artifacts. | Producer fixtures span early CPython 0.9.x to 3.15; that does not guarantee complete reconstruction for every release. Ren'Py RPYc containers are not supported by this profile. Cython/Nuitka native images are distinct native artifacts. |
| `neverd lua` | PUC Lua bytecode profiles from 2.4 through 5.5, LuaJIT 1.x/2.x, and stock Luau bytecode profiles. | Headers and profile evidence determine the reader; Luau is not identified by its filename alone. Unqualified versions and custom encodings can be refused. |
| `neverd mobile` | Android APK, DEX and smali; iOS IPA, app bundles and native Mach-O artifacts; source and metadata views. | Experimental; an admitted container does not imply that every contained component can be recovered. |
| `neverd wasm` | WebAssembly binary modules: function/data inventory, selected functions and C with refusal notes. | A valid module can contain bodies the renderer does not lower. |
| `neverd cil` | ECMA-335 managed DLLs and EXEs: methods, tokens, C and ordered local reference directories. | Not a C# source extractor. Some methods have no body; others may be refused. |
| `neverd bytecode` | A raw stream with a supplied version-1 decoder profile and function ranges. | Does not infer an instruction set. `bytecode-observe` is a separate subcommand for conditional evidence, not proof of equivalence. |

Java, Python and Lua recovery use a common language-recovery report vocabulary.
Distinguish original source retained in the input (`extracted_source`) from
generated source (`reconstructed_source`), decoded evidence
(`disassembly_only`), and inventory-only results (`metadata_only`).
Never label generated source as the original authoring file.

## Distribution and interface availability

These commands run inside `neverd`. Do not search for separate language,
signature or benchmark executables. Use the installed help to confirm each
entry; builds can omit backends even if the dispatcher knows their names.
The main executable is not a self-contained installation: keep its libraries
and this entire skill directory together. The CLI and desktop distributions
are different update channels. A portable update replaces the matching
package, not just the executable. Installer-managed copies use their installer
or package manager. Do not update as a side effect of analysis.

The worker, plugin host and MCP services run in separate processes. They
may be packaged alongside the CLI, but a CLI-only build need not include
them. Check the installed files before claiming an integration is available.
Their presence does not authorize a service, desktop UI or Harness session.

## Support is granular

- **Supported** refers to the documented operation and its scope, not all
  instructions, file variants, platforms or outputs.
- **Experimental** means limitations remain; a successful example does not
  establish complete coverage.
- **Unsupported** means do not assume the functionality exists or silently
  substitute another operation.
- A capability listing describes declared availability; an exit status and
  actual output describe a specific invocation. Neither proves complete semantic
  equivalence, native execution correctness or absence of vulnerabilities.

Use the packaged references and the installed CLI's local help to confirm
capabilities. This skill is intentionally self-contained and does not rely on
source files, external documentation, or a network connection.
