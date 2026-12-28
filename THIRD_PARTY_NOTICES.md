# Third-Party Notices

## NeverD Collab

The optional Rust service adapts parts of Hugging Face and contributors'
[msgboard](https://github.com/huggingface/msgboard/tree/5180cfec173cfc3224d4461b9f18e0fe63bf0295)
under the [Apache License 2.0](tools/neverd-collab/MSGBOARD-LICENSE).
It uses a different schema, account provisioning, HTTP API and snapshot
storage. See the [port notice](tools/neverd-collab/NOTICE). No Python
runtime, upstream browser assets or fonts are included.

## Harness terminal interface

The terminal client builds the [NeverSight fork](https://github.com/NeverSight/FTXUI)
of [FTXUI](https://github.com/ArthurSonzogni/FTXUI) by Arthur Sonzogni and
contributors from the `third_party/FTXUI` submodule. The fork preserves line
endings during bracketed paste, displays editable tabs and joins UTF-16
surrogate pairs across Windows console reads. Its MIT license is installed
at `share/neverd/licenses/FTXUI/LICENSE`.

When available, the terminal uses the system's [GNU FriBidi](https://github.com/fribidi/fribidi)
for bidirectional display and Arabic shaping. FriBidi is distributed under
the GNU Lesser General Public License, version 2.1 or later.

## Desktop fonts

The desktop embeds unmodified Noto Sans, Noto Sans Arabic, Noto Sans Symbols 2,
the Noto Sans CJK collection and JetBrains Mono NL under the SIL Open Font
License 1.1. [Source revisions, hashes and original license notices](tools/neverd-gui/resources/fonts/README.md)
are kept with the font resources. The notices also ship beside the executable
under `licenses/fonts` and in installed desktop packages.

## Desktop icons

Most desktop icons are [Codicons](https://github.com/microsoft/vscode-codicons),
the icons of Visual Studio Code, © Microsoft Corporation, used unmodified under
the Creative Commons Attribution 4.0 International license (CC BY 4.0). The
[license text](tools/neverd-gui/resources/icons/Codicons-LICENSE.txt),
[package version, source revision and hashes](tools/neverd-gui/resources/icons/README.md)
are kept with the icon resources, and *About NeverD* credits the icons and
links the license. The notices also ship beside the executable under
`licenses/icons` and in installed desktop packages. The license grants no rights
to Microsoft's names, logos or trademarks. The icons for operand formats are
glyph outlines of the JetBrains Mono NL font above. The logo, quick start
glyphs and other custom controls are NeverD's.

The workbench caption uses Microsoft's `chrome-close`. NeverD Harness uses
the same Codicons release and license. [Harness glyphs](tools/neverd-harness-gui/ui/Codicons.js)
retain the upstream SVG path data, combined by glyph and tinted for the current
theme in Qt Quick. Comments identify each original icon. Notices and license
are embedded in Harness and installed under `share/neverd-harness-gui/licenses/icons`.

[Harness file icons](tools/neverd-harness-gui/ui/Seti.js) use
[Seti](https://github.com/jesseweed/seti-ui/tree/2d6c5e68b4ded73c92dac291845ee44e1182d511)
by Jesse Weed, distributed in
[Visual Studio Code](https://github.com/microsoft/vscode/tree/fd90a6deb021003d28f232fd2199a70348aa3d28/extensions/theme-seti)
by Microsoft. [Both MIT notices](tools/neverd-harness-gui/resources/Seti-LICENSE.txt)
ship with the icon licenses above. The [offline importer](scripts/import_harness_seti.py)
pins the theme and font hashes, converts the glyphs to centered vector paths
and combines the theme associations with the built-in language manifests.
Harness adapts the ink for contrast and supplies additional reader suffixes.
This does not grant rights to any trademarks.

## SQLite

The SDK and desktop share a native NDDB reader built with the unchanged SQLite
3.54.1 amalgamation. Its archive is pinned by SHA-256. Source provenance and the
public-domain dedication are preserved in
[`LICENSES/sqlite/SOURCE.md`](LICENSES/sqlite/SOURCE.md), installed under
`share/neverd/licenses/sqlite`. Loadable extensions are disabled. The GUI writer
continues to use Qt SQL's driver and Qt's distributed notices.

## Monty

NeverD Harness ships a native build of Pydantic's Monty interpreter for local
calculations. Its source is the `third_party/monty` submodule, the `neverd`
branch of the [NeverSight fork](https://github.com/NeverSight/monty). That
branch carries upstream release 1.8.0b2, commit
`6c4fbacaa05e9b096a5c6785f9e3c68129d47f95`, with upstream's bytearray pull
request merged, and NeverD's
additions for analysis scripts: the `struct` and `zlib` modules, `fractions`,
user ordering methods and `randint` bounds of any size. The interpreter embeds
modules of the CPython standard library and typeshed stubs. Its license file,
Monty's MIT license followed by the Python Software Foundation license and
the typeshed licenses, and the build-generated CycloneDX component inventory,
with the fork commit and the executable hash, are installed under
`share/neverd-harness/licenses/monty`.
[License](tools/neverd-harness/runtime/Monty-LICENSE.txt).

## Capstone

NeverD links the Capstone fork at the exact submodule revision recorded by its
source commit. The Windows Web product includes the original license set and
contributor credits from `third_party/capstone/LICENSES` and `CREDITS.TXT` under
`share/neverd/licenses/capstone`; the product receipt records that source
revision. The fork's original license and component notices remain applicable.

## toml++

NeverD Harness uses the MIT-licensed toml++ 3.4.0 to read Codex configuration
without replacing existing server entries. The upstream license is installed
under share/neverd/licenses/tomlplusplus.
[Upstream source and notice](https://github.com/marzer/tomlplusplus/tree/v3.4.0)

## JSON Schema Validator

NeverD Harness uses the MIT-licensed Modern C++ JSON Schema Validator 2.3.0
for structured headless output. The build pins the archive by SHA-256 and
installs its upstream license under share/neverd/licenses/json-schema-validator.
[Upstream source and notice](https://github.com/pboettch/json-schema-validator/tree/2.3.0)

## nlohmann JSON

The native C++ worker and offline web MCP transport use the header-only
nlohmann JSON 3.11.3 library. Both use the existing pinned release archive,
SHA-256 `d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d`.
The unchanged [MIT notice](LICENSES/nlohmann-json/LICENSE.MIT) is staged
beside both executables and installed under `share/neverd/licenses`.
No external JSON executable or language runtime is invoked.

## GNU C Library

On Linux x86-64 the program `neverd` contains the parts it uses of the
[GNU C Library](https://www.gnu.org/software/libc/) of the system it is built
on, Copyright (C) the Free Software Foundation, Inc. and others, under the
GNU Lesser General Public License, version 2.1 or later. The build writes a
notice with the library's version and where its source is
([template](LICENSES/glibc/SOURCE.md.in)) and stages it beside the program and
in installed licenses, together with the [license](LICENSES/glibc/COPYING.LIB)
and the [notices of parts with other owners](LICENSES/glibc/LICENSES). Who
distributes such a program provides that source as the license asks.
`neverd-cli`, `libneverd` and the other programs load the system's library,
and so does `neverd` built with `-DNEVERD_STATIC_ENTRY=OFF`.

## mimalloc

Linux and macOS executables embed the NeverSight mimalloc fork's single-object
allocator by default. Windows MSVC ABI builds ship its shared allocator and the
architecture-matched redirection DLL from the same source snapshot. Original
Microsoft Research and Daan Leijen copyrights and the MIT license remain intact.
See [the fork source](https://github.com/NeverSight/mimalloc) and
[the source notice](LICENSES/mimalloc/SOURCE.md).

Each build resolves the fork's default branch, currently `main3`, and records
its exact commit and archive SHA-256 in `neverd-dependency-inputs.json`. The build
stages and installs the license from that source. NeverSight's 2026-10-19 change
normalizes tiny allocations in the macOS allocator override before size-class
selection and debug padding, preserving the platform minimum required by
libffi during embedded CPython ctypes initialization. The fork retains the
upstream macOS fork callbacks. No local backport or old release is selected.

The executable-level integration follows NeverC's host allocator design in
`neverc/cmake/modules/AddMimalloc.cmake` at revision
`52e83efb3e3902c97130b9e3c83611080fa18ac4` (Copyright (C) 2026 NeverC contributors,
AGPL-3.0-only, [project source](https://github.com/NeverSight/NeverC)). NeverD
uses object linkage on Unix and DLL redirection on Windows, confines allocator
selection to executables, verifies
archive bytes and expands sanitizer detection. No NeverC compiler or generated
program runtime is included.

## Ada URL parser

Offline import-map analysis embeds the unchanged C++ Ada 4.0.0 URL parser at
`b12a893a45809da8103bb4f1e2f6f5ee13f9100b`. NeverD selects its MIT license and
preserves the Ada, included Ada IDNA and Unicode notices under
[`LICENSES/ada`](LICENSES/ada/README.md). The build pins the archive hash and
compiles source directly; no upstream generator, tool or JavaScript runtime
is invoked. URLPattern and its regex backend are excluded.

## ASAR format reference and preserved fixtures

The independent C++ reader follows the Pickle, filesystem and integrity
format written by `electron/asar` at commit
`e4fb057678562b7b6170699a046d983ae6d31cb8`. Five unchanged test archives and one
independent original member from that commit are retained as inert test data.
No upstream JavaScript/TypeScript implementation or external ASAR executable
is run or embedded. The original MIT notice is preserved in
[`LICENSES/asar/LICENSE.md`](LICENSES/asar/LICENSE.md); exact paths and hashes
are recorded in the [fixture manifest](unittests/web/fixtures/asar/README.md).
The source commit is a development tree, not an authenticated writer release.

## ICU archive path policy

The optional ASAR and package tar readers link native ICU4C 77.1 common/data libraries for
NFC normalization and full case folding, with Unicode 16.0 runtime checks.
The full upstream Unicode License V3 and bundled third-party notices are
preserved in [`LICENSES/icu/LICENSE`](LICENSES/icu/LICENSE), matching
[`release-77-1/LICENSE`](https://github.com/unicode-org/icu/blob/release-77-1/LICENSE).
NeverD calls the library in process; no ICU command-line utility is invoked.
ASAR and enabled ICU notices are staged beside libneverd and inside the SDK,
and installed under `share/neverd/licenses`. ICU runtime packaging and other
host qualification remain separate release requirements.

## Hermes JavaScript parser

The optional native JavaScript analysis feature embeds the parser, AST and
support libraries from Meta Hermes at revision
`602befee340da188ea1560cde7a9cc33e6b180dc`. It does not link the Hermes VM or
invoke JavaScript tools. Primitive Number formatting also uses the embedded
support/dtoa library. The archive is pinned by SHA-256
`6c615757374850ccb99991c4536aaf86ac0973661b1ae18aac45d2ca85143153`.
See the [upstream source](https://github.com/meta/hermes/tree/602befee340da188ea1560cde7a9cc33e6b180dc)
and preserved [license set](LICENSES/hermes).

Hermes is Copyright (c) Meta Platforms, Inc. and affiliates, under the MIT
license. Its LLVH and regular-expression support retain LLVM-derived licenses;
its dtoa dependency retains David M. Gay and Lucent Technologies' notices.
These libraries contain their original C/C++ sources. NeverD's new parser
integration, analysis and adapter implementation is C++.

`lib/web/hermes-overlay/hermes/Support/Allocator.h` preserves the upstream
header and adds an allocation-budget hook, dated 2026-10-10. The custom CMake
integration also generates a private copy of `JSParserImpl.cpp` with one
source-location fix: async-arrow rest parameters retain the original spread
node's parser-owned source range. It requires the pinned code to match exactly
once, retains upstream notices, and does not modify the fetched sources.
The 2026-10-11 C++ extension adds resource-declaration grammar, preserves the
`using`/`await using` ESTree kinds and validates their names/async contexts in
the private semantic-validator copy. Its private lexer header also restores
newline state during lookahead backtracking. These edits are recorded with
exact-match anchors in `cmake/hermes-parser/Patches.cmake`; all copies retain
their upstream notices. NeverD's added grammar is in
`lib/web/HermesResourceDeclarations.inc`. The parser profile is
`hermes-602befee-js-v3`.
The integration selects the parser dependency graph and excludes upstream VM,
tool and test targets. Enabled builds stage the license set beside libneverd,
inside the SDK and under the installed `share/neverd/licenses/hermes`.

## Z3

The optional solver backend (`NEVERD_ENABLE_Z3`) uses Z3 under the MIT license.
The default FetchContent provider builds the unmodified 4.13.3 sources at
revision `54d30f26f72ce62f5dcb5a5258f632f84858714f`; a system-library provider is
also available. The original copyright and license are preserved in
[LICENSES/Z3.txt](LICENSES/Z3.txt) and staged under `licenses/z3` beside enabled
binaries and in the SDK. See the [upstream source](https://github.com/Z3Prover/z3/tree/54d30f26f72ce62f5dcb5a5258f632f84858714f).

## Unicorn Engine

The optional Windows driver emulator (`NEVERD_ENABLE_DRIVER_EMULATION`) links
the repository's pinned `third_party/unicorn` CPU engine. Semantic tests also
use this dependency. Unicorn is based on QEMU; its README identifies the
engine's license as GPLv2. Component-specific notices and licenses remain in
the original source files.

See [Unicorn's license](third_party/unicorn/COPYING),
[authors](third_party/unicorn/AUTHORS.TXT),
[credits](third_party/unicorn/CREDITS.TXT),
[third-party notices](third_party/unicorn/THIRD_PARTY_NOTICES.md), and
[QEMU's licensing description](third_party/unicorn/qemu/LICENSE).
Enabled builds stage these notices and the dependency's GPL/LGPL texts under
`licenses/unicorn` beside the binaries and in the staged SDK. NeverD's project
license does not replace these dependency notices.

The pinned NeverSight fork includes the original 2026-09-30 exception-delivery
fix by NeverD contributors: x86 interrupt hooks acknowledge the in-flight
exception before resumption, preventing unrelated later faults from becoming
double faults. The change and original regression tests are preserved in
[commit cf40fa2c](https://github.com/NeverSight/unicorn/commit/cf40fa2c3ccdd90ab7cbb4ff060d9e07921aa3ae).
The modified QEMU file retains its original LGPL notice.

The fork also includes the original 2026-09-30 SSE denormal-status fix by NeverD
contributors. The x86 arithmetic helpers report MXCSR.DE for subnormal inputs
without changing the shared SoftFloat model for other architectures, and retain
NaN, divide-by-zero and negative-square-root priority. Original regressions and
the dated modification notice are preserved in
[commit 16c0b3fd](https://github.com/NeverSight/unicorn/commit/16c0b3fd9486b598287ad79553768ed44805e217).
The modified SSE helper retains its original LGPL notice. The instruction
semantics were checked against the
[Intel floating-point reference](https://www.intel.com/content/www/us/en/developer/articles/technical/floating-point-reference-sheet-for-intel-architecture.html)
and independently executed host instructions; no reference implementation was
copied into NeverD.

The original 2026-10-04 SSE MIN/MAX DAZ correction by NeverD contributors is
preserved in [commit 16676651](https://github.com/NeverSight/unicorn/commit/16676651a4655bd486ae483f329e0550be09863b).
The x86 helpers normalize the selected subnormal payload to signed zero when
DAZ is enabled, retaining source-order, NaN and sticky-status behavior. Original
unit fixtures are in `tests/unit/x86_sse_minmax_daz.def`; the modified helper
retains its original LGPL notice and a dated change notice. Shared SoftFloat
code is unchanged.

The fork includes the original 2026-09-30 pre-entry cancellation fix by NeverD
contributors. The TCG entry boundary honors an engine stop even when CPU startup
has reset its exit flag. Original x64, ARM32 and ARM64 regressions control only
thread scheduling and public engine APIs, and check zero guest effects and an
independent subsequent run. The original QEMU notice and dated modification
notice are preserved in
[commit 9cbcf76a](https://github.com/NeverSight/unicorn/commit/9cbcf76a1eb74d200dca6a9d6cee3200e47e9743).


The fork also includes the original 2026-10-04 bounded single-step fix by NeverD
contributors, pinned at [commit df88be77](https://github.com/NeverSight/unicorn/commit/df88be772cfdffae7b1b930a47171d7c063f70dd).
A count-one run uses a one-instruction translation block and stops before
fetching a successor. Original public-API tests cover page tails, branches,
self-loops, ARM64 MMU successor faults, fault retention and code-store commitment on x64/ARM32/ARM64 as
applicable. The QEMU copyright/license and dated modification notice remain
in the modified source file.

The original 2026-10-04 EVEX register-prefix correction is preserved in
[commit 10d315e0](https://github.com/NeverSight/unicorn/commit/10d315e01526b2fb370a8646b13f4246b9b71694).
APX extends the U field only for memory indexing; register forms retain their
reserved-bit check. The decoder retains its original QEMU license notice.
The [Intel APX specification](https://cdrdv2.intel.com/v1/dl/getContent/784266)
and independent Linux x64 observations also distinguish legacy ROUNDPS
alignment faults from scalar/VEX page faults in the original regression tests.

## Swift runtime ABI declarations

`lib/loader/Swift/SwiftRuntimeDeclarations.inc` derives fixed C and Swift ABI declarations
from Swift's `include/swift/Runtime/RuntimeFunctions.def`, revision
`9215272a4725957dfabdd14e1ca76c0dfa4a3003`.

Copyright (c) 2014 - 2017 Apple Inc. and the Swift project authors.
The applicable Apache 2.0 license with Runtime Library Exception is included
in [LICENSES/Swift-Runtime-ABI.txt](LICENSES/Swift-Runtime-ABI.txt).
NeverD's generator extracts pointer, size, 32-bit integer and explicitly
zero-extended Boolean result carriers, together with explicit
nonreturning declarations, as recorded in the generated file. No Swift
runtime implementation is included. Two-word Swift results retain their
declared members. The metadata response layout comes from
[`IRGenModule.cpp:295-298`](https://github.com/swiftlang/swift/blob/9215272a4725957dfabdd14e1ca76c0dfa4a3003/lib/IRGen/IRGenModule.cpp#L295)
and [`Metadata.h:99-113`](https://github.com/swiftlang/swift/blob/9215272a4725957dfabdd14e1ca76c0dfa4a3003/include/swift/ABI/Metadata.h#L99)
at the same revision. The fixed Swift subset excludes the custom
parameter attributes assigned to `swift_willThrow` by
[`IRGenModule.cpp`](https://github.com/swiftlang/swift/blob/9215272a4725957dfabdd14e1ca76c0dfa4a3003/lib/IRGen/IRGenModule.cpp#L1127).

## richprint @comp.id table

`lib/loader/COFF/RichCompIds.inc` derives the tool kind, Visual Studio year
and description of each @comp.id record from richprint's
[`comp_id.txt`](https://github.com/dishather/richprint/blob/d09bd12c40f7109a8512b2c65bd1de5ad58ab844/comp_id.txt)
at revision `d09bd12c40f7109a8512b2c65bd1de5ad58ab844`.
The table was updated on 2026-12-27 by
`scripts/generate_rich_comp_ids.py`'s deterministic record mapping.

`lib/loader/COFF/RichHeader.cpp` decodes the Rich header as
[`richprint.cpp`](https://github.com/dishather/richprint/blob/49f2dc93504db4a669c968fa80eb9b34591cb557/richprint.cpp)
does, at revision `49f2dc93504db4a669c968fa80eb9b34591cb557`;
the decoder adds a check of the header's checksum. Adapted on 2026-09-28.

Copyright (c) 2015-2024 dishather. The original BSD 2-Clause license is
preserved in [LICENSES/richprint.txt](LICENSES/richprint.txt).
`scripts/generate_rich_comp_ids.py` regenerates the table from its pinned file.

## WHATWG Encoding Standard indexes

`lib/support/TextEncodingIndexes.inc` holds the pointer-to-code-point indexes
of the [WHATWG Encoding Standard](https://encoding.spec.whatwg.org/) (the
`index-*.txt` files of 2024-09-18: GB18030 with its ranges, Big5, JIS X 0208,
EUC-KR and fifteen single-byte encodings), and `lib/support/CommonCharacters.inc`
the common Han and Hangul characters derived from them, as
`scripts/generate_text_encoding_tables.py` writes them; the script checks each
index's published identifier. Copyright © WHATWG (Apple, Google, Mozilla,
Microsoft). The standard is licensed under the Creative Commons Attribution 4.0
International License, and the portions incorporated into source code under
the BSD 3-Clause License; both are preserved in
[LICENSES/WHATWG-Encoding.txt](LICENSES/WHATWG-Encoding.txt).
`lib/support/TextCodec.cpp` implements the standard's decoders for these
encodings. Generated on 2026-10-06.

## Windows type libraries

Local builds may use Microsoft's SDK/WDK declarations as the primary ARM64
libraries. `scripts/generate_microsoft_windows_types.py` uses the official
NuGet packages and hashes in `scripts/WDKDriverFixtures.def`. The original
headers, generated declarations and Microsoft licenses remain outside this
repository, in the selected local directory. They retain Microsoft's terms;
they are not ReactOS or MIT-licensed headers. The build records their hashes
and copies their notices beside the local SDK. The bundled compatibility
libraries below supply only declarations absent from the official inputs,
without replacing official types or prototypes. See
[local Microsoft type libraries](docs/microsoft-windows-types.md).

The Windows user-mode type libraries also use Microsoft's MIT-licensed
WebAuthn headers for documented runtime exports. The generator pins the
headers and their notice in `scripts/MicrosoftWebAuthnInputs.json` and
publishes `licenses/Microsoft-WebAuthn-LICENSE.txt` alongside the generated
libraries. [Microsoft WebAuthn](https://github.com/microsoft/webauthn).

The optional archived SDK profile reads the AllJoyn C declarations shipped
in Microsoft Windows SDK 10.0.22621.3233. These headers carry the AllSeen
Alliance copyright and permission notice. The generator verifies the original
notice in every selected AllJoyn header and copies it to
`licenses/AllJoyn-SDK-LICENSE.txt` beside the generated libraries. The pinned
package and notice hashes are in `scripts/MicrosoftLegacySDKInputs.json`.

`lib/types/headers/WindowsKernelX64.h` and `WindowsKernelX86.h` hold the
types and prototypes that `<ntifs.h>`, `<ntddk.h>`, `<wdm.h>` and the NDIS,
storage, USB, HID, filter and NETIO provider headers declare for
x64 and x86 drivers of Windows 10 2004, and `lib/types/headers/WindowsUserX64.h`,
`WindowsUserX86.h` and `WindowsUserARM64.h` those that `<windows.h>`, the
headers of the libraries programs most often call and phnt's native API
declare for x64, x86 and ARM64 programs of Windows 11 24H2, as
`scripts/generate_windows_types.py` renders them from the headers of
mingw-w64 13.0.0 (the Ubuntu package mingw-w64-common 13.0.0-2ubuntu1) and,
for the native API, of phnt (below). The
DDK and PSDK headers they read that come from ReactOS (contributors include
Amine Khaldi and Timo Kreuzer) state that they are not copyrighted and
offered for use in the public domain; `ddk/csq.h` (Copyright 2004 Vizzini)
states the same, and the SDK headers of the mingw-w64 runtime package that
say so state that they are placed in the public domain. The other mingw-w64
runtime headers they read (`basetsd.h`, `guiddef.h`, `winnt.h`, `winbase.h`,
`winuser.h` and others), and those WIDL generates from its IDL files, are
Copyright 2009-2016 the mingw-w64 project under the Zope Public License 2.1.
The notices and the license are preserved in
[LICENSES/mingw-w64-headers.txt](LICENSES/mingw-w64-headers.txt). The
generated files are changed from the headers -- NeverD reads their
declarations and renders them again -- and say so with their date. The C
runtime's, winpthreads' and the compiler's own headers, some under the GPL
or the LGPL, are left out, and so are the SDK headers mingw-w64 takes from
Wine under the LGPL (`msxml.h`, `propsys.h`, `objectarray.h`,
`structuredquerycondition.h`, `knownfolders.h`, `devpkey.h`) with the
declarations that name their types. Generated on 2026-10-16.

The user mode libraries' native API -- the `Nt`, `Zw`, `Rtl` and `Ldr`
routines ntdll exports and the records they take, the PEB and the TEB among
them -- is rendered from the headers of
[phnt](https://github.com/winsiderss/phnt) at commit
53fbbdc5b5d2b08761db1c7b26bfa8c820924356, Copyright (c) 2022 Winsider
Seminars & Solutions, Inc., under the MIT License, which is preserved in
[LICENSES/phnt.txt](LICENSES/phnt.txt). The generated files are changed
from them as from mingw-w64's headers. phnt's `ntintsafe.h` and
`ntstrsafe.h`, which are Microsoft's, are left out;
`scripts/windows_types` holds the few macros and types phnt takes from
Microsoft's SDK that mingw-w64 lacks. Generated on 2026-10-17.

The filter provider declarations also read ReactOS's public-domain
[`sdk/include/ddk/fltkernel.h`](https://github.com/reactos/reactos/blob/b6224c3165811265422dacd5ed0de36b1c2311c9/sdk/include/ddk/fltkernel.h)
at commit `b6224c3165811265422dacd5ed0de36b1c2311c9`. Its original notice is
preserved in [LICENSES/reactos-ddk.txt](LICENSES/reactos-ddk.txt); generation
verifies the input's SHA-256. The kernel libraries also use phnt's
`SYSTEM_INFORMATION_CLASS` enumeration under its MIT license. Provider
libraries regenerated on 2026-10-22.

`WindowsKernelARM64.h` also reads the public-domain core DDK templates under
ReactOS `sdk/include/xdk` at that revision, plus its public-domain driver
annotation headers. `scripts/windows_types/reactos-arm64.sha256` records all
inputs. Generation uses ReactOS's GPL header-preprocessing tool locally;
the tool's implementation is not embedded or redistributed in NeverD.
The generated declarations retain their DDK notices in
[LICENSES/reactos-ddk.txt](LICENSES/reactos-ddk.txt).

## Linux type libraries

`lib/types/headers/LinuxX64.h`, `LinuxX86.h`, `LinuxARM64.h` and
`LinuxARM.h` hold the types and prototypes that the GNU C Library's headers
declare for x64, x86, ARM64 and ARM programs built with `_GNU_SOURCE`, as
`scripts/generate_linux_types.py` renders them from the headers of glibc
2.43 (the Ubuntu packages libc6-dev, libc6-dev-i386, libc6-dev-arm64-cross
and libc6-dev-armhf-cross) and the Linux kernel's user-space API headers
they include (linux-libc-dev). glibc's headers are Copyright 1991-2026 the
Free Software Foundation, Inc. and others, under the GNU Lesser General
Public License 2.1 or later; the kernel's are under the GNU General Public
License 2.0 with the Linux syscall note. The libraries hold only what NeverD
reads from the headers and renders again: data structure layouts, the
values of enumerations and function declarations, whose use section 5 of
the LGPL 2.1 leaves unrestricted ("numerical parameters, data structure
layouts and accessors, and small macros and small inline functions"); the
syscall note puts programs that use the kernel's interfaces outside the
GPL. The licenses and the note are preserved in
[LICENSES/glibc-headers.txt](LICENSES/glibc-headers.txt). Generated on
2026-10-18.

## UEFI type libraries

`lib/types/headers/UefiX64.h`, `UefiX86.h` and `UefiARM64.h` hold the types
and prototypes that EDK II's MdePkg headers declare for UEFI modules on x64,
x86 and ARM64: the UEFI and Platform Initialization specifications, their
protocols and GUIDs, the industry standards and the library classes, as
`scripts/generate_uefi_types.py` renders them from `MdePkg/Include` of
https://github.com/tianocore/edk2 at edk2-stable202608 (commit
2970e5699ba6267f3384ffab20f96647578aebc8). The headers are Copyright (c)
TianoCore and contributors, under the BSD-2-Clause-Patent license, which is
preserved in [LICENSES/edk2-headers.txt](LICENSES/edk2-headers.txt). The
libraries hold only what NeverD reads from the headers and renders again:
data structure layouts, the values of enumerations and function
declarations. Generated on 2026-10-18.

## Darwin type libraries

`lib/types/headers/MacOSX64.h`, `MacOSARM64.h` and `IOSARM64.h` hold the
types and prototypes that libSystem's headers declare for macOS programs on
x64 and ARM64 and iOS programs on ARM64, as
`scripts/generate_darwin_types.py` renders them from the headers of Libc
1752.120.2, xnu 12377.121.6, libpthread 539, Libinfo 600, libmalloc
812.100.31, libplatform 375.120.2, dyld 1378 and AvailabilityVersions 157.2
(https://github.com/apple-oss-distributions), installed as each project's
build installs them. The headers are Copyright Apple Inc. and others, under
the Apple Public Source License 2.0, and some under the BSD licenses of the
code Apple takes from FreeBSD, NetBSD and others. The libraries are
Modifications of Original Code under the Apple Public Source License 2.0,
carry its notice, and hold only what NeverD reads from the headers and
renders again: data structure layouts, the values of enumerations and
function declarations. The license, and each notice the headers state, are
in [LICENSES/darwin-headers.txt](LICENSES/darwin-headers.txt). Generated on
2026-10-18.

## FreeBSD type libraries

`lib/types/headers/FreeBSDX64.h`, `FreeBSDX86.h`, `FreeBSDARM64.h` and
`FreeBSDARM.h` hold the types and prototypes that FreeBSD's headers declare
for x64, x86, ARM64 and ARM programs, as
`scripts/generate_freebsd_types.py` renders them from the headers that
FreeBSD 15.1-RELEASE's base.txz for amd64 and arm64 installs in
/usr/include (https://download.freebsd.org/releases/), whose 32-bit
machine headers serve x86 and ARM programs. The headers are Copyright The
Regents of the University of California, The FreeBSD Foundation and many
others, under BSD licenses: most under the 2-clause and 3-clause licenses,
and a few under the 4-clause license, whose acknowledgements their notices
keep. The libraries hold only what NeverD reads from the headers and renders
again: data structure layouts, the values of enumerations and function
declarations. Each notice the headers state is in
[LICENSES/freebsd-headers.txt](LICENSES/freebsd-headers.txt). Generated on
2026-10-18.

## musl type libraries

`lib/types/headers/MuslX64.h`, `MuslX86.h`, `MuslARM64.h` and `MuslARM.h`
hold the types and prototypes that the headers of musl 1.2.5
(https://musl.libc.org/) declare for x64, x86, ARM64 and ARM programs built
with `_GNU_SOURCE`, as `scripts/generate_linux_types.py` renders them from
the headers a checkout of musl installs for each architecture. musl is
Copyright 2005-2020 Rich Felker, et al., under the MIT license, which is
preserved with its list of contributors in
[LICENSES/musl-headers.txt](LICENSES/musl-headers.txt). The libraries hold
only what NeverD reads from the headers and renders again: data structure
layouts, the values of enumerations and function declarations. Generated
on 2026-10-17.

## PlayStation Vita library names

`lib/loader/Vita/VitaNames.inc` holds the names that the NID database of
vita-headers (https://github.com/vitasdk/vita-headers) gives the libraries,
functions and variables of the PlayStation Vita's system by their numbers, as
`scripts/generate_vita_names.py` reads them at commit
9bd9a56e151a12ed6b4040590317e351e7d1fcf9. vita-headers is Copyright 2017
vitasdk, under the MIT license, which is preserved in
[LICENSES/vita-headers.txt](LICENSES/vita-headers.txt).

## Android type libraries

`lib/types/headers/AndroidX64.h`, `AndroidX86.h`, `AndroidARM64.h` and
`AndroidARM.h` hold the types and prototypes that the headers of bionic,
Android's C library, declare for x64, x86, ARM64 and ARM programs of API
level 35 built with `_GNU_SOURCE`, as `scripts/generate_linux_types.py`
renders them from bionic's `libc/include` and its processed copies of the
Linux kernel's user-space API headers (`libc/kernel`), at commit
731631f300090436d7f5df80d50b6275c8c60a93 of
https://android.googlesource.com/platform/bionic. bionic's C library
headers are under the BSD and similar licenses its `libc/NOTICE` gathers,
with the copyright notices of their authors (the Android Open Source
Project, the NetBSD, OpenBSD and FreeBSD projects, the Regents of the
University of California and others); bionic's kernel README says the
processed kernel headers "only contain type and macro definitions", whose
originals are under the GPL 2.0 with the Linux syscall note. The libraries
hold only what NeverD reads from the headers and renders again: data
structure layouts, the values of enumerations and function declarations.
bionic's `libc/NOTICE` is preserved in
[LICENSES/bionic-headers.txt](LICENSES/bionic-headers.txt). Generated on
2026-10-18.

The same libraries hold what two headers the NDK ships declare: `<jni.h>`,
from `include_jni` of
https://android.googlesource.com/platform/libnativehelper at commit
aef2939781fc0b57b4477df7160935cdf5697919, and `<android/log.h>`, from
`liblog/include` of https://android.googlesource.com/platform/system/logging
at commit bcac7c30d88a3773a7c0bc9f5617a23a886331fd. Both are Copyright (C)
2006-2009 The Android Open Source Project, under the Apache License,
Version 2.0, which is preserved with libnativehelper's NOTICE in
[LICENSES/android-ndk-headers.txt](LICENSES/android-ndk-headers.txt).

## FPREM anti-emulation regression

The FPREM regression in
`unittests/semantic/x86/X86_X87TranscendentalRTTests.cpp` adapts the operand
construction and status-check sequence from
[`fprem-anti-emu.asm`](https://github.com/gmh5225/fprem-anti-emulation/blob/f49ff009e062af2a23c5c5eec91649520ca605f0/fprem-anti-emu.asm).
Copyright (c) 2026 Packmad. The original MIT license is preserved in
[LICENSES/FPREM-Anti-Emulation.txt](LICENSES/FPREM-Anti-Emulation.txt).
The sequence was adapted into a callable C inline-assembly round-trip test
on 2026-09-26.

## webpack bundle profile and fixture

The C++ bundle recognizer's fixed runtime shape and the inert documented
CommonJS fixture use webpack material from commit
`6c9f912af2dfbb3e0e1a2a3ecdc3881c96363432` (repository tag `v5.99.9`).
Copyright JS Foundation and other contributors; MIT license preserved in
[`LICENSES/webpack/LICENSE`](LICENSES/webpack/LICENSE).
The original README and the fixture derivation/hashes are retained in
`unittests/web/fixtures`. No webpack JavaScript implementation is executed or
shipped as an analyzer. A repository tag does not authenticate the documented
sample's actual producer version; that manifest field remains unknown.
Enabled builds stage the license beside libneverd and in the SDK, and install
it under `share/neverd/licenses/webpack`.

## Node SEA layout reference and generated corpus

The independent C++ SEA reader follows Node.js 22.15.0 commit
`b009466555c360513b8012ce549f716501090ee5` serialization and bundled postject
resource-location contracts. Node/V8/postject code is not linked or invoked by
NeverD. Small trusted fixture outputs include opaque V8 code-cache data; the
runtime snapshot and full executables remain outside the repository.
The upstream [license and notices](LICENSES/node/LICENSE) are preserved and
shipped with the enabled web backend. See the [profile](docs/web-sea-profile.md)
and [fixture provenance](unittests/web/fixtures/sea/README.md).

## Bun layout reference and generated corpus

The independent C++ Bun reader follows the ELF/Mach-O/PE, standalone graph and serialized
source-map data formats from `oven-sh/bun` commit
`744846f844374847c902b5e7fd59b4342a51ef99` (`bun-v1.4.2`). The self-authored
fixture graph data may contain JavaScript scaffolding emitted by that compiler.
The upstream [LICENSE.md](LICENSES/bun/LICENSE.md), which states that Bun
itself is MIT-licensed and lists its runtime dependencies, is preserved.
No Bun runtime, Rust implementation or JavaScriptCore library is linked or
redistributed by this feature. Full compiler-produced native fixtures remain
outside the repository; the checked-in corpus preserves graph data only.
See [the profile and pinned sources](docs/web-bun-profile.md) and
[fixture provenance](unittests/web/fixtures/bun/README.md).
Enabled web builds ship the reference notice beside the binaries, in the SDK
and under `share/neverd/licenses/bun`, including parser-disabled builds.
Serialized-source decoding prefers the existing LLVM Support native Zstd
backend, which takes the build system's Zstandard as an archive where there is
one (`cmake/NeverDZstd.cmake`). If LLVM omits Zstd, the optional exact 1.5.7
static SDK supplies the in-process decoder. Either is under the preserved
[BSD license](LICENSES/zstd/LICENSE).
The [dependency notice](LICENSES/zstd/README.md) is staged beside the binaries,
in the SDK and under `share/neverd/licenses/zstd`. Both paths share NeverD's
independent C++ envelope/budget preflight against the
[Zstandard format](https://github.com/facebook/zstd/blob/v1.5.7/doc/zstd_compression_format.md).
No Zstd implementation source is copied into NeverD, and no external tool is
called.

## WHATWG HTML named character references

`lib/web/HTMLNamedReferences.inc` incorporates the official WHATWG
[named character reference dataset](https://html.spec.whatwg.org/entities.json),
retrieved 2026-10-10, into a sorted C++ lookup table. The exact snapshot, hash
and C++ transformation are documented in
[`unittests/web/fixtures/html/README.md`](unittests/web/fixtures/html/README.md).
Copyright © WHATWG (Apple, Google, Mozilla, Microsoft). The full upstream
[license](LICENSES/whatwg/LICENSE) is retained: CC BY 4.0 for the work and
BSD 3-Clause for portions incorporated into source code. Enabled web builds
stage these notices with the library and SDK and install them under
`share/neverd/licenses/whatwg`. No browser parser or target JavaScript is
executed by this implementation.

## zlib

LLVM, the shared NDDB reader, mobile ZIP extraction and offline package gzip
admission use the unchanged, hash-pinned zlib 1.3.2 source archive. The common
CMake provider builds a static library with the selected target toolchain;
system zlib discovery does not replace it. Standalone Qt desktop builds use
that same provider for NeverD's reader. No zlib executable is invoked.

The upstream copyright and license remain in the source distribution and are
installed under `share/neverd/licenses/zlib`. See the
[zlib license](https://zlib.net/zlib_license.html) and
[source releases](https://zlib.net/fossils/). The Windows Web product also
records the exact source archive and hash in its dependency manifest.

A prebuilt Qt SDK may itself depend on a shared zlib. Desktop deployment keeps
that dependency alongside Qt; statically linking NeverD's copy does not alter
the independently built Qt libraries.

The test fixture `unittests/lift/aarch64/test_jumptable_inflate_gcc_a64.s` is
the AArch64 assembly GCC 15.2.0 produces for `inflate()` from the unchanged
zlib 1.3.1 `inflate.c`, kept with only that function and the data it reads.
The fixture retains zlib's copyright and license notice. It is assembled into a
test object and is not shipped.

## Intel x86 approximation reference implementations

The following files incorporate publicly released x86 approximation reference
implementations:

- `lib/ir/low/X86/X86ApproxReference.c`
- `lib/ir/low/X86/X86ApproxReference28.c`

Copyright (c) 2015, Intel Corporation

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

- Redistributions of source code must retain the above copyright notice, this
  list of conditions and the following disclaimer.
- Redistributions in binary form must reproduce the above copyright notice,
  this list of conditions and the following disclaimer in the documentation
  and/or other materials provided with the distribution.
- Neither the name of Intel Corporation nor the names of its contributors may
  be used to endorse or promote products derived from this software without
  specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

The original x64 FP-state transport and test implementations were checked
against the [Intel architecture manuals](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html),
[Linux KVM API](https://docs.kernel.org/virt/kvm/api.html),
[WHP register ABI](https://learn.microsoft.com/en-us/virtualization/api/hypervisor-platform/funcs/whvvirtualprocessordatatypes),
and the pinned Unicorn register ABI. The implementation retains full 80-bit
lanes, physical abridged tags and FXSAVE64 logical stack rotation. No code from
QEMU or Wine was copied into this implementation.

## Performance libraries

NeverD uses Highway (Apache-2.0 OR BSD-3-Clause), simdutf
(Apache-2.0 OR MIT) and simdjson (Apache-2.0 OR MIT) for bounded byte
scans, valid UTF-8 fast paths and transport admission. The optional oneTBB
scheduler is Apache-2.0 licensed. No allocator proxy is built.
All four sources follow the default branches of the NeverSight forks.
The oneTBB fork adds a Windows Unicode build fix and loader regression coverage.
Each build records actual fork commit IDs and archive hashes in
`neverd-dependency-inputs.json`; `cmake/NeverDForks.cmake` owns their acquisition.
Original copyrights, licenses and source references are
retained under [Highway](LICENSES/highway/SOURCE.md),
[simdutf](LICENSES/simdutf/SOURCE.md), [simdjson](LICENSES/simdjson/SOURCE.md)
and [oneTBB](LICENSES/oneTBB/SOURCE.md). Enabled dependencies' notices are
installed under `share/neverd/licenses` and staged with the SDK/CLI.

## Android error string catalog

The error-number/text catalog in `AndroidErrorStrings.def` is transcribed from
Android NDK 26.2.11394342, ARM64 `libc.a(strerror.o)`, `__sys_error_strings`.
It was converted into a macro catalog on 2026-10-22. The complete original
[sysroot notices](LICENSES/android-bionic/NOTICE) are retained.
The guest memory layout and model implementation are authored for NeverD.

## 3DNow verification guest bootstrap

The owned-context QEMU guest adapts three NeverC bootstrap/linker fixture files
at `880d1e96ff48f41c5069c6d8f9839eaa8f37d64a` (Copyright (C) 2026 NeverC
contributors, AGPL-3.0-only). [Source and modifications](unittests/fixtures/x86/3dnow-context/README.md)
are retained beside the fixtures. They are test inputs, not a runtime dependency.

## CLIProxyAPI model limits

For the offline Harness defaults in `tools/neverd-harness/models/models.json`,
NeverD adapted model identifiers and numeric limits published in
[CLIProxyAPI's bundled model registry](https://github.com/router-for-me/CLIProxyAPI/blob/88bc4f757c09e2604cd84a1215f2c0dc0d5ff461/internal/registry/models/models.json).
NeverD combines routes conservatively and maintains DeepSeek aliases separately.

```text
MIT License

Copyright (c) 2025-2005.9 Luis Pater
Copyright (c) 2025.9-present Router-For.ME

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
