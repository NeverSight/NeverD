**Languages**: [English](object-inspector.md) | [简体中文](zh-CN/object-inspector.md) | [繁體中文](zh-TW/object-inspector.md) | [日本語](ja/object-inspector.md) | [한국어](ko/object-inspector.md) | [Français](fr/object-inspector.md) | [Deutsch](de/object-inspector.md) | [Español](es/object-inspector.md) | [Italiano](it/object-inspector.md) | [Русский](ru/object-inspector.md) | [العربية](ar/object-inspector.md)

[← Documentation index](README.md)

# Object Inspector

Object Inspector reads the stored structure of a local artifact before NeverD
starts program analysis. The CLI, the version 1 C API (`neverd_object_inspector_json_v1`), and the workbench use
the same queries, field IDs, coordinates, diagnostics, and validation rules.

## Unreal Engine version evidence

Open an asset or `Build.version` in **Object Inspector → Headers**. For a
Windows module, choose **Version Information**. The same rows are available
in the CLI and through the object inspector C API.

```sh
neverd objdump example.uasset --headers --json
neverd objdump Build.version --headers
neverd objdump Example.dll --table=version --json
```

- `summary.unreal_file` identifies an exact SHA-256 file match in the
  [fingerprint database](https://github.com/NeverSight/signatures/blob/439771a8a48f512bda1cd4870a57cb8a018dae40/engines/unreal/fingerprints.json).
  UE1 and UE2 controls are marked `out_of_scope`. Matching a file never
  identifies other files in its directory.
- `summary.unreal_serialization` lists candidate series for a little-endian
  package version prefix. A value shared by several releases or disputed
  by source tables remains ambiguous. A tag alone cannot establish UDK
  identity. This reader does not validate the rest of the asset.
- `summary.unreal_build` records a manifest declaration, including compact JSON that begins with an object key. A zero changelist
  appears as null. `summary.unreal_module` on the PE version page compares
  the fixed file version with the release branch in a single version
  resource. A disagreement is a conflict. Numeric product strings alone
  cannot identify Unreal.
- PE import rows can carry `evidence.unreal_symbol`, and export rows can
  carry `evidence.unreal_symbols`, when a decorated function name begins with a
  catalogued MSVC class/name prefix from the Unreal symbol table. An
  `import_prefix` match proves only that this module references the symbol
  through its import table. An `export_prefix` match proves only that the
  module publishes that name. ELF and Mach-O symbol rows can carry
  `evidence.unreal_symbol` when a function symbol begins with the catalogued
  Itanium class/name prefix for the same declaration; the comparison removes
  Mach-O's leading symbol underscore. An `itanium_symbol_prefix` match proves
  only that the name appears in that symbol table. Exact exported global names
  (`GEngine`, `GWorld`, `GUObjectArray` and `GUObjectClusters`, when present in
  the catalog) instead report `symbol_kind: "global"` and the catalogued type;
  their match names end in `_symbol`. None of these results locates data or an
  implementation in a stripped binary, chooses an ABI, or creates a
  machine-code pattern.

Initialize the pinned `signatures` submodule before configuring CMake to
embed its tables in the inspector. Reconfigure after initializing a missing
submodule. Without them, package and manifest reports show
`unreal_database: false` and retain stored fields without inferring a series.
These read-only results never choose an ABI or apply function names.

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

The version 1 inspection API accepts `tables` in place of `table`.
For example, `{"tables":["headers","segments"],"limit":10}` returns a
`pages` array in request order, with the first table's summary and table
list at the top level. Use 1 to 32 distinct, nonempty table names.
Sorting, filters, offset and limit apply to each page. An error in any
page fails the request. The single-table response is unchanged.

Native multi-table inspection opens the file once. When inspecting a
GBA cartridge, the pages share the save library scan for that request.

The summary lists the tables available for the selected input. Use
`--section` or `--segment` to filter a structural table and
`--range=KIND:START:SIZE` to match its stored or target ranges.
Use `--bytes=START:SIZE` to read a bounded physical file range.
The JSON schema represents coordinates as hexadecimal strings to preserve
their full precision.

**View → Review tools → Object Inspector** follows the open program or script.
Restoring the tab and opening the file work in either order. Returning to a
hidden tab preserves its table and filters. Switching targets refreshes the
page; closing the project clears it. The layout never selects a recent file
on its own.

Without a project, drop a file or folder on the page or use **Inspect object
file…** or **Inspect artifact folder…** in the command palette. While a
project is open, another drop cannot replace the inspector's target.

In an ordinary folder, the tab lists one level at a time. Filter by name
and double-click or press Enter to open an item. **Back to folder**
returns to the filtered list. An application bundle (`.app`) still opens
as one artifact.

Right-click a writable row and choose **Edit value**, double-click the row,
or press **F2** or **Enter**. Edit the value in place. Enter confirms it;
Esc cancels. For fixed-width text, keep the same number of printable ASCII
characters. **Edit as hex** accepts byte pairs of the same total width.
Enter a numeric header field in decimal or with a 0x prefix. The inspector
checks its width and uses the file's byte order. An entire record, such as
a section header, opens as hexadecimal bytes, not as the area it describes.
On mixed tables, **Find editable field** checks the current page and the
first page of each visible table. A miss does not rule out later pages.

In **Data Directories** for a PE file, each 8-byte entry holds two 4-byte
numbers: an RVA (a file offset for the certificate table) and a size in bytes.
For example, `00 50 00 00 b0 01 00 00` means RVA `0x5000` and size `0x1b0`
(432 bytes).
Double-click the address or the size to edit just that number. On a writable
entry, right-click and choose **Edit all 8 bytes** to edit the entire record.
The target ranges still refer to the original file until you open the copy.

**Details** marks original bytes with `−` and changed bytes with `+`.
**File Hex** still reads the file on disk. Use **Undo**, **Redo** or
**Restore original value** to revise a change. **Save As…** validates
and writes a new file, never over the source. A prompt protects unsaved
changes even when the inspector tab is hidden. On supported native inputs,
**Compare with original** sends the saved pair to Binary comparison. That
view compares code; **Details** shows the actual field bytes.

**Filter tables** accepts the displayed title, its English equivalent, or
the table ID. For example, `Dynamic Libraries` and `dylibs` find the same
Mach-O table in every interface language.

Choose a table, type a field filter
and press Enter, or click a column header to sort. Ties between case-insensitive
names or equal numeric values are resolved in ascending lexicographic order
by field ID, even when the primary sort is descending. **Field Hex**
opens the field's encoding. **Target Hex** opens the file data referenced by a
field. **Disassembly** requires a uniquely mapped instruction location in the
workbench's loaded input. Select a different artifact, profile, member, or
slice to refresh the applicable tables.

When you submit a field filter, the inspector clears the previous rows and
field details. If you submit another filter while the first is running, only
the latest results appear. The details pane shows the first match and stays
empty if no fields match. Previous and Next appear together when the fields
span multiple pages. They stay in place while the next page loads.

| Location | Meaning |
| --- | --- |
| File | Physical bytes in the input or the named, independently stored member |
| Slice, member | Offset relative to the selected item inside its container |
| Decoded | Offset in the decoded member or source representation |
| RVA, VA, VM | PE-relative, virtual, or profile-specific virtual address |
| PC | Instruction coordinate in the selected bytecode region |

An ELF zero-fill range has only a virtual location. A PE certificate entry
has separate file ranges for its directory encoding and certificate bytes.
A PE image with resources lists them as the Resources table, a row for each
type, name and language of its resource tree with the resource's data
range, and gives their text as the Version Information table (the fixed
file and product versions, each version string and translation), the
String Tables table (each string by its id), the Message Tables table (each
message by its id), the Manifests table, the Dialogs table (each dialog's
title, size and font, then each control by its id, with its class, text and
place), the Menus table (each item by its path through the menu, with its
command id) and the Accelerators table (each key and the command id it
sends). A Mach-O file set lists its
images as the File Set Images table; each loads on its own.

A disc image lists its volume's tree as the Files table: an ISO 9660 image
(a PlayStation disc or any other, of 2048-byte sectors or of raw 2352-byte
sectors) and the XDVDFS volume of an original Xbox disc. Each row gives an
entry's path, its size, its first sector and where its data starts in the
image, and for ISO 9660 the kind of data its record and CD-ROM XA
attributes give. Extract a file by its path or its index in the table:

```sh
neverd objdump game.bin --table=files
neverd objdump game.bin --member=/SLUS_007.70 --extract -o boot.exe
```

A file held in Form 2 sectors (XA audio, STR video) or interleaved with
others extracts from an image of raw sectors as its sector bodies, 2336
bytes of each sector past its address, the subheader first; an image of
2048-byte sectors does not keep them, and its extraction is refused. A
CD-DA track and a file recorded in more than one record are listed, and
their extraction is refused by name. A directory
reached again, a tree deeper than the path limit or a directory that
cannot be read is a diagnostic, and the rest of the tree is listed.

A Wii U module, a program (RPX) or a library (RPL), gives its header and
the record that says how to load it, each section with the size its bytes
expand to and whether they are those of the file's checksum, the functions
and variables it imports from each library, those it exports, its symbols
and its relocations. A section extracts expanded, by its name or its index
in the sections table:

```sh
neverd objdump program.rpx --table=imports
neverd objdump program.rpx --member=.rodata --extract -o rodata.bin
```

A PlayStation Vita module, a signed file (SELF) or the ELF file on its own,
gives its headers, what it is signed as and the record that describes it, its
segments with how the file stores each, the functions and variables that it
imports and exports by library, named where the public headers name them, and
its relocations. Of an encrypted module only the headers and the segment
table can be read, and a diagnostic says so. A segment extracts expanded and
as the file has it, not relocated, by its index in the segments table:

```sh
neverd objdump eboot.bin --table=imports
neverd objdump eboot.bin --member=0 --extract -o code.bin
```

A PARAM.SFO lists its values as the Parameters table, each key with its
text, number or bytes. A PlayStation 3, PSP or PS Vita package
(`\x7FPKG`) gives its header fields and its metadata packets, its content
type, flags and title id named; its entry table and files are encrypted.
A debug package's key stream follows from its header, so its Entries table
lists them and its files extract by name or index; a retail package's keys
are the console's, which the inspector does not hold. A PlayStation 4
package (`\x7FCNT`) gives its header, its Entries table, each entry named
from its ENTRY_NAMES or by its id and said to be encrypted or stored in the
clear, and the values of its PARAM.SFO; an entry stored in the clear
extracts by name or index, and an encrypted one, the PFS image of the
title's files among them, is refused.

An Image4 container, an IMG4 file or an IM4P, IM4M or IM4R on its own,
gives its Payload table (the payload's type, description and size, how it
is kept, plain, in a `complzss` header's LZSS or as LZFSE, the size it
decodes to and its payload properties), the Keybags of an encrypted
payload, the Manifest's MANP properties and each image's, and the Restore
Info. Extract the payload decoded (`--member=payload`) or as the file keeps
it (`--member=stored`); an encrypted payload extracts only as kept, since
its keys are the device's. A payload that is a Mach-O image, as a kernel
cache is, also loads for decompiling: `neverd decompile kernelcache.im4p
--archive-member=com.apple.kernel` reads that image of its file set.

The original PlayStation's pictures and sounds decode as the console's GPU
and SPU read them. A TIM lists its pictures, one for each palette of a
picture of 4-bit or 8-bit indices, and one picture of 16-bit or 24-bit
colours; extract one by its palette as a PNG file, where the colour 0x0000
draws nothing and a colour that asks for semi-transparency is half
transparent, as the GPU's first blending mode draws it. A VAG lists its
sound, and extracts as a WAV file of 16-bit samples to the block whose end
flag stops the voice, its ADPCM blocks decoded as DuckStation's SPU decodes
them: each filter's two shares floored apart, the history clamped, a range
of 13 to 15 acting as 9 and a filter past the SPU's five predicting
nothing. The Media table finds
both kinds within a file of any kind, as games keep them in their archives,
each by its offset; extract one by its index in that table. A stream of
CD-ROM XA sectors, as sector bodies of 2336 bytes or raw sectors of 2352,
lists its audio channels by file and channel number, and each decodes to a
WAV file, mono or stereo at 37800 or 18900 Hz, decoded as the SPU's blocks
are with the XA decoder's four filters; a channel of 8-bit ADPCM or with
emphasis, which the public descriptions leave open, is refused:

```sh
neverd objdump DATA.BIN --table=media
neverd objdump DATA.BIN --table=media --member=3 --extract -o picture.png
neverd objdump FACE.TIM --member=1 --extract -o face-palette1.png
neverd objdump game.bin --member=/MOVIES/INTRO.STR --extract -o intro.xa
neverd objdump intro.xa --member=0 --extract -o intro.wav
```
A compressed member can have a physical storage range for its compressed
bytes and decoded offsets for a member's fields. The same slice-relative
offset in two slices identifies two different physical ranges.

## CLI plans and export

```sh
neverd objedit sample.o --new-plan > changes.json
neverd objedit sample.o --plan changes.json
neverd objedit sample.o --plan changes.json --apply -o sample.edited.o
neverd objdump library.a --member=0 --extract -o member.o --json
```

A v1 plan binds to the original SHA-256 and profile, including any selected
slice, EVM contract, and hardfork. A byte-preserving field operation includes
the stable `field` ID and equal-width `old_bytes` and `new_bytes` in hexadecimal.
In the workbench, editing a value supplies these details automatically.
The CLI still accepts explicit plans. Exports require a new destination.
The exporter reopens its temporary output before publication and leaves
the input unchanged.

Rows with a `copy_edit` descriptor support a separate fixed-width copy operation.
Use `kind: "stored_field"` with its `table` and the field ID and byte strings
above. The worker looks the field up again; the client cannot choose a file
offset or redirect the operation to the field's target. This applies to
stored headers and supported records of standalone PE, COFF, ELF and thin
Mach-O inputs. Derived values, ambiguous storage and certificate data are
not writable fields. Changing a header does not convert a file to another
format. An invalid reparse or changed file identity prevents publication.

For a PE with a certificate table, confirm each export in the workbench.
The request (not the plan) must set `acknowledge_signature_impact` to true.
A changed copy reports `signature_impact: "may_be_invalid"`. The operation
neither verifies nor renews a signature. Other signed inputs are excluded.
The original `editable` flag continues to describe the metadata operation.

In a supported unsigned PE, the optional header's `MajorImageVersion` and
`MinorImageVersion` accept values from 0 to 65535. In eligible version
resources, the fixed `FileVersion` and `ProductVersion` accept `a.b.c.d`
with each part in the same range. This changes only the fixed numbers,
not the similarly named strings.

The native structured writers admit an unsigned PE NeverD overlay record, a
linker-removed COFF metadata section, a nonallocated ELF NeverD note, and an
unsigned Mach-O NeverD note in a qualified thin file or selected universal
slice. A `mapped_bytes` operation supplies a `va` and equal-width old and new
hexadecimal bytes. Mapped edits use the existing loader and byte overlay for
admission, including its relocation and mapping checks. Metadata and mapped
operations cannot modify signed native files. Read the `changes` list for the
exact differing bytes. A nonzero PE checksum is refreshed unless explicitly
edited. An empty byte-preserving plan copies the entire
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
with separate inspection, extraction, preview, and write columns. For a
fixed-width copy, check each field's `copy_edit` descriptor separately; the
matrix below describes the original metadata writers. Existing domain tools
remain available for their specialized operations.

Raw inputs require an explicit map. Archive member selection requires an
unambiguous embedded member. Thin archive entries describe external inputs.
Object Inspector can inspect selected Mach-O members of a local `.app` bundle or
of an admitted IPA, and selected DEX files of an admitted APK. Member extraction
is an explicit operation with a new output path. Use an exact local Web producer
profile for a packaged native file. For example, select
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

### Release matrix v1

This snapshot comes from the Release SDK with offline Web and JavaScript
enabled. The executable reports availability for its own build.

| Family | Container and profile | Architecture | File kind | Inspect | Extract | Preview | Write | Scope |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| native | pe / pe32 | i386,thumb | image | Yes | — | Yes | Yes | Unsigned images with a NeverD overlay metadata record |
| native | pe / pe32+ | x86_64,aarch64 | image | Yes | — | Yes | Yes | Unsigned images with a NeverD overlay metadata record |
| native | pe / pe32,pe32+ | riscv32,riscv64 | image | Yes | — | — | — | UEFI subsystem with loader-admitted machine type |
| native | coff / coff | x86,x86_64,arm,aarch64 | object | Yes | — | Yes | Yes | Dedicated unreferenced linker-removed user metadata |
| native | coff / bigobj | x86,x86_64,arm,aarch64 | object | Yes | — | — | — | BigObj structured output is pending |
| native | elf / elf32-le | file-machine | object,executable,shared | Yes | — | Yes | Yes | Standalone nonallocated NeverD ET_REL notes |
| native | elf / elf32-be | file-machine | object,executable,shared | Yes | — | Yes | Yes | Standalone nonallocated NeverD ET_REL notes |
| native | elf / elf64-le | file-machine | object,executable,shared | Yes | — | Yes | Yes | Standalone nonallocated NeverD ET_REL notes |
| native | elf / elf64-be | file-machine | object,executable,shared | Yes | — | Yes | Yes | Standalone nonallocated NeverD ET_REL notes |
| native | macho / thin | x86_64,arm64 | object,image | Yes | — | Yes | Yes | Unsigned, bounded NeverD LC_NOTE payload |
| native | macho / universal | x86_64,arm64 | container | Yes | — | Yes | Yes | Exact selected slice, unsigned note payload |
| native | macho / thin,universal | i386,arm64e,x86_64h | object,image,container | Yes | — | — | — | Read stored structures for the selected CPU subtype |
| native | macho / fileset | x86_64,arm64,arm64e | container | Yes | — | — | — | Each image a base kernel collection names, on its own |
| native | archive / ar | member | container | Yes | Yes | — | — | Embedded members only |
| native | archive / thin-ar | member | container | Yes | — | — | — | External member records only |
| native | raw / explicit-mapping | selected | image | Yes | — | — | — | Explicit processor and file/VA extent |
| native | dyld-cache / shared-cache | arm64e | cache | Yes | — | — | — | Main cache and subcache coordinates |
| native | firmware / extracted-members | selected | image | Yes | — | — | — | Select the extracted image or raw mapping |
| native | firmware / outer-container | selected | container | — | — | — | — | No common outer writer or container reader |
| native | ne / windows,os2 | x86-16 | image | — | — | — | — | [Module listing and AX result recovery](ne.md) with `neverd ne` |
| native | xbe / retail,debug,chihiro,beta | i386 | image | — | — | — | — | Sections and kernel imports loaded by neverd decompile |
| native | psx / ps-x-exe | mipsel | image | — | — | — | — | Program and zero-filled region loaded by neverd decompile |
| native | esp / esp32,esp32-s2,esp32-s3,esp32-c2,esp32-c3,esp32-c6,esp32-h2 | xtensa,riscv32 | image | — | — | — | — | Checked segments loaded by neverd decompile |
| native | rpx / rpx,rpl | powerpc | executable,shared | Yes | Yes | — | — | Sections as they expand, imports, exports, symbols and relocations; loaded by neverd decompile |
| native | vita / self,elf | arm | executable,image | Yes | Yes | — | — | Module record, segments as they expand, imports, exports and relocations; loaded by neverd decompile |
| native | psx-disc / iso9660,raw-mode1,raw-mode2 | mipsel | container | Yes | Yes | — | — | Files of the volume's tree; the boot file loaded by neverd decompile |
| native | xbox-disc / xdvdfs | i386 | container | Yes | Yes | — | — | Files of the volume's tree; default.xbe loaded by neverd decompile |
| native | img4 / img4,im4p,im4m,im4r | — | container | Yes | Yes | — | — | Payload, keybags, manifest and restore info; the payload decoded or as kept, a Mach-O one loaded |
| native | iso9660 / iso9660,raw-mode1,raw-mode2 | — | container | Yes | Yes | — | — | Files of the primary volume's tree |
| native | param-sfo / psf | — | metadata | Yes | — | — | — | Typed values of a PlayStation title's PARAM.SFO |
| native | ps-pkg / ps3,psp-vita | — | container | Yes | Yes | — | — | Header and metadata; a debug package's entries and files, whose key stream needs no key |
| native | orbis-pkg / ps4 | — | container | Yes | Yes | — | — | Header, entries and PARAM.SFO; entries stored in the clear extracted |
| native | ps-tim / 4bpp,8bpp,16bpp,24bpp,mixed | — | image | Yes | Yes | — | — | Pixels and palettes; each palette's picture as PNG |
| native | ps-vag / vagp | — | sound | Yes | Yes | — | — | SPU ADPCM blocks; the sound as WAV |
| native | xa-audio / bodies-2336,raw-2352 | — | sound | Yes | Yes | — | — | Audio channels of CD-ROM XA sectors, each as WAV |
| native | media-scan / tim,vag | — | scan | Yes | Yes | — | — | TIM pictures and VAG sounds within any file, each as PNG or WAV |
| sbf | elf / v0 | sbf | program | Yes | — | Yes | Yes | Nonloaded NeverD note with matched legacy VM layout |
| sbf | elf / v1,v2,v3,v4 | sbf | program | Yes | — | — | — | Writer qualification pending for these versions |
| evm | bytecode / raw,hex | evm | program | Yes | — | Yes | Yes | Empty plan copies the original bytes |
| evm | bytecode / compiler-json | evm | program | Yes | — | Yes | Yes | Allowlisted local annotation field |
| model | gguf / standalone | — | model | Yes | — | Yes | Yes | Exact copy or existing template reconstruction |
| model | gguf / split | — | model | Yes | — | — | — | Split declarations and completeness |
| model | safetensors / single,shard,index | — | model | Yes | — | — | — | Static tensor and member inventory |
| model | onnx / graph,external-data | — | model | Yes | — | — | — | Static graph and external data inventory |
| model | checkpoint / static-inventory,companion-metadata | — | model | Yes | — | — | — | Static package inventory |
| web | source / direct-js | — | source | Yes | — | Yes | Yes | Verified local source rewrite receipt |
| web | source / html,source-map | — | source | Yes | — | — | — | Offline document and mapped coordinates |
| web | archive / tar,tgz,zip | — | container | Yes | — | — | — | Archive member evidence |
| web | archive / asar | — | container | Yes | — | — | — | ASAR packed and declared member evidence |
| web | desktop / bun | x86_64,aarch64 | elf,macho,pe | Yes | Yes | — | — | Qualified Bun regions, modules and local export |
| web | desktop / node-sea-22.15.0-blob-le64-v1 | — | blob | Yes | — | — | — | Explicit Node SEA preparation blob |
| web | desktop / node-sea-22.15.0-elf-x64-v1,node-sea-22.15.0-elf-arm64-v1 | x86_64,aarch64 | elf | Yes | — | — | — | ELF SEA resource |
| web | desktop / node-sea-22.15.0-macho-x64-v1,node-sea-22.15.0-macho-arm64-v1 | x86_64,aarch64 | macho | Yes | — | — | — | Mach-O SEA resource |
| web | desktop / node-sea-22.15.0-pe-x64-v1,node-sea-22.15.0-pe-arm64-v1 | x86_64,aarch64 | pe | Yes | — | — | — | PE SEA resource |
| web | desktop / pkg-5.8.1-uncompressed-vfs-v1 | x86_64,aarch64 | container | Yes | — | — | — | Static VFS members and stores |
| web | desktop / nexe-4.0.0-rc.7-eof-resources-v1 | x86_64 | container | Yes | — | — | — | End-of-file resource index |
| web | desktop / wails-2.11.0-go-1.25.7-linux-x64-elf-embedfs-v1 | x86_64 | elf | Yes | Yes | — | — | Producer-specific Go assets |
| web | desktop / wails-2.11.0-go-1.25.7-windows-x64-pe-embedfs-v1 | x86_64 | pe | Yes | Yes | — | — | Producer-specific Go assets |
| web | desktop / tauri-phf-0.10-macho-x64-five-store-brotli-v1 | x86_64 | macho | Yes | Yes | — | — | Explicit native initializer and bounded Brotli evidence |
| web | desktop / chromium-datapack-v5-v1,msedge-webview2-datapack-v5-u32-v1 | — | pak | Yes | Yes | — | — | Explicit resource table profile |
| web | desktop / electron-40-package-entry-candidates-v1 | — | directory | — | — | — | — | Manifest and runtime entry evidence stays in the Web interface |
| web | desktop / cef-webview-local-resource-descriptor-v1 | — | descriptor | — | — | — | — | Descriptor-linked asset and native selection stays in the Web interface |
| jvm | class,jar / class,multi-release | jvm | bytecode | Yes | — | — | — | Static members and code ranges |
| jvm | source / java | jvm | source | Yes | Yes | — | — | Original admitted source records |
| python | pyc,pyinstaller / static-inventory | cpython | bytecode | Yes | — | — | — | Select Python for embedded executables |
| python | source / py | cpython | source | Yes | Yes | — | — | Original admitted source records |
| lua | lua,luajit,luau / binary-chunk | selected | bytecode | Yes | — | — | — | Explicit dialect when required |
| lua | source / lua,luau | selected | source | Yes | Yes | — | — | Original admitted source records |
| android | apk / zip32 | dalvik,file-machine | application | Yes | Yes | — | — | Select a stored member or admitted DEX |
| android | dex,smali / standalone | dalvik | bytecode | Yes | — | — | — | Static Dalvik classes and code ranges |
| ios | ipa,app / static-inventory | member | application | Yes | Yes | — | — | Member inventory and selected native image |
| native | pe,elf,macho / unwind,debug | selected | table | — | — | — | — | Qualified raw tables are available, interpreted unwind and debug projections are pending |
| native | pe,elf,macho / layout-changing | selected | edit | — | — | — | — | Native section re-layout is unqualified |

## Qualification

The qualified implementation revision is `c074912d1f87daf935a9a9c3fc0a25f5c612bc06`.
The Release test build exercises the actual workbench worker. Run the core
coordinate, transaction, CLI, GUI, and affected loader checks with this label
set.

```sh
python3 scripts/build.py build-release --config Release --parallel 4 \
  --target NeverDObjectInspectorTests neverd-gui-object-inspector-tests \
  neverd-gui-model-scan-tests NeverDBytePatchTests NeverDNativeBufferTests \
  NeverDPEHeaderMappingTests NeverDSBFLoaderTests
ctest --test-dir build-release -C Release --no-tests=error --output-on-failure \
  -L '^(NeverDObjectInspectorTests|ObjectInspector|NeverDBytePatchTests|NeverDNativeBufferTests|NeverDPEHeaderMappingTests|NeverDSBFLoaderTests|Model)$'
```

The native reference harness compares stored fields and byte spans with
`llvm-readobj` and `llvm-objdump`. It uses ELF JSON for the ELF comparison and
format-specific text for PE and Mach-O. Go's `debug/elf`, `debug/pe`, and
`debug/macho` reopen the changed artifacts. The harness compares the observed
byte differences with the previewed spans and replays CLI plans through
the Qt worker client and back through the CLI. A separate workbench test
compares a directly edited copy with the CLI output. It checks PE32 and PE32+ on the qualified x86 and ARM profiles,
COFF on x86/x64/ARM/ARM64, all four ELF class and byte-order combinations,
and unsigned x64 and ARM64 Mach-O. The universal Mach-O test changes one
slice and checks that the outer headers and the other slice remain identical.

The macOS ARM64 Release run passed all 125 selected tests. The independent
harness completed 18 bidirectional plan replays, including EVM annotations,
GGUF reconstruction, and local JavaScript rewriting. The core SBF tests
also verified all five admitted ELF version layouts and compared the resolved
legacy VM image before and after the v0 note edit.

## Unreal Engine Build Identity

For opened PE, ELF, and Mach-O binaries (as well as `Build.version` manifests), Object Inspector reports a dedicated `summary.engine_build_identity` object kept separate from MSVC Rich header toolchain metadata, Unreal asset serialization versions, and module Build IDs.

- **States**: `exact` (binary evidence matches a verified official UE4/UE5 or UDK release table entry, or consistent binary evidence agrees with an adjacent `Build.version`), `declared_only` (manifest-only or binary strings/patterns with no official release match or corroborating manifest), `conflict` (evidence sources disagree or contradict the official table), and `unknown` (no usable evidence; a module `BuildId` alone never becomes a release version).
- **Static evidence**: architecture-independent UTF-16LE and ASCII full version strings (including early UE4 `+UE4` and custom studio branches), branch strings (UE4, UE5, and future UE6+), UE3/UDK build strings, PE `VS_VERSION_INFO` (`VS_FIXEDFILEINFO` + `StringFileInfo` with Unreal provenance checks, including UE3 `1.0.<GEngineVersion>.0`), `EngineVersionStrings` accessor triplets (x86-64 `lea rax,[rip]; ret` with Clang multi-byte NOP support, x86-32 `mov eax, imm32; ret`, and AArch64 `adrp+add+ret`), `FEngineVersionBase` immediate stores (x86-64, x86-32, and AArch64 `movz/movk + str/strh/str`), and adjacent `Build.version` cross-checks.
- **Scope & table maintenance**: Covers PE (x86-64, x86-32), ELF (x86-64, AArch64, ARMv7), and Mach-O (including Universal/Fat slices) across UE3/UDK, early UE4 (4.0+), UE 4.18–5.9, and future UE 5.10+/UE6+ (newer versions not yet in the table report `declared_only` rather than `unknown`). Packed or heavily obfuscated binaries remain out of scope. Official release rows live in `lib/object/UnrealReleaseTable.inc` (following the same checked-in `.inc` pattern as `lib/loader/COFF/RichCompIds.inc`); to add a new release, append one struct row with a public source URL comment and rebuild.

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
the measured fixture sizes and toolchain. The qualified implementation met the budget in a repeat run.

| Image | Qt first table | Filter p50 / p95 | Peak RSS |
| --- | ---: | ---: | ---: |
| PE32+ x64 | 225 ms | 3.2 / 3.4 ms | 52.5 MiB |
| ELF64 x64 | 243 ms | 6.2 / 7.7 ms | 54.6 MiB |
| Mach-O ARM64 | 240 ms | 3.3 / 3.4 ms | 53.2 MiB |

The input SHA-256 values are listed below.

- PE32+ x64 `0a5769339a140638b526fc6cc9d223dc13b5ab436415bc8272191a39d04ac0c6`
- ELF64 x64 `d0b3afe9f06d8471df859c2c54ad38b4c61bf4a5241d6603ba912ddab9b27b96`
- Mach-O ARM64 `3b3503f30d3458fd2324d8d617b4c4f92a56ca64dfbab48b8cf0523a0b0c2328`

```sh
python3 tools/neverd-gui/benchmarks/object_inspector_bench.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --linker-directory /path/to/lld/bin \
  --corpus build-release/object-inspector-corpus \
  --output build-release/object-inspector-benchmark.json --revision "$(git rev-parse HEAD)"
python3 tools/neverd/tests/object_inspector_reference_test.py \
  --neverd build-release/bin/neverd \
  --qt-test build-release/bin/neverd-gui-object-inspector-tests \
  --llvm-directory /path/to/llvm/bin --corpus build-release/object-inspector-corpus
```
