# Local CLI workflows

## Startup and version

Use the matching `neverd` or `neverd.exe`. A packaged `nd` alias is optional.
The `OVERVIEW` line of `neverd --help` identifies the NeverD engine;
`--version` can identify **LLVM** instead. For an exact release use the
distribution identity. A rejected option calls for checking the installed
subcommand's help, not switching binaries silently.

If the process cannot start, distinguish "executable not found" from a missing
library or incompatible host architecture. Report the path, OS, architecture,
package variant and loader diagnostic. Keep the matching runtime libraries
with the executable. Do not download individual libraries or alter the system.

## Choose the question before loading a file

| Question | Read | Check |
| --- | --- | --- |
| Which loaders recognize this file? | `identify` | Check top-level `error` **even on exit 0**. In `rows`, the first `loadable` entry not marked `by_name` is the content-based default. A generic `binary` fallback, especially `status: no_code`, proves neither format nor CPU. |
| What is stored on disk? | `objdump` | Start with `summary` and `tables`. Use table IDs to request rows. An empty default `rows` does not mean an empty file. |
| What did the engine load? | `info` | Check `format`, `arch`, `bits`, `base` and `entry`. A loader refusal alone does not establish corrupt input. |

```sh
neverd identify "./hello" --json
neverd objdump "./hello" --json
neverd info "./hello" --json
```

For a declared format matrix, use `neverd objdump --capabilities`, not a
sample's loader list. For scripts, managed code and Web packages use their
dedicated readers rather than forcing a raw load.

**No sidecars:** `--loader`, `--cache-image`, `--macho-slice`,
`--archive-member` and `--hybrid-view` can save a load choice under
`.neverd` beside the input, even with `info --json` and no `-o`. Avoid them
on read-only jobs. Existing choices and debug companions can affect loaded
results. If only the file itself is in scope, prefer stored structure;
`--no-debug` where offered excludes debug information, not saved choices.
Never enable `--download-symbols`.

## Inspect a page, slice or archive member

```sh
neverd objdump "./hello" --headers --sections --json
neverd objdump "./hello" --sections --limit=2 --offset=0 --json
neverd objdump "./libsample.a" --table=members --json
neverd objdump "./libsample.a" --member=hello.o --headers --json
```

- Multiple tables return `pages[]`; a single page has `table`, `offset`,
  `rows` and `total` directly. Check `status` and diagnostics. For more rows,
  advance by the number returned, keeping the table and filters unchanged.
  Stop at `total` or no progress. `--limit` is 1–256 rows per table.
- Use `--member` only for an unambiguous reported member, here `hello.o`.
  Universal Mach-O `--slice` takes an index, not an architecture name.
  These are **objdump** selectors, not persistent loader options. Do not
  extract the member.
- Keep physical file offsets, member offsets, virtual addresses and lengths
  distinct. Retain hexadecimal strings or use exact integers, not floats.
  Omitted coordinates are unknown, not zero.

## Read one native function or compare two builds

Use `symbols` for stored names, `funcs` for discovered functions. From the
`funcs` JSON array choose `name` or the reported `addr` if names collide.
Do not substitute a display label or file offset. If `main` is present,
choose instructions, default C, or the program-language view as requested:

```sh
neverd funcs "./hello" --json
neverd disasm "./hello" --func=main --json
neverd decompile "./hello" --func=main --json
neverd decompile "./hello" --func=main --language=source --json
neverd decompile "./hello" --func=main --inline-asm --json
```

`disasm` returns instructions. For source, `decompile --json` **requires `--func`** and
returns `pages[]`. Match `address` to the requested entry, check
`representation` and `dialect` when present, then read `text`. For example,
`source` can select `cpp`. A C++ input need not support a Go or Rust view.
Do not combine `--llvm` with a dedicated output language. Check
`complete`, `next_offset` and `unread` separately from `provenance_complete`.
A complete listing can still lack source mappings or retain inline assembly
at refused sites. Preserve those addresses. It is not the original source or
a guarantee of recompilable C.

`decompile --inline-asm` is a read-only instruction listing inside the
function signature, not a source transformation. It follows the function's
language (C/C++, Rust `naked_asm!`, Go comment block); `--language=c` forces C.
The naked marker describes the listing, not the original ABI. Resolved names
are comments. Go uses native syntax throughout if any instruction needs it.
For x86, `--asm-syntax=auto` uses AT&T for ELF and Mach-O, Intel otherwise.
Use `--asm-syntax=intel` or `--asm-syntax=att` to override native spelling.
Omitting `--func` lists all discovered functions; limit with `--max-func`.
With `--json`, group pages by address and check `partial` and instruction rows.
Local direct branches and their definitions share a `label_address`. Match
that field across pages, not the printed `label` (Rust uses `2f` or `2b` for
`2:`). A `kind: "label"` row has empty `addresses`; count the instruction
below it only once. Indirect transfers and unverified targets stay literal.

| Different request | Use instead |
| --- | --- |
| Quick reading | `fast-decompile`, a separate pseudocode view, not a successful retry of default C. |
| Compiler IR versus C | `lift` produces LLVM IR; `decompile --llvm` renders C via LLVM. Do not assume all commands accept `--json`. |
| Inspect stack storage | Ordinary `decompile` and `decompile --llvm` show compact locals in C text. Add `--stack-layout` to inspect generated fields, padding and alignment, not `--stack-frame` (a correction policy). JSON already carries the original text. |
| Whole-input coverage | `decompile --check-all` checks the default C route and reports counts, not bodies. Omit `--func` and `--json`. Do not combine a positive `--max-func` with `--func`. |
| Two local builds | Preserve A/B order below. Report `matched`, `added` and `removed` as comparison results, not proof of equivalence. Omit `--save`. |

```sh
neverd diff -a "./hello" -b "./hello-next" --json
```

## Explain an ISA instruction or IR operation

No binary or model is needed. Select the instruction's architecture and the
user's language; `--list` discovers spellings, `--json` gives structured output.

```sh
neverd isa --arch=x86_64 --lang=zh-CN jz
neverd ir --lang=zh-CN INT_ADD
```

`isa` explains an instruction; `ir` explains LowIR or MedIR, not LLVM IR.
Neither shows that the operation runs in a particular program.

## Inspect local model structure

```sh
neverd scan --gguf "./model.gguf"
```

Keep `--gguf`: this selects the offline model reader, also used for supported
safetensors and ONNX inputs. JSON is the default. Check `status`, `exit_code`
and each package's `artifacts`, `tensors`, `findings` and `coverage_gaps`.
Exit 0 means inspection completed without a review-level finding; 2 means
completed with one; 1 includes partial coverage, cancellation and errors.
This is not inference or a safety verdict. Do not widen from a file to its
parent directory or include external data without explicit scope.

## Verify a pattern file or interpret existing reports

```sh
neverd sigmaker --verify "./library.pat"
```

- The module count shows the pattern file parses, not that it matches any
  binary or verifies code signing. `sigmaker` generation requires `-o`;
  `sigs` is for the separate signature database and matching interface.
- `bench` writes files even with `--decode-only`; the default is beside the
  input unless `--out-dir` is specified. In `hello.nd.decode.json` distinguish
  `exec_bytes` from `bench_bytes`. A full run also writes `.nd.bench.json`,
  `.nd.imports.json` and `.nd.strings.json`; decoding may be skipped. Check
  diagnostics and run identity, not stale siblings or different `--max-func`.
- `emulate` runs a guest. For an existing report distinguish `stop_reason`
  and guest `exit_status` from CLI status: 0 returned or zero guest exit,
  1 request/output error, 2 nonzero guest exit, 3 incomplete stop.
  `--options-file` and `--options` are mutually exclusive. Do not launch it.
