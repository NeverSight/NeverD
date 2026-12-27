# NeverD product capability map

This is a product orientation, not a command recipe. NeverD is a semantics-first
C++/LLVM binary and artifact analysis suite. CLI and desktop workbench share
the engine, with SDK and plugin interfaces for integration. Support varies
by product build, platform, input and architecture.

| Family | What it covers |
| --- | --- |
| Native executable objects | PE/COFF, ELF, Mach-O, libraries, embedded objects, headers, sections and structured metadata. |
| Native architectures | x86-64, i386, AArch64 and ARM32; additional MIPS, RISC-V, PowerPC, SPARC, Xtensa and AVR profiles have differing coverage. |
| Native intermediate representations | LowIR, MedIR, HighIR and LLVM IR are distinct representations; the fast pseudocode view is for reading, not a guarantee of compilable source. |
| Language and runtime artifacts | JVM, CPython, Lua, CIL, WebAssembly and other bytecode; mobile Android and iOS artifacts. Source recovery is not equivalent to the original source. |
| Contract and embedded programs | EVM and Solana SBF; firmware and embedded image formats, mobile packages and selected console/disc formats. |
| Web and model artifacts | Web and desktop application archives, package metadata and model-file structure, including GGUF. Model metadata alone cannot establish model safety. |
| Engineering and analysis | Instruction and IR references, symbolic reasoning and equivalence, comparison and reporting, translation, rewriting, emulation and debugging. Availability is not authorization; some paths are experimental or unsupported. |
| Integration | CLI, GUI, SDK, plugins and separate components such as Harness and MCP. A standalone CLI archive need not contain the separate GUI or Harness applications. |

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

The project's [README](https://github.com/NeverSight/NeverD#readme) and
[capability ledger](https://github.com/NeverSight/NeverD/blob/dev/docs/capabilities.json)
document the evolving product. They describe source development and may be newer
than the installed binary. The installed CLI's help and its own supported-format
report take precedence for local metadata operations.
