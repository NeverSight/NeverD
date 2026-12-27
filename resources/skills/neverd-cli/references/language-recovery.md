# Language and module recovery

Choose by the **stored format and requested result**, not the extension alone.
A DLL can be native or managed; an Android DEX is not a JVM class; a packaged
Python program needs a different reader from an Electron application.

## Read Java, Python and Lua results

Inspect `status`, `diagnostics` and the selected component or function, not
just the top-level result. A nonzero exit can still carry useful JSON.

| Evidence | What to report |
| --- | --- |
| `extracted_source` | Retained source. Do not assume the displayed encoding preserves the original bytes. |
| `reconstructed_source` | Generated source for the reported body, not the original authoring file. |
| `partial_reconstruction` | Name the missing parts and reasons; keep successful siblings. |
| `disassembly_only` / `metadata_only` | Decoded instructions / inventory, respectively. Neither is recovered source. |
| `available` on a package member | Selectable for further inspection, not yet recovered. |

Do not execute recovered code. Only request one of the following views at a
time. Examples write to stdout; do not add `-o`.

## JVM classes and multi-release JARs

```sh
neverd java "./Example.class" --json
neverd java "./library.jar" --inventory --release=17
neverd java "./library.jar" --release=17 --class=Sample --method="arithmetic(II)I" --view=bytecode
```

1. For a JAR choose the intended runtime. Release 0 (default) selects base
   entries. A multi-release JAR may select a Java 11 entry for Java 17.
   Compare `evidence.runtime_release` with the selected class's `release`.
2. `--inventory` returns metadata without decoding bodies. In `components[]`
   find `kind: class` and `selected: true`. Read `inventory.class` (internal
   name), `methods[].name` and `descriptor`. Empty top-level `functions` is
   normal here. Abstract/native declarations are not empty implementations.
3. Keep the same release. Use `--class` or the physical `--component` ID.
   Concatenate the raw method name and descriptor as one quoted argument.
   `--view=java` gives text; `bytecode` and `ir` views give JSON records, one
   per line. Do not combine `--view` with `--json` or `--inventory`.
4. Repeat `--dependency` only for supplied local classes or JARs, preserving
   order. Do not fetch a classpath or silently enable preview features.

## CPython and PyInstaller

```sh
neverd python "./module.pyc" --json
neverd python "./module.pyc" --function=1
```

Use `functions[].id`, not a source line or list position. `root: 0` is a
valid entry. Use `--function` **instead of** `--json` for a text view.
`original_line` belongs to the compiler's line table; `source_line` refers
to reconstructed text. For retained Python bytes check `source_base64` when
present, not just the display string.

```sh
neverd python "./owned.pkg" --json
neverd python "./owned.pkg" --component=3 --json
neverd python "./owned.pkg" --component=3 --function=1
```

For a package, first locate the intended `components[]` entry by name, parent,
kind and ID. Then read **that component's report** before choosing a function.
Here component 3 has function 1. Keep both selectors: omitting `--component`
can silently return a different function 1 from an entry script. A native
extension's metadata is not Python source. Do not export or load it.

Prefer automatic detection for PYC. A raw marshal stream needs independent
version evidence, e.g. `--profile=cpython-3.10`. A header's source hash
does not establish freshness without the matching original.

## PUC Lua, LuaJIT and Luau

```sh
neverd lua "./module.luac" --json
neverd lua "./module.luac" --prototype=1
```

Read `root` and `functions[].id`. Use `--prototype` instead of `--json` for
a text view. A child can refer to enclosing bindings. PCs count serialized
words, not bytes or source lines. Use automatic detection where possible.
Known LuaJIT 1.0/1.1 producers may share Lua 5.1 signatures; use the matching
explicit profile. Luau needs a supported explicit profile such as
`luau-upstream`. Do not cycle through guesses until something prints.

## WebAssembly and .NET CIL

```sh
neverd wasm "./math.wasm" --inventory
neverd wasm "./math.wasm" --function=add --json
neverd cil "./Library.dll" --json
neverd cil "./Library.dll" --reference "./dependencies" --json
```

- **Wasm:** inventory lists `functions` and `data` without reading bodies.
  Select a reported C name or decimal index with repeatable `--function`,
  not together with `--inventory`. `selected: false` means not requested.
  `code_offset` is a file offset, not a runtime address.
- **CIL:** identify `methods` by `token` and `full_name`. `has_body: false` is
  different from a refused body. To resolve external types, repeat
  `--reference` with approved directories containing the referenced
  `Name.dll` files in search order. Recheck the **same token** afterward.
- Both render C, not original C# or WebAssembly text. `ok: true` means the
  module was accepted. Check each requested body for `refusal` (in text,
  `neverd.not-decompiled`). For example, if one of two requested bodies was
  refused, report **1 of 2 recovered** and the reason, even on exit 0.

## External decoder profiles

```sh
neverd bytecode "./program.bin" --profile "./profile.json" --functions "./functions.json" --check --json
```

Require the matching stream, version-1 decoder profile and function ranges.
Default logical base is zero; use `--base` only with known range coordinates.
`--check` checks CFG decoding: report `scope`, `functions`, `blocks` and
reachable `decoded_bytes`. Empty `source` is expected. Omit `--check` for
generated C; `--llvm` selects another renderer and `--optimize` requires it.
Do not invent an ISA, bindings or contracts.

`bytecode-observe` writes a report from code, profile, ranges and assumed
inputs. `--annotate-c` writes a separate annotated listing. For an existing
report, compare `input_sha256` and `profile_sha256` to the exact files; these
do not identify the assumptions. Check `scope`, function `entry` and `stops`
alongside `calls` and `strings`. A budget stop is not a normal return.
Annotations describe conditional observations, not unconditional behavior.

## Android and iOS

```sh
neverd mobile "./classes.dex" --list-classes --json
neverd mobile "./classes.dex" --list-classes --class-prefix=bench --json
neverd mobile "./classes.dex" --find-refs string --query=example --json
```

- For APK/DEX, filter by dotted or descriptor prefix. Compare `class_count`
  with `total_class_count`. Check `validation_scope` and `dex_count`. Class
  inventory does not validate method bodies or unselected ZIP payloads.
- Direct instruction references are a separate APK/DEX query. Matching is
  literal and case-sensitive. Inspect `references`, `scanned_method_count` and
  `code_scan_complete`. Zero matches with zero scanned methods is not a
  search of all strings. `pc_code_units` counts 16-bit units inside a method.
- Android source recovery (including smali input) and iOS IPA, app bundle
  or Mach-O recovery are exports. Even iOS `--metadata-only` writes a
  directory. Do not use them for read-only tasks.
