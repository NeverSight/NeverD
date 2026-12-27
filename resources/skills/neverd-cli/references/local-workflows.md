# Local CLI workflows

## Locate and check the installation

The CLI is `neverd` (`neverd.exe` on Windows). The `nd` alias, when present,
is the same CLI. The distributed skill lives under `bin/skills/neverd-cli/`.

Prefer the matching executable in the enclosing `bin` directory rather than an
unrelated PATH entry. If this skill has been imported separately into an agent,
locate an already installed NeverD CLI and use its absolute path. Do not
silently install, update, or replace it.

Run `neverd --help` to check startup and the installed CLI syntax. If an ordinary
file metadata operation is requested, use `neverd objdump --help`. For a question
about available object formats, `neverd objdump --capabilities` reports the
installed inspector's release matrix. This is feature metadata, not a test run.

## Inspect a local build artifact

For example, a user has explicitly supplied a self-built hello-world program
and asks for its file header and section layout:

```sh
neverd objdump "./hello" --headers --sections --json
```

On Windows, use the actual NeverD executable path and the fixture's filename
(e.g. `hello.exe`). Quote literal paths containing spaces. Use only options
supported by the installed CLI. Do not execute the input file. Keep input data
and outputs local and avoid overwriting existing files.

For structured output, distinguish the file format, the reported architecture,
and the individual header or section fields. A missing field is not a zero
value. Do not guess addresses, byte order, sizes or support status.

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
