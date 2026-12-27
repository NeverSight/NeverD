# Language and module recovery

Use the matching installed `neverd` for each example. Substitute an authorized
local input. Choose one relevant command, keep stdout separate from stderr,
and do not run recovered code. The examples omit output paths deliberately:
some commands replace an existing file, while others require a new file.

## JVM classes and JARs

```sh
neverd java "./library.jar" --inventory --release=17
neverd java "./Example.class" --json
```

- Use `--inventory` to index classes and methods without decoding bodies.
  Expect `metadata_only`. Look under `components` for a selected `class`
  and read its `methods`, including `name` and `descriptor`. An empty
  top-level `functions` array here does not mean there are no methods.
- For a multi-release JAR, choose the intended runtime; release 0 selects the
  base. Check `evidence.runtime_release` against the selected component's
  `release`. A Java 17 request may legitimately select a Java 11 entry.
  Do not silently enable preview features or fetch dependencies.
- For one rendering, select a reported physical `--component` ID or the
  internal class name and exact method descriptor. Example:
  `neverd java "./library.jar" --release=17 --class=example/Calculator --method='sum(II)I' --view=bytecode`.
  Other views are `java` and `ir`. Do not combine `--view` with `--json` or
  `--inventory`. A missing method body is not an empty implementation.
- Repeat `--dependency` for explicitly supplied local class files or JARs
  in the requested order. Record the selected release and dependency order.

## CPython, PyInstaller, Lua, LuaJIT and Luau

```sh
neverd python "./module.pyc" --json
neverd lua "./module.luac" --json
```

Inspect `status`, `diagnostics`, `root` and `functions` before selecting an ID.
For Python packages, inspect `components` and narrow the report with
`--component=ID --json`. For one text view use `--function=ID` (Python) or
`--prototype=ID` (Lua) **instead of** `--json`. IDs are from this report,
not source line numbers. Do not export or load native extensions.

Start with automatic detection. A headerless marshal stream needs producer
evidence such as `--profile=cpython-3.10`. For Lua, select `puc`, `luajit`
or a listed Luau profile only when the producer supports that choice. Never
cycle through guessed profiles until something prints.

For these readers and Java, distinguish retained `extracted_source` from
generated `reconstructed_source`. `partial_reconstruction`, `disassembly_only`
and `metadata_only` are not full source. A nonzero exit can still carry useful
JSON; preserve diagnostics and label the unavailable parts.

## WebAssembly binary modules

```sh
neverd wasm "./math.wasm" --inventory
neverd wasm "./math.wasm" --function=add --json
```

The inventory lists `functions` and `data` without a source field. For the
second example substitute a reported C name or decimal function index.
Repeat `--function` to select multiple entries. Do not combine a selection
with `--inventory`. Unselected functions have `selected: false`; they are
not failures. A `code_offset` is in the file, not a runtime address.

## .NET assemblies

```sh
neverd cil "./Library.dll" --json
neverd cil "./Library.dll" --reference "./dependencies" --json
```

Use `cil` for a managed assembly, not every file with a DLL or EXE extension.
Only add approved reference directories. They are searched in order for
`Name.dll`, which can resolve otherwise unknown types. In `methods`, use the
metadata `token` and `full_name` to identify a method. `has_body: false`
differs from an available body that could not be lowered.

Both `cil` and `wasm` produce C by default, not original C# or WebAssembly
text. In JSON, `ok: true` means the module was accepted. Inspect every
requested body's `refusal` before claiming coverage. In C the corresponding
notes start with `neverd.not-decompiled`. Report omitted bodies even on exit 0.

## Externally described bytecode

Use only a supplied decoder profile, byte stream and matching function
ranges. This is not a substitute for a known JVM, Lua or Python reader.

```sh
neverd bytecode "./program.bin" --profile "./profile.json" --functions "./functions.json" --check --json
```

The default logical base is zero. Only supply `--base` when it matches the
range coordinate system. Report the counts of functions, blocks and reachable
`decoded_bytes`, not a percentage of semantics recovered. `--check` emits no
C; `--llvm` selects an alternative renderer and `--optimize` requires LLVM
source emission. Do not invent missing bindings or source contracts.

`bytecode-observe` is a distinct bounded observation mode. Its five
positional files are code, profile, function ranges, assumed inputs and an
output report. `--annotate-c` instead takes a C listing, a report and an
output listing. Both forms write files. When interpreting an existing report:

1. Check `input_sha256` and `profile_sha256` against the exact input and
   profile bytes. They do not identify the assumed inputs.
2. Read `scope` and each function's `entry` and `stops`. A path budget is
   not a normal return. Keep the stop reasons alongside `calls` and `strings`.
3. Treat an annotated listing as a conditional view, not unconditional
   program behavior. Keep the original report; comments are bounded.

## Android and iOS

```sh
neverd mobile "./classes.dex" --list-classes --json
```

APK and DEX inventories can be narrowed by `--class-prefix`. Check
`validation_scope`, `dex_count` and `class_count`; listing class identities
does not validate method bodies or every ZIP member. Smali recovery and iOS
IPA, app bundle or Mach-O recovery are export workflows. Even iOS
`--metadata-only` writes a directory. Do not invoke those in a read-only task.
