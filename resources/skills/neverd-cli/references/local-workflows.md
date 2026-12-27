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
and the last is the stored-structure listing for a header/section request. If the installed help does not list the
requested entrypoint or JSON option, report that limitation.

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
