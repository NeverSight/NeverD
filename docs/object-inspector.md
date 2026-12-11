# Object Inspector

Object Inspector reads the stored structure of a local artifact before NeverD
starts program analysis. The CLI, the version 1 C API, and the workbench use
the same queries, field IDs, coordinates, diagnostics, and edit plans.

## Inspect an artifact

```sh
neverd objdump program.exe --headers --sections --table=directories
neverd objdump universal --slice=1 --table=load_commands --json
neverd objdump library.a --member=0 --headers --json
neverd objdump program.elf --symbols --filter=entry --limit=50 --offset=0 --json
neverd objdump image.bin --raw-arch=x86_64 --raw-map=0x10000:0:0x1000 --segments
neverd objdump contract.json --input-kind=evm --profile=compiler-json --table=regions
neverd objdump weights.gguf --table=tensors --limit=20 --json
neverd objdump --capabilities
```

The summary lists the tables available for the selected input. Use
`--section` or `--segment` to filter a structural table and
`--range=KIND:START:SIZE` to match its stored or target ranges.
Use `--bytes=START:SIZE` to read a bounded physical file range.
The JSON schema represents coordinates as hexadecimal strings to preserve
their full precision.

The workbench opens the dock from **File → Inspect object file…** or
**View → Open subviews → Object Inspector**. Use **Filter tables** to narrow the
tree. Choose a table, type a field filter and press Enter, or click a column
header to sort. **Field Hex**
opens the field's encoding. **Target Hex** opens the file data referenced by a
field. **Disassembly** requires a uniquely mapped instruction location in the
workbench's loaded input. Select a different artifact, profile, member, or
slice to refresh the applicable tables.

| Location | Meaning |
| --- | --- |
| File | Physical bytes in the input or the named, independently stored member |
| Slice, member | Offset relative to the selected item inside its container |
| Decoded | Offset in the decoded member or source representation |
| RVA, VA, VM | PE-relative, virtual, or profile-specific virtual address |
| PC | Instruction coordinate in the selected bytecode region |

An ELF zero-fill range has only a virtual location. A PE certificate entry
has separate file ranges for its directory encoding and certificate bytes.
A compressed member can have a physical storage range for its compressed
bytes and decoded offsets for a member's fields. The same slice-relative
offset in two slices identifies two different physical ranges.

## Plans and export

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

A v1 plan binds to the original SHA-256 and profile, including any selected
slice, EVM contract, and hardfork. A byte-preserving field operation includes
the stable `field` ID and equal-width `old_bytes` and `new_bytes` in hexadecimal.
In the workbench, stage a qualified field to populate these values. **Undo**
and **Redo** govern staged operations. Importing a CLI plan requires a fresh
preview before export. Exports require a new destination. The exporter reopens
its temporary output before publication and leaves the input unchanged.

The native structured writers admit an unsigned PE NeverD overlay record, a
linker-removed COFF metadata section, a nonallocated ELF NeverD note, and an
unsigned Mach-O NeverD note in a qualified thin file or selected universal
slice. A `mapped_bytes` operation supplies a `va` and equal-width old and new
hexadecimal bytes. Mapped edits use the existing loader and byte overlay for
admission, including its relocation and mapping checks. Nonempty writes to
signed native artifacts are refused. Read the
`changes` list for the exact differing bytes, including a nonzero PE checksum
when it needs recomputing. An empty byte-preserving plan copies the entire
original, including its padding and trailing bytes.

SBF v0 notes require a successful comparison of the legacy VM image, entry,
functions, and relocations after export. EVM compiler JSON permits a bounded
local annotation label. The report preserves the original creation and runtime
bytes and reports metadata commitments as verified, unavailable, mismatched,
or absent.

A standalone GGUF can use the explicit `gguf_reconstruction` mode with the
existing `keep`, `remove`, or `replace` template policy. Read the layout audit for
old and new offsets, padding, and unreferenced ranges. Application verifies
each tensor's metadata and payload digest. The normal tensor inventory reads
metadata without loading tensor payloads. Direct JavaScript uses the existing
offline source rewrite proof and exports to a fresh directory.

## Capabilities and limits

`neverd objdump --capabilities` prints the versioned release matrix. Each row
identifies the input family, container, profile, architecture and file kind,
with separate inspection, extraction, preview, and write columns. Structured
writes apply only within the scope listed on their row. Existing domain tools
remain available for their specialized operations.

Raw inputs require an explicit map. Archive member selection requires an
unambiguous embedded member. Thin archive entries describe external inputs.
Object Inspector can inspect selected Mach-O members of a local app bundle or
of an admitted IPA, and selected DEX files of an admitted APK. Member extraction is an explicit operation with a new output path. Use an exact
local Web producer profile for a packaged native file. For example, select
`--input-kind=web --profile=node-sea-22.15.0-elf-x64-v1` and request the
`records` table. The Bun, Wails, Tauri, and DataPack profiles use their
registered export operations and require a fresh output directory.

Interpreted unwind and debug tables, standalone export of dyld cache images,
outer firmware container formats, and native section layout changes have
separate capability entries. Electron entry relationships and CEF/WebView
descriptor links remain available in the offline Web interface. The
workbench reports a diagnostic when the requested field, profile, or range
requires a capability that is unavailable.

- [Microsoft PE/COFF format](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format)
- [ELF gABI](https://refspecs.linuxfoundation.org/elf/gabi4+/contents.html)
- [Apple Mach-O load commands](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/loader.h)
- [Apple universal binaries](https://github.com/apple-oss-distributions/xnu/blob/main/EXTERNAL_HEADERS/mach-o/fat.h)
- [Solidity metadata commitments](https://docs.soliditylang.org/en/latest/metadata.html#encoding-of-the-metadata-hash-in-the-bytecode)
- [Offline Web support](web-support-matrix.md) and [model scan](model-scan.md)

## Qualification

The Release test build exercises the actual workbench worker. Run the core
coordinate, transaction, CLI, GUI, and affected loader checks with this label
set.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-qt-object-inspector-tests \
  neverd-qt-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

The native reference harness compares stored fields and byte spans with
`llvm-readobj` and `llvm-objdump`. It uses ELF JSON for the ELF comparison and
format-specific text for PE and Mach-O. Go's `debug/elf`, `debug/pe`, and
`debug/macho` reopen the changed artifacts. The harness compares the observed
byte differences with the previewed spans and runs the same CLI plans through
the workbench. It checks PE32 and PE32+ on the qualified x86 and ARM profiles,
COFF on x86/x64/ARM/ARM64, all four ELF class and byte-order combinations,
and unsigned x64 and ARM64 Mach-O. The universal Mach-O test changes one
slice and checks that the outer headers and the other slice remain identical.

## Responsiveness baseline

The fixed local corpus contains three inert images with 24,000 named data
symbols each. The repository harness builds the corpus with Clang and LLD.
It opens the real Qt inspector offscreen and measures from constructing the
dock and starting its worker until the first header row is available. The
filter samples run through the Qt table and live worker, with two warm-ups
and 20 recorded queries. The peak RSS column is the value reported by the
OS time utility for the Qt test command. Legacy CLI timings use the existing
`headers` command as the nearest CLI comparison.

The initial measurements used macOS 15.6.1 ARM64, Apple Clang 17.0.0, LLVM
23.0.0 r26 in NeverD, Homebrew LLVM and LLD 22.1.6 for references and fixture
linking, Qt 6.12.0, CMake 3.31.4, Go 1.23.6, and Python 3.14.5.

| Image | Legacy CLI headers | Inspector CLI headers | Qt first table | Filter p50 / p95 | Peak RSS |
| --- | ---: | ---: | ---: | ---: | ---: |
| PE32+ x64 | 47.7 ms | 31.0 ms | 667 ms | 5.9 / 7.7 ms | 54.5 MiB |
| ELF64 x64 | 45.7 ms | 33.3 ms | 496 ms | 11.1 / 12.8 ms | 54.7 MiB |
| Mach-O ARM64 | 53.5 ms | 30.8 ms | 388 ms | 4.9 / 5.4 ms | 52.8 MiB |

The regression budget on this host and corpus is 1,000 ms to the first
table, 25 ms at p95 for filtering, and 80 MiB peak RSS. This budget covers
the measured fixture sizes and toolchain. The input SHA-256 values are listed
below.

- PE32+ x64 `0a5769339a140638b526fc6cc9d223dc13b5ab436415bc8272191a39d04ac0c6`
- ELF64 x64 `d0b3afe9f06d8471df859c2c54ad38b4c61bf4a5241d6603ba912ddab9b27b96`
- Mach-O ARM64 `3b3503f30d3458fd2324d8d617b4c4f92a56ca64dfbab48b8cf0523a0b0c2328`

```sh
python3 tools/neverd-qt/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-qt-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-qt-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```
