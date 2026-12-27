# NeverD capability map

Use this map for “can my copy do this?” questions. For a task, go directly
to the relevant reference linked from the skill entry. The CLI, desktop
workbench and C/Python SDKs share an engine, not necessarily every interface
or optional component.

## What counts as support?

1. **Interface:** `neverd --help` lists top-level commands in this copy.
   A GUI action or SDK function is not necessarily a CLI command.
2. **Profile:** check the requested operation, input kind, version, processor
   and backend. `objdump --capabilities` describes artifact profiles; match
   `container`, `architecture`, `profile` and `scope`. Its `inspect`, `extract`,
   `edit-preview` and `write` flags are separate, not decompilation support.
   `web capabilities` is a different matrix for offline Web analysis.
3. **Evidence:** distinguish a recognized container from a selected, decoded
   and rendered body. Report the most specific confirmed result. An
   experimental profile may cover only a subset. If support is absent or
   unverified, say which part is missing rather than substituting another mode.

## Find the right interface

These are names under `neverd`, not additional executables. Use the local
help for options; do not carry flags from one command to another.

| Question | Relevant interface and distinction |
| --- | --- |
| Recognized, stored or loaded? | `identify` lists loader candidates, `objdump` inspects physical structures, `info` summarizes the load and `dashboard` gives an overview. |
| Image layout or linkage? | `headers`, `sections`, `segments`, `entrypoints`, `imports`, `exports`, `relocs` and `symbols` describe the loaded image. `ne` covers 16-bit NE; `modules` inspects explicit binary/debug resources. |
| Bytes, text or types? | `hex`, `strings`, `search` and `types` show different evidence. A string is not proof that a path ran. |
| Functions and relationships? | `funcs` discovers functions; `disasm` shows instructions. `cfg` and `switches` concern local flow; `xrefs`, `callgraph`, `calltree` and `paths` describe references or call relationships. |
| Source view, IR or a definition? | `decompile`, `fast-decompile` and `lift` produce different representations. `isa` and `ir` explain built-in entries without an input program. |
| Managed, scripted, packaged or mobile? | `java`, `python`, `lua`, `wasm`, `cil`, `bytecode` and `mobile` have distinct selectors and reports. `web` handles offline Web artifacts, not Web MCP. |
| Compare builds or inspect local models? | `diff` compares two builds, `lineage` uses retained comparisons. Only the model mode `scan --gguf` is covered here. |
| Library patterns or past runs? | `sigmaker` creates or verifies patterns; `sigs` manages matching. `bench` writes performance reports. `bytecode-observe` records conditional observations or annotates a listing. |
| CPU support? | `cpu-capabilities` describes a requested CPU configuration, not workload compatibility. It can be listed but exit with `CPU emulation is disabled` and no JSON. `x87-capabilities` covers specific x87 semantics. |

## Format and version boundaries

| Family | Scope to confirm |
| --- | --- |
| Native | PE/COFF, ELF, Mach-O, libraries and selected embedded objects. Main profiles include x86-64, i386, AArch64 and ARM32. MIPS, RISC-V, PowerPC, SPARC, Xtensa and AVR coverage varies. A firmware, console or disc table does not imply executable code recovery. |
| Representations | LowIR, MedIR, HighIR and LLVM IR are distinct. C, C++, Go, Rust and program-language views depend on the route. EVM can render Solidity; Solana SBF ELF v0–v4 can render Rust. These are reconstructions. |
| JVM | Class files (qualified samples from 45.x through major 71), JARs, attached Java source and selected Kotlin metadata. A class major is not proof of a compiler version or preview support. |
| Python | Source, PYC, versioned marshal, PyInstaller onefile/onedir, CArchive and PYZ. CPython samples span 0.9.x–3.15, not full recovery of every version. Selected Ren'Py Python artifacts are distinct from unsupported `.rpyc` containers. Cython/Nuitka images are native. |
| Lua | Selected PUC Lua 2.4–5.5, LuaJIT 1.x/2.x and stock Luau layouts. Header, ABI and producer matter; arbitrary custom encodings are not implied. |
| Other bytecode | Wasm binary modules and ECMA-335 managed assemblies have dedicated C renderers. External bytecode requires a supplied decoder and ranges. |
| Mobile | Experimental APK, DEX, smali, IPA, app bundle and Mach-O workflows. Inventory, direct references and source export are different operations. |
| Web | JS/HTML, source maps, webpack, npm and archives; selected Electron, Bun, Node SEA, nexe, pkg, NW.js, VSIX, CEF, WebView, DataPack, Wails and Tauri profiles. Container support does not recover arbitrary native code or cached bytecode. |
| Models | GGUF, supported safetensors, ONNX and local package structure. Metadata and coverage evidence, not inference. |

## Recognize other commands without running them

- Project state and collaboration: `analysis-sections`, `annotate`,
  `bookmarks`, `function-edits`, `items`, `operands`, `rename`,
  `merge-project` and `setup-git` can involve persistent state.
- Output, transformation and editing: `export`, `objedit`, `optimize-ir`,
  `patch`, `patch-bytes` and `translate-object` are not inspection fallbacks.
- Specialized analysis and execution: `simplify`, `sym-explore`, `concolic`,
  `emulate`, `emulate-driver`, `execution`, `debug` and `unpack` have separate
  contracts. Do not run them, load `plugins` or perform automated vulnerability
  discovery as part of this skill.

## Distribution boundaries

Keep `bin/skills/neverd-cli/`, its references, the CLI and matching libraries
together. Portable `update` replaces the corresponding CLI-only or full
package, not just one executable. This package choice is distinct from the
stable/nightly channel. Installer-managed copies use their installer or
package manager. Do not check for updates or change the installation here.

Worker, MCP, Web MCP and the plugin host are separate processes. Depending
on the package, they may be present alongside the CLI. Do not require them,
Qt, a desktop workbench or Harness for the examples, or start a service
because its executable exists.
