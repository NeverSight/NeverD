# Local CLI workflows

## Locate and check the installation

The CLI is `neverd` (`neverd.exe` on Windows). The `nd` alias, when present,
is the same CLI. The distributed skill lives under `bin/skills/neverd-cli/`.

Prefer the matching executable in the enclosing `bin` directory rather than an
unrelated PATH entry. If this skill has been imported separately into an agent,
locate an already installed NeverD CLI and use its absolute path. Do not
silently install, update, or replace it.

Run `neverd --help` to check startup and the installed CLI syntax. For a local
metadata operation, consult the corresponding entrypoint's help. For a question
about available object formats, `neverd objdump --capabilities` reports the
installed inspector's release matrix. This is feature metadata, not a test run.
Use the NeverD banner from help or the distribution identity when reporting
versions; a compiler infrastructure version alone does not identify the package.

## Choose the local metadata entrypoint

The native metadata entrypoints serve different purposes:

| User goal | Entry point | Result |
| --- | --- | --- |
| Determine which input formats the engine recognizes | `identify` | Available loader candidates; multiple candidates can be legitimate. |
| Summarize a recognized native object | `info` | Loaded-object metadata; a loader refusal is not proof of malformed bytes. |
| Describe stored artifact layout | `objdump` | Physical headers, sections and structured tables before program analysis. |

For example, a user explicitly supplied a self-built hello-world program.
Choose only the operation needed, rather than running all three by default:

```sh
neverd identify "./hello" --json
neverd info "./hello" --json
neverd objdump "./hello" --headers --sections --json
```

The first lists candidate loaders, the second summarizes the loaded object,
and the last lists stored headers and sections. If the installed help does
not list the requested entrypoint or JSON option, report that limitation.

The format matrix is broader than PE/ELF/Mach-O: supported inspector profiles
also include selected archives, model structures, contract artifacts, mobile
containers and embedded objects. Each input can expose different structural
tables; inspect only the requested local fields.

## Read result coordinates

On Windows, use the actual NeverD executable path and the fixture's filename
(e.g. `hello.exe`). Quote literal paths containing spaces. Use only options
supported by the installed CLI. Do not execute the input file. Keep input data
and outputs local and avoid overwriting existing files.

For structured output, distinguish the file format, the reported architecture,
and the individual header or section fields. A missing field is not a zero
value. Do not guess addresses, byte order, sizes or support status.
Object Inspector JSON represents coordinates as hexadecimal strings to preserve
precision. Keep file offsets, virtual addresses and lengths distinct; do not
convert potentially 64-bit coordinates through floating-point numbers.

## Read one native function

For a local build of the user's own program, distinguish names stored in the
object (`symbols`) from the functions found by the engine (`funcs`). Select
the intended function from the latter. For example, if `main` is present:

```sh
neverd funcs "./hello" --json
neverd decompile "./hello" --func=main
```

Use a reported entry address if the name is ambiguous, not a file offset.
Do not combine `--func` with a positive `--max-func`. Leave out `-o` for
stdout. Choose the rendering requested rather than trying alternatives until
the output looks plausible:

| Goal | Entry point | What the result means |
| --- | --- | --- |
| Read the default C view | `decompile` | A single-function listing can retain inline assembly at refused sites. Preserve those locations; do not call it complete or recompilable. |
| Read quick pseudocode | `fast-decompile` | A separate reading view, not equivalent to success on the default route. |
| Inspect compiler IR or its C rendering | `lift` or `decompile --llvm` | LLVM IR and C produced through LLVM are different outputs. Neither is the original source. |
| Check whole-input coverage | `decompile --check-all` | Counts, not a source listing. It checks the default C route and discards individual bodies. |

For managed modules and scripts, use the dedicated readers in
[Language recovery](language-recovery.md), not native fallback guesses.

## Built-in instructional references

For a request to explain an instruction or IR operation in isolation, the
built-in `isa` and `ir` references do not need a binary or a model service.
Examples for educational explanations:

```sh
neverd isa --arch=x86_64 --lang=zh-CN jz
neverd ir --lang=zh-CN INT_ADD
```

The first selects the architecture and language; the second explains a named
intermediate operation. Consult the installed command help if the interface
differs. An explanation of one operation does not prove its use or meaning
in a particular program.

## Distinguish similar commands

- For an existing pattern file, `neverd sigmaker --verify "./library.pat"`
  parses it and reports a module count. This does not prove matches, origin or
  quality. `sigmaker` generation takes objects or static libraries and needs
  `-o`. A machine filter, size limit or unsupported relocations can leave
  fewer patterns than input functions. Check the summary and warnings.
  `sigs` is the separate pattern database and matching interface.
- `bench` writes reports beside the input unless `--out-dir` is supplied.
  Even `--decode-only` writes a file. For an existing `hello.nd.decode.json`,
  distinguish executable bytes (`exec_bytes`) from measured bytes
  (`bench_bytes`). The full run also writes `hello.nd.bench.json`,
  `hello.nd.imports.json` and `hello.nd.strings.json`. A decode pass may be
  skipped even if the other reports exist. Check the run's diagnostics;
  do not combine stale files or compare runs with different `--max-func`.
- `emulate` is guest execution, not static inspection. Its `--options-file`
  and `--options` transports are mutually exclusive. For an existing report,
  read `stop_reason` and, for a guest exit, `exit_status`. Distinguish these
  from the CLI's own status: returned or zero exit (0), request or output
  error (1), nonzero guest exit (2), incomplete stop (3). A JSON report alone
  is not proof of completion. Do not launch a guest with this skill.

## Troubleshoot and report

| Observation | Interpretation |
| --- | --- |
| CLI not found | Installation or PATH issue; confirm the intended installation path. |
| Loader reports missing dependencies | Preserve the loader error and report the host platform/package variant. Do not download a DLL from an arbitrary site. |
| Flag rejected | The installed version or component may differ; consult its help and report the unsupported option. |
| Input refused or output partial | Preserve the original diagnostic; do not invent missing information or claim completed analysis. |
| Read-only report succeeds | Report only the observed metadata, not an assertion about program behavior or trustworthiness. |

A concise receipt includes the input file name (without unnecessary private
paths), requested fields, actual CLI path or release identity when known,
invocation exit status, key reported fields and any diagnostics. Do not include
secrets or upload files as part of this workflow.
