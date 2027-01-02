# Local Microsoft Windows type libraries

Windows x86, x64 and ARM64 user and kernel libraries can be generated from Microsoft's
SDK/WDK, with the bundled ReactOS, mingw-w64 and phnt declarations supplementing
missing names. Microsoft's declarations win every name collision. Program debug
types and explicit user types still take precedence over either system source.
That priority also applies when a typedef and a function share a spelling:
they occupy the same C namespace. A compatibility prototype cannot replace an
official typedef, and a rejected alias cannot remain as a dangling pointer or
callback dependency. Plain record tags may still coexist with function names.

Microsoft's unqualified `__int8` retains plain `char` identity; explicitly
signed and unsigned forms retain their distinct types. Regenerate libraries
produced by an older parser before rebuilding: changing the parser does not
repair an already-rendered `signed char` declaration in a stored library.

Generate the libraries outside the repository using an already-built NeverD:

```sh
python3 scripts/generate_microsoft_windows_types.py \
  --architecture all \
  --cache /path/to/package-cache --output /path/to/microsoft-windows \
  --neverd build-release/bin/neverd
cmake -S . -B build-release \
  -DNEVERD_WINDOWS_TYPES_DIRECTORY=/path/to/microsoft-windows
python3 scripts/build.py build-release --target neverd neverd_shared --parallel
```

The default `--architecture all` produces six libraries and a combined manifest.
Use `--architecture x86`, `x64` or `arm64` to replace only that target's two
libraries. The combined manifest requires all three targets, matching source
packages and compiler versions, and unchanged header and license hashes.

The generator verifies the official NuGet package hashes already owned by
`scripts/WDKDriverFixtures.def`. It preprocesses architecture-conditional headers
for `i686-pc-windows-msvc`, `x86_64-pc-windows-msvc` or
`aarch64-pc-windows-msvc`, with the corresponding target macro and data model.
The WDK package's `x64` host-tool label does not select AMD64 declarations. It
uses Microsoft's CRT headers, never the host CRT.
The selected kernel and user providers are listed in the generator. These are
not an inventory of every Windows export, every SDK header or every OS version.

Add `--ucrt` to include the target's UCRT declarations. The additional Microsoft
VC headers, SDK import libraries and license inputs are pinned in
`scripts/MicrosoftUCRTInputs.json`. `llvm-readobj --coff-imports` must expose
explicit export names: decorated linker symbols do not establish the API name.
The three `ucrt`, `ucrt.osmode` and `ucrt.osmode_permissive` import libraries,
plus the actual `ucrtbase.dll` redistributed in the pinned SDK, select
declarations from the official headers, including the documented
[`_o_` OS-state counterparts](https://learn.microsoft.com/cpp/c-runtime-library/global-state).
An alias is added only when that exact export exists and its base declaration
is available. Compiler intrinsics without a matching export are excluded.
The DLL inventory considers named RVAs inside executable section extents,
recording other exports separately. For ARM64X it reads only the default
[native ARM64 view](https://learn.microsoft.com/en-us/windows/arm/arm64x-pe),
excluding LLVM's transformed ARM64EC view. Coverage refers to these pinned
inputs, not every UCRT DLL version; an export does not establish its ABI.

The C++ header bridge extracts only reviewed C-linkage declarations and trivial,
standard-layout records. Clang checks both original C++ records against the C
bridge for each target. It also compares the compiler's LLVM declarations for
every bridged function, retaining symbol decoration, calling convention and
parameter/return ABI attributes. EH/RTTI pointers to compiler-owned types stay
opaque; C++ methods and unverified record layouts are not converted into C APIs.
A small set of declarations absent from the headers
comes from Microsoft's SDK-shipped UCRT sources or explicit Microsoft Learn
prototypes; the manifest records the source hash, line and declaration. It
does not copy implementation bodies into the generated header.

Add `--ucrt-compatibility` together with `--ucrt` for reviewed declarations
that Microsoft has not made available in these inputs. This separate provider
currently reads pinned Wine sources for `_except1` and
`__std_type_info_destroy_list`, selecting only still-unresolved exports and
their verified `_o_` counterparts. Microsoft's declarations retain priority.
The original source notices, license and revision are retained locally, and
the generated header and manifest identify the supplement explicitly. The
combined manifest rejects mismatched profiles, provider policies and target
packages. Unresolved exports remain recorded; a name alone never supplies a
guessed calling convention or parameter list.

Use `scripts/check_windows_ucrt_calls.py --generated /path/to/microsoft-windows
--output /path/to/results --neverd build-release/bin/neverd` to build original
import-only fixtures from the retained generation inputs. It checks HighC and
LLVM-C against the original declarations on x86, x64 and ARM64, including
OS-state aliases, record arguments/results, callbacks and the compatibility
declarations. `--architecture` and `--function` restrict a regression run.
The JSON report retains commands and input hashes. A successful compile checks
declarations and argument shape; it does not certify native execution, and
declaration mismatches must be distinguished from lost machine values.
The full probe currently records open failures for x86 floating calls, ARM64
HFA records and several source qualifiers, tags and variadic signatures. It is
a gap audit, not an all-green coverage certificate. Force-including the original
headers can also expose duplicate emitted definitions; those diagnostics do not
by themselves prove a calling-convention mismatch.

The x86 kernel unit also reads the WDK's `WindowsDriver.Common.props` and
preserves its default `StdCall` compiler setting. Preprocessing cannot encode
that setting in declarations that omit an explicit convention. The generator
therefore supplies `#pragma neverd_default_calling_convention(__stdcall)` to
NeverD's parser and the matching compiler option to the independent Clang
check. Explicit conventions take precedence, variadic functions use `cdecl`,
and rendered callbacks and prototypes carry their conventions explicitly.
An empty pragma resets the source default; it never leaks into another parse.
User libraries and 64-bit targets retain their own defaults.
Independent kernel provider units receive the same default before parsing or
prototype selection, including their callback typedefs. Microsoft's legacy
`_declspec` and `_inline` spellings are also accepted; malformed attributes
still reject the declaration.

WinHTTP and HTTP Server are separate official declaration units. WinHTTP and
WinINet can use the same `URL_COMPONENTS` name for different string pointees;
equal record sizes do not make these types interchangeable. The generator
imports only missing prototypes and their dependency closure from each unit.
Identical types are shared, while conflicting types and their affected
dependents receive a provider prefix. This includes callbacks, arrays,
anonymous records and recursive references. Existing prototypes retain
priority. Provider parse errors prevent that entire provider from joining.

Additional independent units cover ESENT, Configuration Manager and device
installation, DNS, Windows Installer, failover clustering, TAPI/TSPI, and
OpenGL/GLU. Each unit declares its own preprocessor settings. TAPI uses
`WIN32=1`, as Microsoft's metadata partition does, because its headers test
that macro's value. Both preprocessing and the independent compiler check use
the same settings, which are recorded in the manifest.

Kernel units additionally cover NMR/WSK, Kernel Streaming, storage class, TDI,
VideoPort, ATA, battery, HID port and SmartCard declarations. User units add
ETW providers, PathCch, WinRT strings, RPC proxy/marshalling, credentials,
device queries, application model/features, property variants, performance
data and biometrics. Inclusion of a header does not establish coverage of
private exports or other Windows versions.

Further independent units cover SD Port, Stream Class, PortCls/DRM and display
miniport declarations, plus user-mode D3DKMT, CLFS and TPM base services. Their
records and callback dependencies pass the same per-target layout checks;
kernel providers also retain the x86 WDK default calling convention.
CLFS selects its explicit API set so transitive WDK legacy CRT declarations
cannot take priority over the separately selected UCRT declarations.
Direct3D 11/12, DXGI and D3DCompiler likewise select their exported C functions
with the complete record and callback dependencies. These units cover device
and swap-chain creation, root-signature serialization, factory creation and
shader compilation; they do not infer a COM method call from a vtable slot.
The kernel catalog also selects the WDK's callable storage-port access
routines, tape class, WPP recorder, USB power, entropy and network power
dependency interfaces. The storage-port profile defines
`DISABLE_INLINE_REGISTER_ACCESS` so the compiler sees the external routines.
NDIS poll uses the WDK's NDIS 6.85 profile. The NDIS chimney and legacy
Network DMA units cover older driver imports. The Network DMA header
requires `ENABLE_LEGACY_NETDMA`. The provider ABI checker compiles each
selected prototype against the original headers and the published catalog.

The media changer unit reads `mcd.h` and selects the five `ChangerClass`
exports of `mcd.sys`. It retains the variadic debug routine and the
byte-sized direction argument to `ChangerClassSendSrbSynchronous`. Select
`--provider MediaChanger` in the provider ABI check to compare all five.

`--provider AcpiOpRegion` checks the registration and deregistration exports of
`acpi.sys` from `oprghdlr.h`. The WDK declares the operation handler and its
completion callback with `__cdecl` on x86. `--provider KernelStreamingCOM`
checks the four `Ko` exports of `ks.sys` from `kcom.h`, using the kernel
`IUnknown` declaration from `unknown.h`.

RDBSS is an independent kernel unit using the official mini-redirector
profile. The pinned `rxcontx.h` gives two different anonymous enums the same
`RX_CONTEXT_CREATE_FLAGS` typedef only in C. The generator compares both
complete enumerator lists with the original C++ header before using its
`RX_CONTEXT_LOWIO_FLAGS` name for the second C declaration. Other conflicts
or different values reject the unit. Three empty-parentheses declarations
also receive C `(void)` prototypes only after comparison with their original
C++ types. The original SDK files remain unchanged.
Before importing this unit, compiler-visible type aliases compare every RDBSS
routine's parameter and return ABI between the C declarations and original
C++ headers on the selected target. Newly imported companion routines require
the same proof. This includes inline routines without
comparing an inline implementation to an external LLVM declaration. Required
record layouts are checked again after merging. The manifest retains proof
sources, compiler arguments and hashes; no C++ method is invented as a C API.
Every selected RDBSS declaration is also compiled after parsing, renaming and
merging, and its ABI is compared with the original C++ header before publication.

`scripts/check_microsoft_provider_abis.py --generated /path/to/microsoft-windows
--output /path/to/abi-results --neverd build-release/bin/neverd` compares
representative functions from the selected units against the original compiler
declarations on all three targets. It retains decoration, calling convention,
parameter/return attributes and by-value record alignment, excluding only DLL
visibility. Each published prototype is selected with its complete dependent
types; unrelated compiler intrinsics are not compiled as replacement builtins.
The generated side also omits the WDK's default calling-convention option;
published declarations must retain their own conventions, so a lost x86
`__stdcall` cannot be hidden by compiling both sides with that default.
The WDK USB camera and SDK Bluetooth GATT and Windows Connection Manager
checks compare the selected functions with their original compiler ABI.
The Windows SQLite, ICU and Web Services checks enumerate their C APIs from
the pinned SDK header for each target. The published type closure is compiled
independently on x86, x64 and ARM64 and compared to that original profile.

The same per-target check covers the selected exports for DHCP Server, ODBC,
Media Foundation, TDH, JavaScript Runtime, Rights Management, Directory
Services, XmlLite, UI Automation, WinINet, routing tables, WinSNMP, audio
compression, Cloud Files, Peer Distribution, Interaction Context, distributed
routing, Projected File System, iSCSI, cluster resources, Video for Windows,
Fax, Windows Error Reporting and Magnification. For SDK declarations written
with an empty C parameter list, the generator checks the return type, calling
convention and zero parameters against the original C++ declaration before
publishing a C prototype. This preserves the distinct x86 conventions of
`WerStorePurge` and `WerUnregisterAppLocalDump`.

The GDI+ flat API comes from the SDK's C++ namespace with `GDIPVER=0x0110`.
Clang supplies the original function declarations, parameter names and enum
values. Each flat entry must also have its compiler-emitted linker symbol in
the pinned target's `gdiplus.lib`. Its x86 imports require the `/Gz` profile
for `GdipGetMetafileHeaderFromWmf`. The generator checks data records for size, alignment and
field offsets and verifies both the API functions and their callback types
with the target compiler before and after merging. It records pointer-only
class declarations as incomplete records. The manifest also lists the
functions with C++ reference parameters whose compiler preconditions the C
renderer cannot yet preserve and SDK declarations absent from the import library.
Run `--provider GDIPlus` to repeat the API check and use
`check_windows_provider_calls.py --gdiplus` to recompile callers from both C backends.

The SDK import profiles cover color management, catalog trust, monitor
configuration, diagnostic data and Web Services for Devices on all three
targets. They also cover key protection, Winsock service providers, trust
policies, Direct3D 10, ink recognition, image helpers, OLE dialogs, XML
cryptography, WebDAV, accessibility, input methods, interaction contexts,
delta compression, patching and network diagnostics. The SDK supplies Host Compute, Host Network and Hypervisor Platform
import libraries for x64 and ARM64. For each target the generator intersects
public code import names with that SDK's declarations, checks the compiler's
exact linker spelling, and compares the original and published compiler ABI
before and after the merge. Ordinal-only imports carry no public name.

The `SetupAdministration` profile checks the declarations in `advpub.h`
against the target SDK's `advpack.lib`. The profile records the archive
symbols for exports that have exclusively C++ linkage. For each published C
declaration it verifies the exact linker spelling and compiler ABI.
It also checks the zero-argument declaration of `NeedRebootInit` with the
Microsoft header in C++ mode.

The `RealtimeWorkQueue` profile uses the target SDK's `RTWorkQ.lib` and C++
declarations. Each C interface object holds its virtual table pointer.
Microsoft publishes the signature of one additional import,
`RtwqEndUnregisterWorkQueueWithMMCSS`, in its [API reference](https://learn.microsoft.com/en-us/windows/win32/procthread/rtwqendunregisterworkqueuewithmmcss).
The manifest records this source separately.

The `WindowsRemoteManagement` profile selects version 1.1 of `wsman.h` and
checks its exports against `wsmsvc.lib`. The C startup record preserves the
fields inherited from version 1.0. Both profiles use the original C++ compiler
contracts to verify the published C declarations on x86, x64 and ARM64.

The `ProcessStatus` profile selects `PSAPI_VERSION=1` before including the
SDK headers and verifies those declarations against `psapi.lib`. The
`ProcessSnapshots` profile verifies the `Pss*` routines in `processsnapshot.h`
against the matching Kernel32 imports on each architecture.

The `COMRegistration` profile reads the self-registration callbacks that
in-process COM servers export from `olectl.h`. It preserves the 32-bit
`HRESULT` return type and empty parameter list. A named, executable export
in a Windows GUI or console DLL binds its SDK contract at that address.
Both C views preserve x86 `__stdcall` linkage. Bundled user headers that
only declare `HRESULT` use the published `STDAPI(void)` callback contract
for the same authenticated exports. Repeat the compiler
comparison with `--provider COMRegistration`.

Add `--legacy-sdk` to use the archived Microsoft 10.0.22621.3233 SDK for
AllJoyn, Peer Networking and Peer Graph. The package identities and hashes
are pinned in `scripts/MicrosoftLegacySDKInputs.json`. The current SDK
profiles use Microsoft's C headers. The archived profiles use the original
C++ headers to verify declarations with default arguments and empty parameter
lists. Each target manifest retains the header profile, import library, and
compiler commands. Use `check_windows_provider_calls.py --sdk-imports` and
`check_windows_provider_calls.py --legacy-sdk` for linked HighC and LLVMC
caller checks using the matching Microsoft libraries. The independent AllJoyn
ABI check enumerates the callback typedefs and anonymous record typedefs in
Microsoft's C++ headers. It compares callback calling conventions, record
sizes and alignments, and the offsets and widths of their fields with the
published C declarations.

Use `--provider NDIS` to compare every `Ndis` function declared by the retained
target's primary WDK profile. Its inventory comes from fresh preprocessing of
the original official headers; a missing published declaration therefore fails
instead of reducing the checked set. Type-only compiler aliases cover inline
routines as well as imported functions, preserving calling conventions and
parameter/return attributes. This checks the selected SDK version and NDIS
profile, rather than claiming that export names establish a private API's type.

`scripts/check_windows_provider_calls.py --generated /path/to/microsoft-windows
--cache /path/to/package-cache --output /path/to/call-results
--neverd build-release/bin/neverd` builds import-only ETW, PathCch and WinRT
fixtures using retained SDK headers and pinned target import libraries. The
callers include graphics and logging APIs, ICU, Windows SQLite, Web Services,
Connection Manager and Bluetooth GATT. Add `--kernel` for SD Port, PortCls,
Stream Class and USB camera callers compiled from the WDK headers. Those driver fixtures use
synthetic import libraries whose symbols come from the original compiler,
including x86 stack decoration; they do not execute an API implementation.
Add `--kernel --rdbss` for original RDBSS C++ callers, including eight-argument
registration, byte output pointers, void and pointer results, and the three
no-argument routines. Their recovered source is compiled as C against each
target's compiler contract.
Both C routes must compile, retain each API call without unknown operands,
and match its original compiler ABI. These checks do not execute the Windows
API or a driver. The generation must include `--ucrt` to retain the target
SDK package identities used by this check.
The source-call checker also omits the original default calling convention
when compiling recovered output. It retains the target's SDK C library
headers for standard includes such as `string.h`; API calling conventions
must come from the emitted declarations.
The graphics callers include twelve-argument swap-chain creation and the
fourteen-argument `D3DCompile2`, retaining target-sized lengths, enum parameters,
interface outputs and stack arguments on all three targets.
The DXGI no-argument declaration additionally checks its complete type against
the original SDK in C++ before adding a compatible C `(void)` redeclaration.
The SDK's `()` spelling alone does not establish a C parameter list. The proof
and source hash are retained in the manifest; see Microsoft's
[declaration](https://learn.microsoft.com/windows/win32/api/dxgi1_6/nf-dxgi1_6-dxgideclareadapterremovalsupport).
Ordinary and delayed PE imports use the same module, target architecture and
ordinal lookup. Its inputs include `d3d12.dll` ordinal 101 and public APIs in
Cabinet, HLink, PrintTicket, XInput and the other DLLs recorded in
`scripts/MicrosoftOrdinalSDKInputs.json`. Each profile records the original
exporting image's SHA-256 for the target, the public Win32Metadata release
and the selected export names and ordinals. The SDK generator reads executable
ordinal members from the target's Microsoft import archive and checks the
original compiler's exact linker spelling and ABI against the published declaration.
The x86 MAPI profile also checks the decorated export spelling. For example,
the SDK calls `GetTnefStreamCodepage@12` at ordinal 153. The same DLL
exports the undecorated name separately at ordinal 154.
An import retains its module, ordinal and IAT address. An unrecognized
target or module/ordinal pair displays its numeric name. Run
`check_windows_provider_calls.py --sdk-ordinal` with the generated catalog
and package cache to recompile the Cabinet, PrintTicket, XInput and MAPI callers
and compare the ordinal imports of the original and regenerated DLLs.

The named runtime profiles in `scripts/MicrosoftNamedRuntimeSDKInputs.json`
cover display DDI exports in GDI32, display control in DCIMAN32 and Windows
lockdown policy in WLDP. Each profile records the original system DLL hash
for each architecture and the parameter counts from the pinned Microsoft
Win32 metadata. The generator compares the original SDK and published C
declarations with Clang. It counts the fixed parameters in each source
declaration before the target ABI lowers structures or inserts a return pointer.
The standalone provider and the final combined header both undergo this check.
These profiles apply to published export names. Import-by-ordinal resolution
uses the separately witnessed mappings above.

`scripts/MicrosoftSystemRuntimeSDKInputs.json` extends the same checks to
named exports observed in Windows 10 x64, its x86 system libraries, and
Windows 11 ARM64. It covers APIs such as `SwDeviceCreate` in CFGMGR32,
`D3DPERF_EndEvent` in D3D9 and the print-router entries in SPOOLSS.
Each target entry identifies the original DLL by its SHA-256. An architecture
is included only where the system image and its target SDK declaration were
both verified. The generated manifest records this input digest separately so
archives can be checked against the provider groups used to create them.
The expected source parameter counts come from Microsoft's pinned
[Win32 metadata](https://github.com/microsoft/win32metadata). Where a named
x86 provider carries a target import library, the generator and the independent
verifier also compare the emitted COFF linker spellings with that archive.
The six profiles whose unannotated declarations require the SDK stdcall
default apply it to the original header and preserve it explicitly in the
published prototypes. The Ethernet address routines use
`netiodef.h`, which defines the six-byte `DL_EUI48` record used by both the
user SDK and the WDK. The routing, EAP, kernel streaming, log management and
iSCSI units include their SDK prerequisites before projecting their exports.

DNS also has a Unicode profile. Its official `PDNS_RECORD` alias changes with
`UNICODE`, including in declarations with an explicit `_W` name. An exact
selection imports the reviewed Unicode entry points first; the ANSI profile
then supplies the remaining declarations with its own type identities. The
selection is explicit, not a rule that guesses encoding from arbitrary export
names. It covers the four record-taking Unicode interfaces, `DnsQueryEx`, and
`DnsServiceBrowse`. See Microsoft's [DnsQuery documentation](https://learn.microsoft.com/windows/win32/api/windns/nf-windns-dnsquery_w)
and [asynchronous DNS sample](https://github.com/microsoft/Windows-classic-samples/tree/main/Samples/DNSAsyncQuery).

The standalone `neverd types --merge-prototypes` command exposes this operation
through the C API. Its first `--declare` file is the primary library; subsequent
files parse independently, with their file stems used as prefixes. The JSON
reply and generation manifest record imported prototypes, original dependency
names and renames. The generator checks required provider records against the
original Clang layouts under those imported names. Unused provider records do
not count toward this check. All merging happens during generation, without
adding a provider merge to the decompilation path.
With exactly two files, repeat `--import-prototype=Name` to select prototypes
from the second provider. The C API's per-declaration `importPrototypes` array
offers the same selection with `importPrefix`; missing names fail before any
mutation, an empty array imports nothing, and omission imports all missing
prototypes. Selection retains the complete dependent types and callbacks.
Forward-declared structs and unions are reported as declarations and survive
the round-trip inventory. Their unknown record size remains unknown; pointer
parameters retain the target's pointer width. These opaque records are not
counted as verified complete layouts.

The decompiler preserves calling conventions on callback parameters and
callback return values. Both C emitters share the declarator formatter; a
stdcall callback returned by a cdecl function must not turn the outer function
into stdcall. PDB callback types use the same source convention identity.
An unsupported callback convention is not substituted with the ordinary C ABI.
Callback pointees retain borrowed record identities without recursively
reconstructing their members. For admitted portable prototypes, source
declarations and call conversions share parameter spellings from the same
type graph, preserving nested qualifiers even though the machine carrier
does not encode them. The admitted x86 `__cdecl` and `__stdcall` keywords
retain nested callback qualifiers without requiring an SDK typedef.
Recursive record back references also remain separate borrowed identities,
so releasing an analysis does not retain a shared ownership cycle. Member
access can still complete those identities from the selected type library.

Legacy Windows/kernel and ISO `swprintf` declarations have different fixed
prefixes. A PE image alone cannot select between them: name-only variadic and
`va_list` forwarding rules decline that ambiguity, leaving the selected
declaration authoritative. Underscored bounded formatters retain their capacity
argument, while count-only `_scprintf`/`_scwprintf` take only the format prefix.

Generation rejects parser errors, missing declarations on round trip and named
record layout differences against Clang reading the original Microsoft headers.
The emitted records also compile with size and offset assertions. Fixed-width
`__ptr32` and `__ptr64` pointers survive C/C++ round trips; Rust, Go and Python
represent foreign-width addresses as integers. These checks establish type
layouts, not native ARM64 driver execution or ARM64EC/ARM64X qualification.

C declarations and DWARF retain binary32/binary64 complex types and align their
storage as their components. C rendering preserves `_Complex`; Go storage uses
`complex64`/`complex128`, and Rust/Python storage uses two real components.
That storage representation does not supply a foreign call ABI: Rust callbacks
passing a complex value by value remain opaque pointers. Extended complex
source declarations are refused; same-sized DWARF long-double complex encodings
are not renamed to double complex.

Microsoft required alignment survives intermediate records, unions and arrays,
including a later packed parent and a rendered declaration round trip.
Microsoft C anonymous members include references to existing struct/union tags
(`struct Header;` inside another record), in addition to inline definitions and
typedef names. These retain their storage and promoted members; incomplete
anonymous record fields are refused. C++ and non-Microsoft C retain their own
tag declaration behavior. See Microsoft's [anonymous class types](https://learn.microsoft.com/cpp/cpp/anonymous-class-types)
and Clang's [language extensions](https://clang.llvm.org/docs/LanguageExtensions.html).

The primary library and its compatibility supplement are embedded at build
time and parsed once on first use. There is no SDK directory scan during
analysis. `mergeHeaderTypes` supplies only missing names, leaves records with
incompatible by-value dependencies opaque, and omits prototypes whose named
dependencies or by-value size/alignment no longer agree. Official public PEB
and TEB definitions retain their reserved fields; private supplements do not
replace them with larger definitions.

The build validates each generated header's hash against `manifest.json` and
records the compatibility headers' hashes in `neverd-windows-types-inputs.json`.
The build receipt records that file's hash. Package, input header, compiler,
command and license information remains available in the manifest. Original
Microsoft headers and generated declarations are local inputs under Microsoft's
terms and must not be committed as redistributable compatibility headers.

Without `NEVERD_WINDOWS_TYPES_DIRECTORY`, builds use the bundled compatibility
libraries. A single-target manifest changes only its two libraries; a combined
manifest changes all six. Other targets retain their existing sources.

Focused checks:

```sh
python3 -m unittest discover -s scripts/tests -p 'test_generate*windows_types.py'
python3 scripts/build.py build-release --target NeverDTypesTests \
  NeverDSessionCAPITests NeverDAAPCS64CallContractTests --parallel
build-release/bin/NeverDTypesTests
build-release/bin/NeverDSessionCAPITests --gtest_filter='SessionCAPITest.*Imports*'
build-release/bin/NeverDAAPCS64CallContractTests
```

Run the type suite both with and without the optional official input. The
public ARM64 driver fixture exercises the NDIS import contracts through both
HighC and LLVMC. Export names alone never supply parameter types.

Generated library notices can pin a UTC date with `SOURCE_DATE_EPOCH`. See [reproducible type-library dates](type-generation-reproducibility.md).
