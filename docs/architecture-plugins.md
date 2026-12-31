**Languages**: [English](architecture-plugins.md) | [简体中文](zh-CN/architecture-plugins.md) | [繁體中文](zh-TW/architecture-plugins.md) | [日本語](ja/architecture-plugins.md) | [한국어](ko/architecture-plugins.md) | [Français](fr/architecture-plugins.md) | [Deutsch](de/architecture-plugins.md) | [Español](es/architecture-plugins.md) | [Italiano](it/architecture-plugins.md) | [Русский](ru/architecture-plugins.md) | [العربية](ar/architecture-plugins.md)

[← Documentation Index](README.md) · [Python SDK](python-plugins.md)

# Write an architecture plugin

A processor can own its file format, register bank, instruction boundaries,
disassembly and LowIR without adding a native architecture to NeverD. Register
it once and use the workbench's Open, disassembly, Space and F5 actions.
For command-line use `neverd arch` runs **one explicitly selected, trusted Python file**.
It doesn't scan the plugin directory or load the input as a native image.
A plugin is executable code with your privileges. Inspect it before use; the
`--list` operation also imports it.

<!-- i18n-section: examples -->
## Try both examples

Use a [Release build](../CONTRIBUTING.md#choose-a-build-profile) configured
with `NEVERD_BUILD_SHARED=ON`, `NEVERD_ENABLE_PYTHON_PLUGINS=ON` and the
development files for CPython 3.10 or later.
For the workbench enable `NEVERD_BUILD_GUI=ON`. For CLI-only builds omit the
`neverd-gui` and `neverd-worker` targets.
Run from the repository root with unused output filenames. For a packaged
installation, skip the build and set `nd` and `sdk` to the matching
executable and Python SDK.

```sh
python3 scripts/build.py build-release --target neverd neverd-gui neverd-worker --parallel 4
nd=build-release/bin/neverd
sdk=build-release/bin/sdk/python

python3 -c 'open("tiny8.bin", "xb").write(bytes.fromhex("10 29 20 01 ff"))'
"$nd" arch --plugin "$sdk/examples/tiny_arch.py" tiny8.bin

python3 "$sdk/fixtures/architecture_demo.py" zen2-demo.bin
zen="$sdk/examples/zenella.py"
"$nd" arch --plugin "$zen" --list
"$nd" arch --plugin "$zen" --view disasm zen2-demo.bin
"$nd" arch --plugin "$zen" --view lowir zen2-demo.bin
"$nd" arch --plugin "$zen" --view cfg zen2-demo.bin
"$nd" arch --plugin "$zen" zen2-demo.bin
"$nd" arch --plugin "$zen" --view report --json -o report.json zen2-demo.bin
```

[Tiny8](../pluginsdk/python/examples/tiny_arch.py) puts 41 in `acc`, adds 1
and returns. [The second fixture](../pluginsdk/python/fixtures/architecture_demo.py)
is a **synthetic parser input**, not a CPU update. At `uc_1fc0`, `rdx` becomes
`rax - 42`, `uc_zf` records whether that is zero, and `rcx` becomes
`rax ^ 0x55` on the zero path or `rax + 1` otherwise. Arithmetic wraps at
64 bits. The return value is the recovery ABI's completion status, not `rcx`.
Expect 3 blocks, 10 instructions including the two sequence words, and 72
reachable bytes out of 2304 mapped bytes. The linear listing contains 320
records, including unused slots. The CFG is:

```text
[0x380, 0x398) -> 0x3a4, 0x398
[0x398, 0x3a4) -> exit
[0x3a4, 0x3c8) -> exit
```

<!-- i18n-section: workbench -->
## Open the sample in the workbench

1. Start the same build of NeverD. Choose **Plugins → Plugin manager… →
   Register processor…**, select `sdk/python/examples/zenella.py`, check its
   path and confirm trust. This is not a GUI process manifest. You only need
   the generated sample, not a CLI report or a separate viewer.
2. **File → Open** `zen2-demo.bin`. Its header selects **Zenella —
   amd_zen2_ucode**. Leave offset and entry at their defaults. Open `uc_1fc0`
   in Functions and find `mov.q rcx, rax` at `0x380`.
3. Press **Space** in the listing. The block containing `0x390` branches to
   `0x398` and `0x3a4`. Press **F5** for the current function. Look for the
   increment and XOR with `0x55` on the two paths. The CFG and pseudocode
   use the processor's checked operations, not a parse of the disassembly.
   Put the caret on the XOR in pseudocode and press **Tab** to return to
   the instruction at `0x3a4`.
4. Register `examples/tiny_arch.py` alongside Zenella. On opening `tiny8.bin`
   manually choose **Tiny8 — tiny8**. PC `0x0` is valid. F5 shows
   `state->acc` becoming `0x2A`.

Registration remembers a **local path**. An enabled Python file can run as
early as file identification in the analysis process; it is not sandboxed.
Disable or remove it in the manager without deleting the file. Reopen the
input after changing a plugin. The project's `load.json` stores the plugin
name, ISA ID, file offset and optional logical entry, never a Python path.
Register your own trusted copy before opening that project on another machine.
The offset locates the container; entry names a logical PC, e.g. `0x3a4` for
the second package, without adding the file offset.

The workbench provides listings, reachable CFGs, LowIR and source views.
It does not assume a native ABI, enable native fast decompilation or support
assembly patches. A listing-only processor cannot produce a CFG or source.
If a decoder rejects a later instruction, the listing keeps the decoded
prefix and shows the reason. NeverD does not infer the missing semantics.

The processor API is NeverD's own: port the file mapping, instruction decoder
and semantics, not Binary Ninja's Python imports. Both examples use only the
NeverD SDK and the Python standard library.

<!-- i18n-section: authoring -->
## Make your own processor

Start with [Tiny8](../pluginsdk/python/examples/tiny_arch.py). Copy it to
`mine.py` in the repository root. Change the plugin name `Tiny8` to `TinySub`
and the ISA ID `tiny8` to `tiny_sub`. To add subtraction, include `0x21` in
the tuple after `if opcode not in` and insert these lines immediately after
`n = data[1]` in `decode`. Keep the four spaces of indentation.

```python
    if opcode == 0x21:
        return Instruction(2, f"sub acc, {n}", (op("INT_SUB", ACC, const(n, 1), out=ACC),))
```

```sh
python3 -c 'open("tiny-sub.bin", "xb").write(bytes.fromhex("10 29 21 01 ff"))'
"$nd" arch --plugin ./mine.py tiny-sub.bin
```

The bytes mean `41 - 1`. Both the CLI and F5 should show `state->acc` set to
`0x28`. In the workbench register `mine.py` and choose **TinySub — tiny_sub**
for `tiny-sub.bin`. Now replace `load` and `decode` with your own format and
instruction set. You don't need a rebuild or a Binary Ninja installation.

1. Decorate an `ArchitecturePlugin` subclass with
   `@Plugin(name=..., version=..., type=PluginType.PROCESSOR)`. Set
   `architectures` to a tuple of unique `Architecture` descriptors. One file
   can offer several ISAs. Omit registers for a listing-only processor.
   Implement `probe(data)` only when file contents reliably identify an ISA.
   Return its registered ID or `None`. Without a probe, raw ISAs remain
   available for manual selection.
2. Declare canonical `Register(name, offset, size)` fields in increasing
   byte offset order, distinct and non-overlapping. Use simple non-keyword C
   identifiers and widths 1, 2, 4 or 8. The last field ends the bank.
   `reg.view(2, 1)` accesses just bytes 1 and 2 of that register; no implicit
   clearing of adjacent bytes. Emit explicit extension if the ISA clears them.
3. `load(data, architecture)` receives bytes starting at the selected file offset
   and an optional ISA ID. Validate the container, then return
   `ArchitectureImage(isa, code, decode, base=..., labels=..., metadata=...)`.
   `base` is the logical PC of `code[0]`, not the container offset. Labels name
   logical PCs. For an exact slice of `data` provide `file_offset=...` relative
   to `data`; the SDK verifies the bytes and infers zero for an unchanged
   whole input. Leave it unset for transformed code. Supply JSON-compatible metadata. Optional
   `regions=(FileRegion(name, offset, size, kind), ...)` name ordered, disjoint
   file ranges relative to `data`. The `info` view adds the selected container
   offset to report their absolute file positions. Reject ambiguous selections.
4. `decode(window, pc)` gets up to 4096 bytes within the current range. Return
   `Instruction(size, text, (op(...), ...))`. It can be visited out of linear
   order; use the mapped bytes and PC for adjacent encodings, not a mutable
   last-instruction variable. Parse instruction fields in your ISA byte order.
   The state bank itself is little-endian.
5. Use `const(value, size)` for explicit unsigned bit patterns and
   `temp(byte_offset, size)` for instruction-local temporaries. A direct
   `COND_BR` takes an eight-byte target and one-byte predicate. A `RETURN`
   ends the path. See [operation contracts](bytecode-profiles.md#semantic-contract).
   If only the boundary is known, return `Instruction(size, text, unsupported=reason)`.
   If the boundary is unknown, raise `ValueError`. Never invent a NOP.
6. By default one function spans the entry through the mapped end. For several,
   pass disjoint `functions=(FunctionRange(entry, end, name), ...)` with
   exclusive ends, and `bindings={pc: name}` for external direct calls.
   Selecting one declared entry treats the other functions as named callees.

The SDK calls the same decoder as [external bytecode profiles](bytecode-profiles.md).
NeverD validates widths, temporary dataflow, control targets, overlapping
encodings and call bindings. It builds reachable LowIR blocks before lowering
the register bank to the state ABI. The output is an interpretation under the
plugin's semantics, not proof that the plugin implements the hardware.

<!-- i18n-section: interfaces -->
## Views and interfaces

| View | Meaning |
| --- | --- |
| `--list` | Available IDs, byte order and listing/lifting capability; no input |
| `--view info` | File regions, mapping, fields, labels, declared ranges and container metadata |
| `--view disasm` | Linear listing; known-width unsupported records include reasons |
| `--view check` | Native validation and reachable counts, not execution |
| `--view lowir` | Validated reachable instructions and the plugin's scalar operations |
| `--view cfg` | Half-open reachable blocks and logical successor PCs before ABI lowering |
| `--view xrefs` | Direct jumps and calls by source instruction PC, not implicit fallthrough |
| `--view pseudocode` (default) | HighC definitions with exact register fields, for reading, not compilation |
| `--view report --json` | Pseudocode, CFG, direct references and reachable disassembly from one traversal |
| `--view highc` / `--view llvmc` | C source with a caller-owned byte bank; `--optimize` only with `llvmc` |

`--arch ID` selects an advertised profile. `--offset N` skips container bytes;
`--entry PC` selects a logical entry (decimal or `0x`). For example
`--entry 0x3a4` selects just the second package of the demo. `--json` includes
structured fields; `-o PATH` creates a **new** file. An unsupported reachable
operation fails the whole recovery without partial source. Inputs are limited
to 64 MiB. The tool does not execute instructions or generated C. Guest
`LOAD`/`STORE` in C operate on caller-provided **host addresses**, not mapped
guest memory; see [state semantics](bytecode-profiles.md#semantic-contract).

Python: `plugin.analyze(data, view="report", ...)` returns a dictionary.
`list`, `probe`, `info` and `disasm` work with just the SDK. For recovery, use an
embedded host or pass `api=HostAPI(ctypes.CDLL(path_to_matching_libneverd))`
from `neverd_plugin.ffi`. The [C entry point](../include/neverd/sdk/NeverDCAPIPlugin.h)
is `neverd_plugins_architecture_json_v1` after `neverd_plugins_load_file` and
`neverd_plugins_init`. Send `{"schemaVersion":1,"view":"report"}` with
optional `architecture`, `entry`, `offset` and `optimize`. A null return is a
host error (`neverd_last_error`); non-null JSON has `ok` and either `text` or
`error`. Free the string with `neverd_free_string` and terminate the plugins.

For the workbench's **file session** interface, load and initialize the
plugin on the session, pass
`{"loader":"plugin","plugin":"Zenella","processor":"amd_zen2_ucode"}` to
`neverd_session_set_load_options`, then call `neverd_session_load`.
Use `neverd_function_disasm_json`, `neverd_cfg_json` and `neverd_decompile`
with logical PCs. Keep the plugin initialized until all queries finish.

<!-- i18n-section: zenella -->
## Zenella example and limits

The adapter [zenella.py](../pluginsdk/python/examples/zenella.py) uses the bundled decoder from [Kaya Ercihan · Zenella v2.2.0](https://github.com/amd-zenith/zenella/tree/687d821f7670761a7512ee3bbe2d5e51b849a8d5) (GPL-3.0-only). Keep the [neverd_zenella](../pluginsdk/python/neverd_zenella/NOTICE) directory beside the examples in the Python SDK. No Binary Ninja installation is needed. Register only the adapter.

Open the generated files with **File → Open**. For an embedded update enter the header’s file offset. **Plugins → Zenella** opens read-only reports for the same session. The loader maps stored tables as data; switching files clears the report.

- `amd_zen1_ucode`, `amd_zen2_ucode`: choose any of the 64 packages in Functions. Space and F5 follow reachable code, including earlier packages. `listing` shows ZenUtils directives and 44 logical match registers. The 392-byte state holds 32 registers, 16 segment bases and two flag banks. Conditional MOVXY, variable shifts and rotations use LowIR. Unknown operations or effects, including SCL/SCR and external ROM transfers, stop recovery rather than invent source.
- `amd_prezen_ucode`: K8/K10. Compare the stored triads at `0x40` with their decoded mirror at `0x15000`. Space shows branch targets and handler paths. Data effects are unknown: no F5.
- `amd_zen5_ucode`: inspect CPUID, match/mask tables, inferred operands, NOP runs and finalization in `layout` and `structure`. `flow` and `flow-detail` are experimental sequence-order reports, not a CFG or pseudocode. Encrypted bodies are opaque.

Leave **Processor options** empty for the loader default (0x8015: 31+31 words, body at 0x420; 0x8010: searched equal split). To test a hypothesis, reopen with one of the options below. The CLI takes the same string after the architecture ID and a colon. These synthetic examples never install or execute updates.

`layout=auto|loader|exact|scan|tail|sample-420|zentool|raw` ·
`layout=manual,split=31:31` · `base=auto|none|0x1f00` · `diagnostics=off`

```sh
python3 "$sdk/fixtures/architecture_demo.py" --profile zen1 zen1-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile prezen prezen-demo.bin
python3 "$sdk/fixtures/architecture_demo.py" --profile zen5 zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:listing zen1-demo.bin
"$nd" arch --plugin "$zen" --view cfg prezen-demo.bin
"$nd" arch --plugin "$zen" --view plugin:structure --json -o zen5.json zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:scan-boundary zen5-demo.bin
"$nd" arch --plugin "$zen" --view plugin:flow zen5-demo.bin
"$nd" arch --plugin "$zen" --arch amd_zen5_ucode:layout=manual,split=31:31,base=none --view plugin:flow-detail zen5-demo.bin
```

For your own plugin, use `roots` for labeled entries sharing one mapped extent, `data_base` for stored regions, and `reports` for named text. With `graph_only=True`, supply `transfers`: omitted means fall through, `()` stops, and a pair gives target then fallthrough. A `configuration` hint enables `load_configured`.
