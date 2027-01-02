**Languages**: [English](mips.md) | [简体中文](zh-CN/mips.md) | [繁體中文](zh-TW/mips.md) | [日本語](ja/mips.md) | [한국어](ko/mips.md) | [Français](fr/mips.md) | [Deutsch](de/mips.md) | [Español](es/mips.md) | [Italiano](it/mips.md) | [Русский](ru/mips.md) | [العربية](ar/mips.md)

# MIPS analysis

The experimental MIPS analysis path targets linked ELF programs with classic
MIPS32/o32 and MIPS64/n32 or n64 instructions in either byte order. The profiles below
cover classic Release 1, 2, 3 and 5 integer instructions, FR=0/FR=1 scalar floating-point and FR=1
paired-single instructions,
classic and microMIPS Release 6 integer and FR=1 floating-point instructions,
pre-R6 microMIPS scalar/paired-single floating-point and integer profiles,
MIPS16e32 and MIPS16e2, and Release 5/o32 and n64 MSA.
Classic MIPS IV/V n32/n64 also admit the implemented integer and floating-point
slice, with version-specific instruction checks described below.
The selected ELF profile determines register width, byte order, stack layout
and the LLVM target triple. MIPS64 and AArch64 are different instruction sets.

Linked classic ELF images can retain procedure entries in `.pdr` after
ordinary symbols are removed. Each descriptor starts with a 32-bit address
in the target byte order, including on n64. NeverD checks that a complete
instruction fits in executable file-backed code. Existing names and sized
function bodies take precedence. A retained entry has no inferred size or
prototype. An unsupported body still appears in the lift diagnostics.
Mixed-mode images, the R5900, tables with pending relocations and executable
mappings above the 32-bit address range require other entry evidence.

In linked pre-R6 classic ELF code, a relocated local GOT cell can supply
the high part of a call address. A 64 KiB boundary alone says nothing
about this use. NeverD checks a GP-relative load into `t9`, a nonzero
signed low adjustment and a linked `bal` to exactly that sum, including
the delay slot. Such a cell keeps its relocation but does not by itself
start a function. A separate descriptor, symbol, direct call, another
pointer cell or an observed call through the unadjusted `t9` still counts.

DWARF 2/3 bit-field layouts use the target byte order when converting offsets
within a storage unit. A struct inside a union keeps its member declaration
order in both MIPS byte orders, including fields that span bytes.
Legacy packed bit-fields may cross that unit. For example, a
12-bit field following 27 bits starts at bit 27 in both byte orders, even when
the little-endian debug entry encodes a high-bit offset of −7.
For unlinked n32 ELF objects, the LLVM source build and the r8 SDK read debug
string offsets from explicit relocation addends. With r7, link the object first.

## Native LLVM output

`neverd_lift_to_obj` passes the loaded ELF profile to the NeverSight LLVM
Mips backend. `neverd_roundtrip_obj` returns an ELF relocatable object.
The roundtrip function list reports defined function symbols with their ELF
sizes. Use the target linker to place the sections and resolve relocations.

| Input ABI | Registers and pointers | Native output |
| --- | --- | --- |
| o32 | 32-bit pointers and four argument words, including on MIPS III with 64-bit GPRs | ELF32, both byte orders |
| n32 | 64-bit GPRs with 32-bit pointers | ELF32 with `EF_MIPS_ABI2`, both byte orders |
| n64 | 64-bit GPRs and pointers | ELF64, both byte orders |

For scalar classic MIPS32 and MIPS64, the ELF header identifies Release 1.
For both classic and microMIPS, Releases 3 and 5 share the Release 2 header
flags. Their ISA revision comes from `.MIPS.abiflags`. A scalar microMIPS
record carries the microMIPS ASE bit. Without this record the loader admits
the Release 2 subset. MIPS32 Release 1/o32 also admits MIPS16e with legacy NaNs.
The ELF header and any ABI record must agree on the MIPS16 capability.
Release 1 uses its own instruction encodings in
disassembly and lift.
For example, the encoding later assigned to EHB acts as SSNOP on Release 1.
ROTR requires Release 2 or a separately identified SmartMIPS extension.
[MIPS32 instruction set, EHB and ROTR](https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00086-2B-MIPS32BIS-AFP-05.04.pdf).

The backend selects the historical ISA or release, floating-point ABI and
position-independent addressing from the input. Function attributes can select
classic, MIPS16 or microMIPS encoding. A function override that changes the
input ISA or calling convention produces a diagnostic. Compressed function
symbols carry their instruction mode so a native linker can construct callable
pointers. The r8 SDK supports MIPS III/o32, MIPS V, MIPS16 and microMIPS o32,
and fixed-address output. The r9 SDK also emits scalar microMIPS64 bodies
for Releases 2, 3 and 5 in both byte orders. n32 retains ELF32 pointers and n64
retains ELF64 pointers. The r10 SDK adds scalar microMIPS64 Release 6
object and fixed-address output for these ABIs and byte orders. The target
layout records the pointer width and byte order across code and data sections.
Release 6 calls use a tagged address when switching between classic and
microMIPS functions. Clang preserves the mode on declarations. When a callee’s
mode is resolved at link time, LLD supplies the mode-switching thunk. On n64
the compiler keeps the full address of stack variables. On n32, a register call
can hold an upper-half ELF32 function address sign-extended to 64 bits.
NeverD matches that address and the instruction-mode tag to the callee before
emitting the call. For 64-bit field writes, five cross-word starting positions
have conflicting encodings in the reference manual.
The compiler emits an equivalent sequence with unambiguous instructions.
[Release qualification](evidence/mips-llvm-r10-micromips64r6.json).

The r11 SDK encodes both source registers of microMIPS R6 `ALIGN` in
architectural order. On microMIPS32 R6 it emits `jrc16 $ra` as the
halfword `0x47e3`. The pre-R6 return encoding `0x45bf` decodes as
`movep` on R6. Both 32-bit and 64-bit microMIPS R6 use `bc` for a
local unconditional branch, including a jump to a shared return path.
The lifter keeps a zero-offset `jrc` or `jalrc` target as a copy of the
incoming register before writing the link. This preserves the callable
value through n32's sign-extended GOT loads.
Selecting an older SDK yields a diagnostic for microMIPS R6 code
generation. The Unicorn fork also rejects the seven
reserved field values of the word operations `LSA` and `ALIGN`.
[Encoding and execution results](evidence/mips-llvm-r11-micromipsr6.json).

The r12 fork links direct calls between classic MIPS and MIPS16 and between
two MIPS16 functions. It preserves the ISA tag on function pointers and emits
the full source register number in MIPS16 moves to compact registers. It
expands a low product into `mult` and `mflo` after register allocation, so a
conditional calculation can stay in the block that uses its result. On pre-R6
microMIPS64, the compiler fills a register return's delay slot with a full-width
instruction when available. Otherwise it can emit a compact return.
[LLVM and LLD changes](https://github.com/NeverSight/llvm-project/pull/21).

The r13 fork links MIPS16 PIC calls and hard-float adapters, and emits
small-data and static TLS accesses in compressed code.
[r13 code generation and linking](https://github.com/NeverSight/llvm-project/pull/22).

The r14 assembler extends MIPS16 branches that exceed their short range.
It emits `R_MIPS16_PC16_S1` for a target in another object. LLD resolves the
signed halfword displacement in direct and relocatable links. The microMIPS
backend uses the ABI pointer width for compact word loads and stores,
including 64-bit base addresses on n64.
[r14 code generation and linking](https://github.com/NeverSight/llvm-project/pull/23).

The r15 assembler stops its initial mnemonic search on an exact match.
The instruction matcher then checks operands and ISA features. In a Linux
Release comparison against r13, assembly CPU time fell 2.21% on branches,
1.86% on arithmetic and 1.46% on a mix of 32 mnemonics. Each workload
produced identical object bytes across 48 paired runs. Building
`LLVMMipsAsmParser` as the first target in a fresh CMake directory now
generates the MC library's revision header.
[Fork change](https://github.com/NeverSight/llvm-project/pull/24) ·
[Assembly workloads and paired samples](https://github.com/gmh5225/test_mac_intel/actions/runs/45904234991).

The r16 fork resolves both widths of MIPS16 constant-pool word loads from
the word-aligned instruction address. It also emits the SP-relative form
when Clang takes the address of a local stack object. The C aggregate and
variadic caller below exercises both encodings in big- and little-endian o32.
[LLVM change](https://github.com/NeverSight/llvm-project/pull/25) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r16).

The r17 fork also assembles the MIPS16 text that Clang writes with
`-save-temps=obj`. This includes direct calls with delay slots, references
to local literal pools and compact or extended stack operands. For both
direct object output and reassembled output, it encodes stack adjustments
in units of eight bytes and fills executable alignment with a MIPS16 NOP.
The C calling-convention tests below exercise both paths in both byte orders.
[LLVM change](https://github.com/NeverSight/llvm-project/pull/26) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r17).

The r18 assembler accepts Clang's saved position-independent C assembly for
MIPS16 and microMIPS R6. The MIPS16 call uses the word-scaled PC-relative
GOT adjustment and the compact register call. For microMIPS R6 the
assembler selects the 16-bit register move and orders the two registers of
a compact equality branch so that it retains its condition. The MIPS
operand parser looks up the custom parser range once per instruction.
[LLVM change](https://github.com/NeverSight/llvm-project/pull/27) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r18).

The r19 assembler rejects delayed zero-compare aliases and delayed branch
macros on microMIPS R6. That ISA reuses the opcode space for compact
branches. The pre-R6 aliases retain their delay slots, and standard MIPS R6
retains its own encodings. The guest tests below execute both the taken and
fall-through paths on R2 and R6.
[LLVM change](https://github.com/NeverSight/llvm-project/pull/28) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r19).

The r20 fork emits physical exception call-site ranges and callable landing
pads for MIPS16 and microMIPS. The unwinder looks up returning frames by
instruction address and preserves the ISA mode when resuming them. A
compressed return address immediately past the last instruction finds the
caller's frame even when another function starts there.
[LLVM change](https://github.com/NeverSight/llvm-project/pull/29) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r20).

The r21 fork reads the MIPS return-address register directly for DWARF
lookups. The stored return address keeps the ISA bit required to resume
MIPS16 or microMIPS code. The n32 lookup uses an ABI-width word and n64
retains instruction addresses above 4 GiB.
[LLVM change](https://github.com/NeverSight/llvm-project/pull/30) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r21).

The r22 fork selects narrow loads for microMIPS code using 64-bit general
registers, including the n32 GOT entry for a C++ type descriptor. It also
encodes scalar word transfers to and from native 64-bit floating-point
registers in microMIPS and selects double-precision conditional moves. On
o32 R2 it uses the active floating-point register width for comparisons,
conditional moves, and stack saves and restores.
[Integer load change](https://github.com/NeverSight/llvm-project/pull/31) ·
[Word transfer change](https://github.com/NeverSight/llvm-project/pull/32) ·
[o32 floating-point change](https://github.com/NeverSight/llvm-project/pull/33) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r22).

The r23 ELF reader gets the floating-point register width from the MIPS
ABI flags. Default disassembly recognizes 64-bit coprocessor transfers in
microMIPS64R2 o32 and n32 objects and in the linked executables, in both
byte orders. All three published SDKs include the Mips target.
[ELF reader change](https://github.com/NeverSight/llvm-project/pull/35) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r23).

The r24 SDK pins the x86 partial-load code generation fix and the Windows child
process timeout fix. All three SDKs include the Mips backend. The MIPS target
sources are identical to r23.
[x86 code generation](https://github.com/NeverSight/llvm-project/pull/36) ·
[Windows process handling](https://github.com/NeverSight/llvm-project/pull/37) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r24).

The r25 fork links both Linux and bare-metal n32 bitcode as ELF32. It emits GP64 o32 doubleword returns and combines the ISA and floating-point ABI flags of selected archive members across native, Full LTO and ThinLTO inputs. The o32 linker uses floating-point adapters for calls between classic and MIPS16 functions. The same compatibility checks apply when relinking an existing static ELF from its original inputs. [MIPS fork changes](https://github.com/NeverSight/llvm-project/pull/39) · [Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r25).

The r26 assembler and LLD emit and resolve the general-dynamic and local-dynamic
TLS relocations used by MIPS16 o32 shared libraries in both byte orders.
[MIPS16 TLS change](https://github.com/NeverSight/llvm-project/pull/40) ·
[Release archives](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r26).

Selecting r7 limits
native object output to classic profiles with a qualified ABI.

The fork can compile ordinary LLVM functions for historical I–III ISAs.
Lifting an existing I–III function also carries its incoming pipeline state.
The SDK reports a missing execution context when that state reaches native
source lowering. Its roundtrip result then contains no object.

The fork also emits fixed-address code and data through
`addPassesToEmitBinaryRewrite`. It reports function ranges at their physical
byte addresses and tags pointers to compressed functions. The native checks
cover n64 addresses above 4 GiB. Direct calls check alignment and the jump
region selected by PC+4, including mode exchanges. Fixed-address emission
reports jumps that require a veneer and references that require linker-owned
GOT, GP or TLS state. For an executable built from available
relocatable objects, `neverd patch --relink` uses LLD to resolve the program
again. The `section` mode moves the selected function to a named output
section. The `inplace` mode checks its address, file offset, size and the
surrounding loaded bytes. Both modes first reproduce the entire input ELF
from its original link inputs. See the [manifest and CLI examples](#relinking-a-mips-elf-executable).

GNU binutils linked 48 rebuilt microMIPS64 objects across Releases 2, 3 and 5,
both byte orders, n32 and n64. GNU sim checked 288 returned values. A second
test placed a caller, a leaf and a function pointer at fixed addresses.
All 32 combinations of ABI, byte order, instruction modes and function order
preserved the two function ranges and passed 192 return-value checks.
The paired CPU measurements compare the fork's disassembly of byte-identical
classic n64 and microMIPS o32 inputs. Each 95% interval for the r9/r8 time
ratio included 1.
[ELF execution and performance results](evidence/mips-llvm-r9-micromips64.json).

<a id="relinking-a-static-mips-elf"></a>
<a id="relinking-a-mips-elf-executable"></a>

### Relinking a MIPS ELF executable or shared library

`neverd patch --relink` takes a linked executable or shared library, the original MIPS
objects and libraries in link order, a rebuilt object and the original LLD
script. It first reproduces the input ELF byte for byte. It then substitutes
the rebuilt object at the same position and links the complete program. The
original and rebuilt objects must each define the named global function with
a nonzero ELF symbol size. Keep the symbol table in the linked ELF.
The output inherits the permissions of the opened input ELF, including when
a build replaces the input pathname while the linker runs.

```json
{
  "objects": ["start.o", "calc.o"],
  "original": "calc.o",
  "replacement": "updated.o",
  "function": "calc",
  "layout": "base.ld",
  "sectionLayout": "section.ld",
  "section": ".calc.update"
}
```

Paths are relative to the manifest. Supply self-contained linker scripts.
If the original link used LLD's `--emit-relocs`, set `"emitRelocs": true`
so both links retain the static relocation records. The default is `false`.
This option works with `gcSections`. For fixed-address executables and
static PIEs, the tests check three calls to the updated function against
both their relocation records and their encoded branch destinations. The
calls use `.rel.text` on o32 and `.rela.text` on n32 and n64. Originals
and both updates ran on big- and little-endian Malta Linux at page sizes
of 4, 16 and 64 KiB. [Build and execution results](evidence/mips-r25-static-archive-upgrade.json).

Interpreted executables and versioned TLS libraries can retain their static
relocations alongside the dynamic relocations used by glibc. In a microMIPS
n64 library, LLD can record the high and low halves of `_gp - (function + addend)`
as two packed relocations. NeverD checks each linked immediate against the
tagged function address, the GP value and the instruction at the relocation
site. The R2 and R6 instruction encodings differ. Both store the immediate in
the second target-endian halfword. [Dynamic link and execution results](evidence/mips-elf-relink-glibc-gc.json).

If the original link used LLD's `--gc-sections`, add `"gcSections": true`
to the manifest. Both links then discard unreferenced input sections and
honor `KEEP()` in the corresponding layout. The default is `false`.
The fixed-address and static PIE tests cover both modes, all six ABI and
byte-order combinations, and archives containing native, Full LTO and ThinLTO
members. They check the bytes retained by `KEEP()` and the absence of the
discarded section in each original and update.
Interpreted fixed-address programs, dynamic PIEs and versioned shared
libraries also support this option. The glibc tests exercise both update
modes with lazy and immediate binding, including loading and reloading the
updated library with live thread-local data. When moving the only live
function out of `.text`, choose a linker-script anchor that survives garbage
collection. The TLS library fixture inserts its code after `.rel.dyn` and
aligns the function inside its output section, leaving LLD to place the
executable segment on a separate page.

With garbage collection enabled, the same Release-built files ran on Malta
Linux 6.1.128 at 4, 16 and 64 KiB. Each page size covered all 26 target
configurations and 944 process runs. Big-endian Octeon III covered classic
R2 o32, n32 and n64 at 8 and 32 KiB with 108 runs per page size. Across
the 20 kernel boots, all 3,048 exit statuses and output streams matched
their controls, including 672 same-process library reloads. The three-host
relink workflow builds and runs the dynamic matrix with garbage collection
both enabled and disabled for R2 and R6. Two QEMU instruction counters
also compared 160 fixed-address and PIE executables with their GC controls.
Across 640 paired runs, the selected function and the entire process
executed the same instruction counts for both link layouts.
[Kernel, toolchain and ELF identities](evidence/mips-elf-relink-glibc-gc.json).

List each ordinary static library in `objects` at its original position,
for example `["crt.o", "app.o", "calc.o", "libc.a"]`. Both LLD invocations
use the same archive and select its members as needed. Thin archives refer to
external members, so supply a regular archive at the original link. The
`original` and `replacement` entries each name a standalone relocatable object.
The r23 and r24 fork linkers also accept GNU archives without a symbol index
and the BSD and Darwin archive formats. Both modes preserve the linker's
member selection, including when two members share the same name.
A regular archive can contain native MIPS objects, Clang Full LTO bitcode
and ThinLTO bitcode together. Both patch modes have run with a native
archive member that calls one member of each bitcode kind. The fixture
places both callees before the caller and leaves an unreferenced member
with an undefined symbol in the archive.
Both modes have run with r24 bitcode members in indexed and unindexed GNU
archives and in BSD and Darwin archives, on all six ABI and byte-order
combinations. The archive stays in the same position for both links.
The linker checks the floating-point calling convention of each selected
archive member. A replacement can introduce a reference to a member the
original program never used. If its hard-float caller and soft-float callee
disagree on how to pass a `double`, both patch modes preserve the previous
output and report the ABI conflict.
The three CI hosts build all nine ordered pairs of native, Full LTO and ThinLTO
caller and callee objects for each ABI and byte order. Linux runs every
original ELF and both updates and checks the function placement.
For o32 MIPS32 R1 and R2, the floating-point archive test also compiles the
caller, callee or both in MIPS16 mode. It compares both words of two different
doubles and checks each function's ISA marker. A freestanding double-return
helper built for the selected ISA keeps an R1 input at R1 through the link.
The archive fixture accepts `--original-tools` to reproduce an existing ELF
with the fork that built it. Retained r25 inputs covered 54 classic profiles
and 108 o32 MIPS16 profiles. Both modes matched 324 independent links and
preserved the existing output for 324 incompatible updates. The 486 Linux
executions checked the original and both updated functions.

Whole C library archives were also tested in all six ABI and byte-order
combinations with native, Full LTO and ThinLTO inputs. In the Ubuntu glibc
archives, selecting `ffs.o` introduced an executable-stack requirement and
both modes rejected the update. Each retained musl archive was built from
source with r25. Its selected `ffs.lo` ran with a non-executable stack in
every original and update.

A second run started with only `abs` selected from each musl archive.
A section update could introduce `ffs`, then either mode could update the
function while keeping `ffs`. A subsequent section update could also remove
it. Inplace updates that introduced or removed the member were rejected
even when the function kept its address, size and section. The independent
links changed the load layout or bytes outside the function. All four
two-update mode orders ran on Linux. The same 144 executables returned their expected
values on 10 emulated Malta boots. Linux 4.19.249 used 4, 16 and 64 KiB
pages. Linux 6.12.40 used 4 and 64 KiB pages. Each configuration ran in
both byte orders.
[Archive identities and execution records](evidence/mips-r25-static-archive-upgrade.json).

In a release comparison with equal invocation counts, both Linux x86-64 hosts
measured a small-archive cost when updating retained r25 objects `inplace`.
Median elapsed time increased by 0.255 ms (paired 95% interval 0.174–0.529 ms)
and 0.231 ms (0.111–0.645 ms). Both hosts were faster with the large archives
in both modes. On macOS arm64 the small retained `inplace` elapsed-time
interval included zero. On Windows x64 a small retained `section` update
took 1.174 ms longer (0.149–2.131 ms). Large retained updates took 8.54 ms
less in `section` and 6.76 ms less in `inplace` on that host. Each host
timed 6,912 complete CLI commands and executed 864 MIPS programs. All 864
Windows-produced ELF hashes and exit statuses matched macOS. The candidate
r26 CLI reads each private staged input into a size-matched buffer before
running the linker. [Measurements by host, input age, archive size and mode](evidence/mips-r25-static-archive-upgrade.json).

The integer fixture also replaces a MIPS16 function in both byte orders of
o32 on the QEMU 4KEmR1. It executes both patch modes with a classic entry
and with a MIPS16 entry. The hard-float archive fixture runs on the 74Kf.
For o32 and n64 in both byte orders, the cross-version test starts with
the complete ELF produced by r24. It keeps the r24 startup object, original
function object and mixed archive. The old linker reproduces that ELF, then
the corrected fork links the rebuilt function in each patch mode. This
covers a native function and a function compiled through `ld.lld -r` with
Full LTO or ThinLTO.

An incremental build can retain r25 archive members while replacing one
with r26 `llvm-ar`. The macOS Release test rebuilt one of two bitcode
callees with r26, alternating which callee used Full LTO and ThinLTO.
The native caller and the other members kept their bytes and archive order.
Across all six ABI and byte-order combinations, indexed GNU, unindexed GNU,
BSD and Darwin archives produced 96 fixed-address or static PIE originals.
All 192 updates matched independent LLD links. Under MIPS Linux user-mode
emulation the originals returned 25 and both updates returned 37. The four
archive formats yielded 72 distinct ELFs. Those files also ran 360 times
across ten full-system Linux boots with 4, 16 and 64 KiB pages. The reported
entry PC matched the linked entry for fixed executables and a page-aligned
positive load bias for static PIEs. Reusing an ELF built before the archive
edit failed the original-link check in all 192 attempts and preserved the
existing output bytes and permissions.

For n32, the linker must recognize the 32-bit ELF class of MIPS64 bitcode.
The r23 and r24 compilers produce n32 bitcode that the corrected linker can
consume in either byte order. Their own linkers reject that bitcode when
combined with native n32 objects.
[n32 LTO support in the LLVM fork](https://github.com/NeverSight/llvm-project/commit/76f4fac4781bfba671631ffabcb21ccd9bd58125).

For retained r24 bitcode, a three-host Release comparison measured the whole
patch command against r24 LLD. It timed both the stock candidate and a
diagnostic LLD built with the r24 symbol-table reader. The 10,368 timed
updates exclude 864 warmups. With stock LLD on Linux, a `section` update
used 0.073 ms more CPU (0.20%, paired 95% interval 0.020 to 0.313 ms).
The wall-time intervals for both modes included zero on Linux, macOS and
Windows. All 216 Linux process exits matched, including executables from
each host. [r24 inputs and native timing samples](https://github.com/NeverSight/NeverD/actions/runs/47020603089).

When the selected function itself uses Full LTO or ThinLTO, run the fork's
`ld.lld -r -o calc.o calc.bc` during the original build. Keep that relocatable
ELF object and generate the replacement the same way. Use the corrected
fork linker for this step on n32 as well.

For freestanding n32, Clang writes the same `mips64-unknown-none-elf`
or `mips64el-unknown-none-elf` triple used for n64. Its IR data layout
records 32-bit pointers. The fork uses that layout when linking native
objects with bitcode or producing the standalone function object. The
n32 result has ELF class 32 and the `EF_MIPS_ABI2` flag in both byte orders.

Write file-specific selectors with the same relative
path as the object argument, for example `"../objects/unit.o"(.text.calc)`.
Objects from different directories can share a basename. A selector such
as `*(.text.calc)` matches that section in any object. Link the
original with the same LLD driver, object order and layout, for example
`ld.lld -static -T base.ld -o app start.o calc.o`.

For a static position-independent executable (PIE), link the original with
`ld.lld -static -pie --no-dynamic-linker -T base.ld -o app start.o calc.o`.
NeverD recognizes an `ET_DYN` executable with `DF_1_PIE`, no interpreter
and no shared-library dependencies. It uses the same PIE options for both
links. The manifest is the same for a fixed-address executable and a static
PIE. In a PIE, `inplace` retains the function's address relative to the
image base. Linux chooses the load address when it starts the process.
For a second update, use the object and linker that produced the first
update. Use its actual layout as `layout`, including the section script
if the first update moved the function. Either mode can follow either
first update.

For a dynamically linked executable, include the original MIPS shared
libraries in `objects` at their link positions. The selected function and
its replacement still come from standalone relocatable objects. The original
ELF supplies the interpreter path, fixed-address or PIE mode, runtime search
path and immediate-binding or origin flags. The product must preserve the
interpreter, ordered library dependencies, search path and dynamic flags.
Both links use private snapshots of the same inputs. Keep the target runtime
libraries available when running the resulting executable.

For a shared library, set `"shared": true` in the manifest. Supply its
original link layout, ordered link inputs and rebuilt function object. LLD
reproduces the original library with `-shared` and its recorded SONAME
before creating the update. A library linked with `-Bsymbolic` records
`DF_SYMBOLIC`, so NeverD restores that option for both links. For a selective
LLD policy, record the original option in the manifest as
`"symbolicBinding": "functions"`, `"non-weak"` or `"non-weak-functions"`.
These correspond to the three `-Bsymbolic-…` options. LLD leaves the policy
out of the dynamic flags. Keep the GNU version definitions in the layout
used by each mode. NeverD compares the public dynamic symbols, their versions,
bindings and data sizes, and the version definitions and their parents.
This check requires the loadable dynamic symbol and version tables to have
matching ELF section headers.

For a public data object, both modes preserve the alignment a consumer linker
can infer from its allocated section and symbol address. A consumer may depend
on that alignment when accessing the object in the library or when allocating
storage for a copy relocation. Both modes also preserve the object's bytes
covered by a readable `PT_LOAD`. A section layout can keep a versioned
symbol in the file while omitting its storage from the runtime image. The
CLI rejects that update before publishing it.

With `linuxPageSize`, both modes also preserve reads that become possible
after glibc applies GNU RELRO. The loader sets whole pages to read-only,
rounding both ends of the last RELRO range down. An export in a load segment
without `PF_R` can therefore be readable, even just before the declared
RELRO start. A `section` update may move those bytes to another readable
mapping. Moving them outside readable storage rejects the update and
preserves the previous output.

An existing consumer can also write the bytes of an exported object that its
original library mapped writable. Both modes preserve those writable bytes
when the object moves, including zero-filled storage. Moving them into a
read-only load segment or the declared GNU RELRO range rejects the update.
With `linuxPageSize`, the check also accounts for the pages that glibc protects
after relocation at startup or at the first `dlopen`.
With `--execute-with-sysroots`, the symbolic qualifier reads the guest's
`AT_PAGESZ` and writes the first and last bytes of a versioned export with
both lazy and immediate binding. On a 16 KiB guest it also opens the
independently linked, incompatible library and checks that Linux reports
`SEGV_ACCERR` at the requested byte. The [RELRO page qualification](evidence/mips-export-relro-pages.json)
records the toolchain pairs, kernel builds, and observed exits.
The 4 KiB test also moves a 128-byte object across opposite ends of RELRO.
Each layout leaves exactly 64 bytes writable. The retained consumer writes at
offsets 0 and 64 to check which half is writable. Both modes reject a change
of half and preserve the last compatible output.

For an exported TLS symbol, NeverD checks the alignment that its original
section and TLS segment guarantee at startup and on dynamic allocation.
A replacement can provide stronger alignment. Lowering the segment alignment
or moving the symbol to a less aligned offset can break an existing consumer
even if the symbol keeps its name, version and size. Both modes reject that
change before publishing the library.

A shared library can export two versions of the same function or object.
For example, `hook@MIPS_1` and `hook@@MIPS_2` are both available to
`dlvsym`. The `@@` version is the one returned by `dlsym`. Both relink
modes preserve that choice for functions, ordinary data and thread-local
objects. Changing an export's default version or the size of an exported
data or thread-local object fails the public-interface check and preserves
the prior output.
On classic MIPS Release 2, the qualifier runs a glibc consumer linked against
the original library for all six ABI and byte-order combinations. Its main
thread and a worker compare direct TLS references with `dlsym` and `dlvsym`,
write distinct values and check that each thread retains its own values
after both relink modes, with lazy and immediate binding. The same consumer
checks an initialized historical TLS array and a 64-byte-aligned default
version in `.tbss`. Each thread checks all 65 zero-filled bytes before
writing the first and last bytes.

The interpreted-program qualifier links against glibc and a shared library
that uses thread-local storage. It checks fixed-address executables and PIEs
for o32, n32 and n64 in both byte orders on MIPS Releases 2 and 6. It uses
the appropriate target interpreter for each ABI, checks both patch modes
against independent LLD output and runs the program with lazy and immediate
binding.
The qualifier relinks each executable and shared library with 4, 8, 16, 32
and 64 KiB `linuxPageSize` manifests. Each result must match its direct LLD
link byte for byte.
The default matrix also calls a MIPS16 o32 function on Release 2 and a
microMIPS o32 function on Release 6 from classic MIPS code. The CI build
uses `--all-micromips` to include microMIPS o32, n32 and n64 on both releases
in both byte orders. It checks the ISA marker of the updated function in each
executable and shared library. To run all 26 profiles, pass
`--micro-qemu-dir` to the qualifier's `execute` command and supply the
six Linux-user interpreters built by
`scripts/fixtures/mips_relink/build_micro_qemu_user.py`. The builder verifies
the Ubuntu source archive and the CPU model and decoder from the recorded
Unicorn revision.

On microMIPS32 Release 2, changing the fixture's addition from +5 to +6
keeps the function at six bytes. Changing it to +9 requires eight bytes.
Both byte orders ran the fitting update in place and ran the larger update
in its own section. An attempted in-place update with the eight-byte
function preserved the previous output. Across the 26 profiles, 810 updates
matched a direct LLD link and 140 invalid requests produced the expected
diagnostic. Linux-user ran 736 processes. Four additional Linux 6.1.128
Malta boots ran 344 microMIPS cases and 336 classic controls using the
supplemental software CPU models.

A macOS Release build of NeverD linked against the candidate fork SDK repeated
all 950 CLI commands. Its 654 files matched the independently built inputs
and outputs byte for byte. The resulting programs passed 736 Linux-user
executions and another 736 executions across six emulated Linux kernel boots.

Retained r25 objects and linker scripts reproduced 28 original fixed-address
and PIE executables across 14 compressed configurations. All four sequences
of two updates ran with lazy and immediate binding. The 88 section outputs
and 88 inplace outputs matched independent links byte for byte. On microMIPS
R2 o32, section mode moved a six-byte function into an eight-byte extent.
Inplace mode then replaced the eight-byte function at the same address in both
byte orders.
The same replacement exceeded the original six-byte extent in all four
fixed-address and PIE controls. [Command and execution results](evidence/mips-micromips-interpreted-2026-12-03.json).

The same qualifier updates a versioned library in both modes and runs the
same consumer against each result. The consumer starts a second glibc thread
and checks that local, exported and imported TLS retain independent values.
Its library uses both general-dynamic and initial-exec TLS from another
versioned library. An alternate library provides the
function under a different version. The relink command preserves the
previous output on that error, and glibc reports the missing version when
given the alternate library directly. A second consumer starts a thread before
opening the library with `dlopen`. Both threads call the versioned function
and check their own TLS state with lazy and immediate binding. The same
consumer checks a missing version through `dlvsym`.

A third consumer keeps both threads and the TLS provider alive while it
renames the updated library over the original pathname. Each thread calls
the old handle twice after publication. On reopening the library, each
thread checks the new function, freshly initialized library TLS and the
provider counters it accumulated before the reload. All 26 profiles passed
with lazy and immediate binding. The 208 Linux-user runs included 52 each
for section updates, inplace updates, identical replacements and incompatible
symbol versions. Six Malta Linux 6.1.128 boots repeated all 208 checks and
matched the output streams and exit status for every process. The current
reader also ran the original 736 cases from the earlier artifact archive. [Same-process results](evidence/mips-micromips-interpreted-2026-12-03.json).

The macOS SDK client also updated the active library directly while the
two Linux-user threads held its original handle. All 104 publications
across both modes matched independent links. Another 104 requests were
refused while the original pathname and open descriptor still referred
to the same file. Both threads completed their old-handle and reopen
checks in all 208 processes. [Live CLI results](evidence/mips-micromips-interpreted-2026-12-03.json).

For versioned microMIPS libraries produced by r25, both update modes also
worked in all four two-update sequences. The 12 configurations covered
Release 2 and Release 6 across o32, n32 and n64 in both byte orders. All 72
updates matched an independent link byte for byte. The original consumers
started with each library and loaded it after creating a thread, for 336
Linux executions with lazy and immediate binding. [Library results](evidence/mips-micromips-interpreted-2026-12-03.json).

For r25 shared libraries with retained instruction relocations, the
two-update test covers 26 profiles. Classic MIPS and microMIPS each cover
R2 and R6 across o32, n32 and n64 in both byte orders. MIPS16 covers o32
R2 in both byte orders. Pass `--upgrade-isas classic micromips mips16` to
both `build` and `execute --library-upgrades`. The build uses
`--original-tools` for r25 Clang and LLD and `--tools` for the r26 updates.
Both commands use `--emit-relocs` and optionally `--gc-releases 2 6`.
Execution uses `--micro-qemu-dir` for the supplemental microMIPS interpreters.

The same test restores the original object after each first update. It uses
r26 LLD to reproduce the installed library and r25 LLD to link the retained
object. A `section` rollback moves the function back to `.weight.base`. An
`inplace` rollback restores it at the same address. Both must reproduce the
entire r25 library byte for byte. The unchanged glibc consumer holds both
generations open, calls each one, and checks thread-local values before and
after reopening the restored library under lazy and immediate binding.
With each binding policy, the consumer also tests the restored function
against the newer generation's expected return value. For both `section`
and `inplace`, it must exit with status 93 before renaming the file. The
test checks that the installed and pending libraries retain their original
bytes. The consumer joins its worker before the stack storage for the thread
barrier goes out of scope.

The CLI products matched independent r26 links in 1,580 byte comparisons
across five Linux page sizes and both garbage collection settings. The
original r25 callers then made 2,496 Linux-user runs, including 832
same-process reloads. Startup and late loading returned 38, 42 and 50 for
three successive classic MIPS or MIPS16 libraries, and 42, 46 and 50 for
microMIPS. In all four MIPS16 update sequences, the library kept initial-exec
TLS until the first `section` update. The new helper then used local-dynamic
and general-dynamic accesses alongside its explicit initial-exec import.
The MIPS16 check decodes each retained TLS instruction at its recorded
address in `observe_tls`. For an initial-exec or dynamic GOT reference, the
decoded displacement must reach the loader relocation for the named TLS
object. Local-dynamic high and low parts must encode the object’s offset
from the dynamic thread pointer. Both byte orders rejected swapped symbols,
duplicate relocation sites, and incorrect GOT slots in the linked libraries.

All 26 profiles also ran on emulated Malta machines with Linux 6.1.128
at 4, 16 and 64 KiB. Octeon III covered 8 and 32 KiB for big-endian classic
R2 on all three ABIs. Across 64 boots, all 8,064 exits and output streams
matched the reference, including 2,688 same-process reloads.
[Retained relocation and runtime results](evidence/mips-elf-relink-glibc-gc.json).

The current reload consumer opens both files with the same SONAME before
renaming the update over the original. Two existing threads alternate calls
through the two handles and check their independent library TLS and shared
provider counters. Closing both handles and reopening the published library
resets its TLS in both threads. In six Linux-user configurations, 1,664
reloads covered both binding modes and included 312 incompatible-version
controls. Across these configurations, 4,820 CLI products matched direct
LLD links, and all 6,272 target processes returned the expected results.
The r25 reader also ran on the same Malta and Octeon III kernel configurations
listed above. All 64 boots matched the expected exit statuses and output
streams across 8,064 executions, including 2,688 overlapping reloads.
[Shared library qualification](evidence/mips-elf-relink-glibc-gc.json).

The reload consumer also creates fresh threads at four points in the update,
from the first open through the final reopen. Each thread checks the initial
TLS values and addresses against its creator, then calls each available
library twice. With both handles live, the libraries have separate TLS and
share the provider counter within that thread. The six Linux-user runs
created 6,656 threads across 1,664 reload processes and all 26 target profiles.
Rebuilding through the public CLI matched 4,820 direct links and passed
6,272 target runs, including those 1,664 reloads. In a separate check, all
104 unmodified runs passed and all 416 runs with a stale TLS value or an
aliased handle failed at the expected point.
[New-thread results](evidence/mips-elf-relink-glibc-gc.json).

The full-system Linux 6.1.128 tests ran the earlier 16-configuration matrix
at 4, 16 and 64 KiB on Malta in both byte orders. Each page size covered
504 process runs, including 56 with original r25 consumers. Two Octeon III boots covered
8 and 32 KiB on big-endian Release 2 for o32, n32 and n64, with 84 runs per
page size. All 1,680 exits and output streams matched the reference results.
The o32 and n32 glibc thread tests on the 64-bit Octeon kernel required
`CONFIG_COMPAT_32BIT_TIME=y`. With it disabled, 28 invocations on the 8 KiB
kernel aborted in glibc, including the original programs.
[Kernel and process results](evidence/mips-interpreted-linux-pages-2026-12-03.json).

Changing a MIPS16 library from initial-exec to dynamic TLS can move a
function even when its machine-code size stays the same. In a tested o32
library, the 34-byte entry moved by 108 bytes in both byte orders. The
`section` update ran with the original consumer. `inplace` reported the
range change and preserved the previous output. Keeping the original TLS
model allowed an `inplace` update of the same entry.

The published r25 LLD can link an initial-exec MIPS16 object produced by the
r26 compiler in either mode. The library's general-dynamic and
local-dynamic TLS accesses use four relocations that r25 LLD reports as
unknown (106–109). Both modes
preserve the previous file when this link fails. To update an r25 original
with these objects, use r25 for `--original-linker-path` and the r26 fork
linker for `--linker-path`. [MIPS16 TLS relocation support](https://github.com/NeverSight/llvm-project/pull/40).

```sh
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=section -o app.section
neverd patch app --relink=build.json --linker-path=/path/to/ld.lld --mode=inplace -o app.inplace
```

When upgrading LLD, pass `--original-linker-path=/path/to/old/ld.lld`
alongside `--linker-path=/path/to/new/ld.lld` for either mode. The first
driver must reproduce the entire original file, including the linker
version recorded in `.comment`. Two builds of the same LLVM revision can
record different repository URLs there. Use the original driver in that
case as well. The second driver must produce a fresh ELF. If it exits
successfully without writing one, both modes report an error and preserve
any previous output. By default both links use `--linker-path`, which
defaults to `ld.lld`. Relative linker paths and relative entries in `PATH`
are resolved from the directory where you invoke NeverD.
For small links, NeverD uses one worker with drivers named `ld.lld` or
`ld.lld.exe`. It uses the driver's default parallelism for larger links.

For a Linux program, set `"linuxPageSize": 65536` in the manifest to
require a 64 KiB page layout. The optional field accepts integer byte
counts of 4096, 8192, 16384, 32768 and 65536. Both modes check the
original and rebuilt ELF before publishing. The entire program header table
must fit in one target page. File-backed mappings must
have congruent file and virtual offsets. Occupied load pages must be in
ascending order and disjoint, including zero-filled tails. A conflicting
layout reports the target page size and segment address. Omitting the
field uses the target-independent MIPS checks. Read the deployment kernel's
page size with `getconf PAGESIZE` or `getauxval(AT_PAGESZ)`. For deployment
on several page sizes, validate the same link inputs with each page size in
use. In a shared library, glibc rounds both ends of GNU RELRO down to page
boundaries. A data object that stays writable on 4 and 64 KiB kernels can
become read-only on a 16 KiB kernel. On 4 KiB Linux the table can contain
up to 128 headers for o32 or n32, or 73 for n64. Non-loadable headers also
count.
[Linux program header checks](https://github.com/gregkh/linux/blob/v6.1.128/fs/binfmt_elf.c#L466-L491).

If the original maps its complete program header table in a readable
`PT_LOAD`, a Linux relink preserves that mapping for startup code that
reads `AT_PHDR`. The table may move with the program. For an explicit
LLD `PHDRS` layout, keep `FILEHDR PHDRS` on the header-bearing load in
the section script. The entry-stack fixture reads the relocated table on
Linux 4.19, 6.1 and 6.12 in both byte orders across all three ABIs.
[Linux 4.19 auxiliary vector](https://github.com/gregkh/linux/blob/v4.19.249/fs/binfmt_elf.c#L248-L253)
and [Linux 6.1 program header mapping](https://github.com/gregkh/linux/blob/v6.1.128/fs/binfmt_elf.c#L1185-L1193).

An unaligned pure BSS segment also needs congruent offsets for deployment
across kernel versions. With 64 KiB pages, Linux 4.19.249 and 6.1.128
faulted on the tested incongruent layout. Linux 6.12.40 ran the same six
ABI and byte-order combinations successfully. Adding four file-backed bytes
made the layout fail on all three kernels. The page-size check therefore
covers that leading partial page even when `p_filesz` is zero.
Linux 4.19 and 6.1 also clear the final partial file page when BSS extends
beyond it. A read-only final load must end its file-backed data at a page
boundary if the kernel needs to zero that tail. A writable final load
permits a partial-page tail. On Linux 6.12.40 a test program started with
the read-only layout but found nonzero words in its BSS. An aligned final
BSS and an interior read-only BSS followed by a separate load passed the
same zero-initialization test on all three kernels.
[Linux 6.1 loader](https://github.com/gregkh/linux/blob/v6.1.128/fs/binfmt_elf.c)
and [Linux 6.12 loader](https://github.com/gregkh/linux/blob/v6.12.40/fs/binfmt_elf.c).

The disjoint-page rule also applies to two read-only segments that map the
same file page. Linux 4.19.249 faulted on this layout with 16 and 64 KiB
pages in both byte orders for all three ABIs. Linux 6.1.128 and 6.12.40
ran the same executables with 64 KiB pages. Placing the two segments on
separate pages worked on all three kernels.
[Linux 4.19 loader](https://github.com/gregkh/linux/blob/v4.19.249/fs/binfmt_elf.c).

A shorter LLD producer string can shrink `.comment` and move the section
table. If the first load segment includes the ELF header, this changes
`e_shoff` even when the function is the only code that changed. For an
inplace update, the original link map gives the position and size to reserve
for `.comment`. This o32 layout reserves the original 267-byte section
following `.mdebug.abi32`.

```ld
SECTIONS { .comment 0 : { *(.comment) . = MAX(., 267); } }
INSERT AFTER .mdebug.abi32;
```

The original linker must still reproduce the entire input ELF with this
layout. The new linker keeps its own producer string. A longer string
can still move the section table and fail the inplace check.
The replacement object's source filename can also change the string table
size. Rebuilding the translation unit with its original basename avoids
that source of layout changes.
For a static PIE originally linked with fork r23, compiling just the r24
replacement with `-fno-ident` kept the original layout in all six tested
ABI and byte-order combinations. Reserving space from the first link
also worked with both compiler strings present. The relinker checks the
actual loaded bytes in either case.

In `section` mode, `sectionLayout` must place the function in the named
executable output section at a range disjoint from its original range. The
function can grow, and LLD resolves the callers. The layout can move the
named program entry along with the other sections while preserving its ISA
mode. In `inplace` mode, the original layout is reused and
the last two manifest fields are optional. The function must fit its original
range at the same virtual address and file offset. The program entry, load
segments and all loaded bytes outside that range must match the original.
Both modes check the target ABI before publishing the executable atomically.
The loader validates the MIPS ELF tables and mappings. The relinker locates
the named function directly in the symbol table.
The entry address in each ELF must point to file-backed bytes in a
`PT_LOAD` segment with `PF_X`. Bit zero selects the entry ISA mode.
A read-only startup segment without execute permission or a `NOLOAD`
startup section fails this check even when the rebuilt function is executable.

The runtime qualification uses the NeverSight LLVM fork's code generator,
assembler and ELF linker. Each row below runs in both byte orders with the
original program and both relink modes.

Freestanding programs can give initialized data separate load and run
addresses using `AT(...)` in the linker script. The board fixture copies
three words from the physical load address into RAM before calling the
updated function. Malta and MIPSsim boot the original and both updates for
all six ABI and byte-order combinations. Omitting the copy produces a
distinct exit status. With the same RAM address, `section` also supports a
replacement that moves the physical load address. `inplace` requires the
original `PT_LOAD` layout, including `p_paddr`.

The Full LTO and ThinLTO variants retain the board driver as bitcode in
a static archive. They link the original and rebuilt functions into
relocatable ELF objects before applying each update. Both board models
also run o32 on a MIPS64R2 CPU. The driver passes a 64-bit argument and
checks a result that carries into the high word, exercising the o32
register pair in each byte order.

The board suite also links an R1 driver with an R2 function that rotates
a word loaded from ROM. The linked ELF must advertise R2 in its file
header and in `.MIPS.abiflags` for either patch mode. This covers native
archive members, Full LTO and ThinLTO. A dormant R6 archive member is
valid in the same link. If a replacement calls it, both modes diagnose
the incompatible ISA and preserve the prior output. When assembling a
mixed-ISA text listing separately, select a CPU that supports its instructions.

DWARF 4 and 5 fixtures exercise all three ABIs in both byte orders. The
runner checks the function's debug address range against its linked symbol
and reads the file and line at the linked instructions. Both modes carry
the rebuilt function's new source line. The n64 fixtures place the
function above 4 GiB.

Fourteen entry-point fixtures use `_start` as a global alias of the
function selected for relinking. The loader starts at that function in
classic and microMIPS mode for all three ABIs, and in MIPS16 mode for
o32. Both layouts preserve the alias, its encoding and the ELF entry
address for the linked function. Each updated executable must match an
independent link and exit with the replacement's status.

| Instruction set | ABIs | Entry points |
| --- | --- | --- |
| MIPS I, II | o32 | Classic |
| MIPS III, IV, V | o32, n32, n64 | Classic |
| MIPS32/64 R1, R2, R3, R5, R6 | o32, n32, n64 | Classic |
| microMIPS R2, R3, R5, R6 | o32, n32, n64 | Classic and tagged microMIPS |
| MIPS16 R2 | o32 | Classic and tagged MIPS16 |

The release-based o32 rows run on both MIPS32 and MIPS64 ISA profiles. The
fork marks a MIPS64/o32 executable with `EF_MIPS_32BITMODE`, ELF32 and the
o32 ABI. The manifest command loads the ELF structure and validates the
original link inputs directly. `neverd identify` reports the ELF profile.
These rows qualify static relinking. Instruction lifting for
MIPS64/o32 currently supports classic historical MIPS III.

These 140 configurations call the rebuilt function three times. Six cover
same-size replacements, and 134 cover shrinking replacements. All also link
a larger replacement in `section` mode and observe exit status 161. The
same object must fail in `inplace` mode and preserve the previous output.
The runner checks the function size, file offset, ISA marker and exact ISA
revision in `.MIPS.abiflags`. Shrinking n64 images place code above 4 GiB.

The six classic R2 base programs undergo a second source update in all four
orders of `section` and `inplace`. Their exit statuses progress from 25 to
37 to 49. Each second output must match its independent complete LLD link.
Reusing the first generation's input objects must preserve the last
successful output and report that they do not reproduce the executable.
For each of the six, both modes also replace the input at a pathname with
spaces and Unicode characters. These links use read-only manifests, layouts
and objects. The layout selects two different `unit.o` files by their
manifest-relative paths, including one in a sibling directory. The guest
runner receives those executables after comparison with independent LLD
links and a stale retry that checks their bytes and host file permissions.
Both steps also check that a second hard link still names the original
executable with its original permissions.
The same six programs exercise a failed final rename in each mode. The host
test holds the previous output open on Windows and uses a nonempty output
directory on POSIX. It checks the previous ELF and temporary-file cleanup,
then removes the obstruction and repeats the command with identical inputs.

On Linux, `qualify --live-programs` starts the original ELF under QEMU
user mode and waits for its ready byte. While that process waits on stdin,
the CLI replaces the executable at the same pathname. The updated program
starts before either process resumes. The original returns 25, the update
returns 37, and sending the wrong byte returns 93. The test covers both
placements for all six classic R2 ABI and byte-order combinations.

Four full Linux 6.12.40 Malta boots also exercised this sequence with
the prebuilt CLI outputs. The guest renamed each output onto the active
pathname and observed all 72 expected process exits at 4 and 64 KiB in
both byte orders. A separate macOS check retained an open descriptor and
memory mapping of the original through publication and a stale retry.
[Executable publication results](evidence/mips-elf-relink-process-publication-2026-11-30.json).

Six classic R2 configurations also carry 16 MiB of initialized read-only
data and 64 MiB of BSS. The guest reads both ends of each object, writes the
last BSS byte, and checks that the first byte stays zero before calling the
replacement. The runner checks the file and memory extents in the ELF load
segments and compares both updated executables with independent LLD links.

Six more classic R2 programs each carry 4,096 function pointers. The object
reader checks every relocation's offset, width, symbol and addend. The guest
compares every linked pointer with the current function address before running
the calls. The runner also compares both outputs with independent LLD links.

The fork Clang also compiles a C caller and callee in separate translation
units. The caller passes a structure by value and receives a 24-byte result
in caller-owned storage. Signed integers and 64-bit variadic arguments cross
the register and stack boundary. The caller checks all three result fields
and exits with 43 for the original or 89 for either replacement. This covers
classic MIPS and microMIPS R2 for o32, n32 and n64 in both byte orders, plus
MIPS16 o32 in both byte orders. At each of `-O0`, `-O2`, `-Os` and
`-O3`, the tests compile both translation units directly to objects and
through saved assembly with Clang’s `-save-temps=obj`. Both paths run the
original executable and both replacement placements.
The regular `-O2` and `-Os` cases also read an eight-element array defined
in the caller. The callee computes its weighted sum inside the rebuilt
function. The caller checks the result after the update. The execution
records include the linked function size for each optimization level.
Four more MIPS16 builds pass a 2,064-byte array to a separately compiled
helper. The callee checks both ends of that array along with the incoming
stack arguments after the frame grows beyond one SAVE instruction. The n64
programs run above 4 GiB.

The `-O2 -fPIC -mabicalls` version uses a classic process entry that calls
the C driver through `$t9`. It covers classic MIPS and microMIPS R2 and R6
on all three ABIs in both byte orders, plus MIPS16 R2 on o32. Direct object
output and saved assembly each go through both relink modes. The guest
checks the aggregate result and the weighted sum. The ELF reader checks
the call and data relocations in the caller and both callees, and the addresses
of `calc`, `finish` and `weights` in the GOT of each linked executable,
including the ISA bit on compressed function pointers.

A separate hard-float C caller selects between two double arguments. It checks
the exact result bits for signed zeros, NaN payloads, infinities and subnormals,
then checks single-precision comparisons and volatile double loads and stores.
The original exits with 41 and either replacement exits with 73. Each updated
file must match a complete independent LLD link. All 24 classic and microMIPS
R2/R6 configurations run on the fork CPU models. QEMU also runs the classic
cases and the o32 microMIPS R6 cases.

For o32, the same caller runs with FPXX, FP64 and FP64A on classic MIPS
and microMIPS in both byte orders, with either `-march=mips32r2` or
`-march=mips64r2`. It also selects double results using
ordered and unordered single-precision comparisons. The test checks the
CPR1 register size, GNU FP ABI and odd-register flag on each input object
and each linked executable. It checks that `PT_MIPS_ABIFLAGS` points to
the record Linux reads at process startup. The fork CPU models run every
FPXX executable with both paired 32-bit and native 64-bit floating-point
registers. QEMU linux-user independently runs the classic MIPS32R2 cases.
The classic MIPS64R2 originals and both replacements also ran on big- and
little-endian QEMU Malta systems with a 64-bit Linux kernel, o32 compatibility
and `CONFIG_MIPS_O32_FP64_SUPPORT=y`.
[Linux MIPS ELF loader](https://github.com/gregkh/linux/blob/v4.19.249/arch/mips/kernel/elf.c#L85-L121).

The r21 upgrade retains the original startup object, classic caller and o32
ELF for 12 MIPS32R2 and 12 MIPS64R2 configurations. The old callee selects
a double by the sign bit of the input. The r22 replacement selects the first double
if the comparison is unordered or the first input is greater than or equal
to the second. The check disassembles the replaced function and requires its
single-precision comparison and double-precision conditional move. Both
placements run signed zeros, NaN payloads, infinities and subnormals and
must match a direct r22 link. The original linker script reserves the
callee slot with zero fill and aligns the nonloaded producer section.

For the six microMIPS64/o32 originals, r21 compiles the double load in a
classic C helper. The compressed callee calls it through a function pointer.
The retained caller also invokes the callee indirectly, so both links record
the same `$t9` usage in the loaded `.reginfo` section. The r22 replacement
performs the floating-point loads and conditional move in microMIPS code.
Earlier upgrade manifests retain their original set of 12 configurations.

The r22-to-r23 floating-point upgrade keeps the r22 startup, caller,
comparison helper and original callee. The r23 compiler builds only the
replacement. All 48 original ELF files matched the r22 qualification
hashes, including the six native microMIPS64/o32 register-width cases.
Both placements matched direct links and all 144 programs returned their
expected status. To repeat this check, run the relink qualifier's
`upgrade --c-calls fp-select` with the two fork tool directories, then
run `execute` on its products.

The C++ upgrade keeps the r22 caller, original callee and unwind data
for 26 ABI, byte-order and encoding combinations. The class-catch and
nested-rethrow fixture runs with both the GNU and fork unwinders. Its
52 originals, 52 section updates, 52 inplace updates and 52 outer-catch
controls all returned the expected status. The qualification checks 100
original executables and 96 original objects against hashes taken from
the earlier Linux and Windows r22 builds.
[Linux build](https://github.com/NeverSight/NeverD/actions/runs/46256460197/job/141334679890) ·
[Windows build](https://github.com/NeverSight/NeverD/actions/runs/46256460197/job/141334679850) ·
[Retained inputs](../scripts/fixtures/mips_relink/r22-originals.sha256).

The r23-to-r24 upgrade runs the same 48 floating-point configurations and 26
typed C++ configurations with both unwinders. The original 100 executables
and 96 objects match the retained r23 hashes from Linux, macOS and Windows.
The 352 program executions include 252 updates or outer-catch controls that
match the corresponding direct r24 links byte for byte. An additional 52
inplace requests would also change loaded exception data outside the updated
function. Each rejection preserves the preceding output and its permissions.
Four Linux 6.12.40 Malta boots executed 102 of the same ELF files in
204 processes, with 4 and 64 KiB pages in both byte orders. The cases
cover all three ABIs, o32 floating-point register modes, and both C++ unwinders.
Another eight Release 2 boots cover Linux 4.19.249 at 4, 16 and 64 KiB and
Linux 6.1.128 at 64 KiB. Two I6400 boots run the Release 6 programs on
Linux 6.1.128 with 64 KiB pages. Four 32-bit Linux boots cover o32
microMIPS Release 2 and Release 6 at 4 KiB in both byte orders. Two
74Kf boots cover the 16 o32 MIPS16 typed-exception programs. Four
supplemental microMIPS64 boots cover the remaining 106 programs on the
Release 2 and Release 6 CPU models described below. Across these 24
QEMU Malta boots all 352 distinct ELF files ran, with 862 expected
process exits. Each boot read the page size from the guest auxiliary vector.
[Retained r23 inputs](../scripts/fixtures/mips_relink/r23-originals.sha256)
and [per-file hashes and kernel results](evidence/mips-elf-relink-r23-to-r24-linux.json).

The r24-to-candidate C++ suite reproduces 52 original executables from
26 configurations with the GNU and fork unwinders. It runs the originals,
first updates and consecutive updates on both byte orders. All 520 process
exits matched their expected values in 14 Linux 6.1.128 boots.
[Published r24 build](https://github.com/NeverSight/NeverD/actions/runs/46610261494)
and [original ELF hashes](../scripts/fixtures/mips_relink/r24-originals.sha256).

The scalar arithmetic suite also reproduces the two first updates published
by r23 and checks their file hashes. For each ABI and byte order, r24 updates
each file in place and in a different section. All four second updates match
independent r24 links and return 49. Their r23 inputs return 37. Reusing the
objects from before the first update fails to reproduce the input and
preserves the preceding output and its permissions.
To run this qualification, use `upgrade --second-updates` with the two fork
tool directories and then `execute` on its output.
[Published r23 inputs](https://github.com/NeverSight/NeverD/actions/runs/46426526669)
and [retained file hashes](../scripts/fixtures/mips_relink/r23-first-updates.sha256).

The 42 executables from the Windows r24 job also ran on 14 emulated Linux
boots. Malta covered both byte orders on Linux 4.19.249, 6.1.128 and 6.12.40.
Octeon covered big-endian Linux 6.1.128 with 8 and 32 KiB pages. Across
those boots all 294 processes returned the expected status. Linux user-mode
emulation ran every executable at 4, 8, 16, 32 and 64 KiB, with a separate
program checking `AT_PAGESZ` for each ABI, byte order and page size.

Compared with the corresponding r23 programs, all 42 stages executed the
same number of guest instructions in the process and in `calc`. Each file
ran three times per release. The record includes whole-file hashes, function
placements and the serial-log digest for each boot.
[Retained-update execution and instruction counts](evidence/mips-elf-relink-r23-second-linux.json).

On the big-endian Octeon EBB7304 model, Linux 6.1.128 ran the same 51
classic programs with both 8 and 32 KiB pages. With
`CONFIG_MIPS_O32_FP64_SUPPORT=y`, all 51 reached their expected exits
on each kernel. With that option disabled, the six o32 FP64 programs
returned 185 on each kernel at the ordered or unordered floating-point
comparison. These six are the original and both updates with either
32-bit or 64-bit general-purpose registers. The other 45 passed on each
kernel. The four boots used the same initramfs and firmware.

The cross-object arithmetic programs exercise their own stack, function pointer, ELF
global pointer, 64-bit data and arguments beyond the register argument area.
The replacement and its classic helper each read the initialized 64-bit
value through their own ISA's data or TLS relocations. The guest checks
both full 64-bit results and the helper's two visible side effects. It
exits with 41 before the replacement and 73 afterward. The Linux runner
checks both objects' relocations, the FP ABI, the linked callback, and
initialized `PT_TLS` storage for both TLS models. In the n64 hard- and
soft-float PIC cases it also checks all three operations of the packed GP
relocations in the caller and callee. Classic and microMIPS each use their
own `GPREL16`, `SUB` and `HI16` or `LO16` relocations.

| Workload | ISA and ABI |
| --- | --- |
| PIC hard and soft float, static GP-relative small data, local-exec and initial-exec TLS | Classic and microMIPS R2/R6 on all three ABIs, MIPS16 R2 on o32 |
| Scalar FP addition, comparison and double selection with hard-float arguments | Classic and microMIPS R2/R6 on all three ABIs |
| Independent TLS blocks with initialized and zero-filled storage, local-exec and initial-exec | Classic and microMIPS R2/R6 on all three ABIs, MIPS16 R2 on o32 |
| Extended branches to functions in another object | MIPS16 R2 on o32 |
| Packed-byte DSP arithmetic | Classic R2 on all three ABIs |
| MSA vector arithmetic | Classic R5 on all three ABIs |
| ELF preinitialization, constructor and destructor arrays | Classic R2 on all three ABIs in both byte orders |

The array fixture records the order of six calls. It runs preinitializers
and constructors forwards and destructors backwards. The replacement is
the middle constructor. Both placements must match direct links, retain
the ABI-width function pointers in all three arrays and exit with the
updated value. The n64 layout puts the functions above 4 GiB.

The 52 two-block TLS configurations use a four-byte initialized word and a
259-byte zero-filled array aligned to 256 bytes. The current layouts also
align the start of the NOBITS output section to 256 bytes. Each program switches
thread pointers in the order A, B, A, B. The second call on each block
checks its own prior writes to the word and both ends of the array. The
runner verifies the TLS symbol offsets and the 4-byte file size, 515-byte
memory size and 256-byte alignment of `PT_TLS`.

The MIPS16 branch programs take both arms of a conditional and swap the
two destinations in the replacement. The targets are more than 2 KiB ahead
in the original layout and behind the new `section` placement. The current r22
qualification produces 2,120 executable files across 652 configurations,
including 1,468 updates. The upgrade check uses r13, r14 and r15 to build one original
per ABI and byte order. Twelve more r14 originals use `ld.lld -r` to combine
the startup, the function and two helpers. Both helpers define the same
COMDAT function and different weak implementations of `group_choice`.
The first helper in link order must supply the result. Six programs call
a PIC function from the static startup. The runner checks that the linked
function retains `STO_MIPS_PIC` and uses the classic instruction set.
The current linker combines the updated function with the original startup
and helpers. The runner checks the ABI, the surviving COMDAT group, both
weak symbols and the three `R_MIPS_26` relocations on startup calls in both
intermediate objects. Reversing the original helpers selects a different
weak definition. Both modes reject that executable when given the original
input order and preserve the previous output. Across the five input sets
the runner compares all 60 replacements byte for byte with independent
links, runs the 30 originals and all 60 replacements, and checks the
function placement in every ELF. Twelve more programs keep the original
r15 C caller and its aggregate and variadic call sites. The current Clang
compiles the replacement callee. Both placements must match direct links
and run with the original caller on classic and microMIPS for each ABI and
byte order. Another 14 programs keep the r16 caller and startup objects
and use the current Clang to assemble a replacement callee from saved
assembly. These cover both byte orders on classic and microMIPS o32, n32
and n64, plus MIPS16 o32. The runner executes the 14 originals and 28
updates and compares each update with an independent link.

For the MIPS16 r16 input, saved assembly shortens the final callee by 70
bytes. Its unmodified object works in `section` mode. The original layout
ends the executable segment after that callee, so an in-place link must
retain its input section extent. The test reads the original `.text.calc`
size with fork `llvm-readobj` and uses fork `ld.lld -r` to fill the
replacement section to that size with MIPS16 NOPs. The function symbol
keeps its shorter size. The original object and final link layout are
reused, including the original linker's alignment bytes after the function.

The r17, r18 and r19 PIC upgrades keep each release's original direct C caller
and startup objects and assemble the replacement from compiler-generated
text. Each covers 26 ABI, ISA and byte-order combinations across R2 and R6.
For compressed
in-place replacements, the assembler reserves the original input section
extent after the new function's size directive. This preserves the PIC
symbol flags and the linker's alignment bytes outside the original function.
The section placement uses the replacement at its natural size.

The relocation-boundary fixtures read bytes at both signed GP-relative
endpoints and return a full-width address on either side of a low-half carry.
The n64 case carries through the higher and highest fields. Both update modes
must match a separate direct link. A replacement that addresses one byte
beyond either GP endpoint must fail and preserve the previous output.
These checks cover classic and microMIPS R2/R6 on all three ABIs and MIPS16
R2 on o32, in both byte orders.

The zero-compare branch fixtures call the same function with zero and one.
They check both directions of two branches with observable additions
following each branch. The R2 additions in the delay slots execute on the
taken paths. The R6 compact branches skip those additions on the taken
paths. All 24 classic and microMIPS configurations run both updates.

Six classic R2 programs use the Linux process entry stack supplied by QEMU.
They read `argc`, `argv` and `envp` and verify `AT_ENTRY`, the page size
and the program headers in the auxiliary vector. The guest checks the
executable mappings for both `_start` and the rebuilt function. Each
original, section and inplace ELF runs with four argument/environment
combinations and three invalid-input controls. The n32 program reads
32-bit pointers and ELF32 headers, and the n64 program runs above 4 GiB.

The current-fork matrix retains 878 relocatable objects for comparison.
The entry-stack variations add 108 invocations to the 2,120 executable
checks. The retained-release and C++ suites run separately.

The Linux kernel qualification runs 14 classic R2 workloads per ABI and
byte order. It covers both placements, all four second-update orders,
callback tables, initialization arrays, TLS and process entry arguments.
On QEMU Malta with a 64-bit Linux 4.19.249 kernel and o32/n32 compatibility,
the same 282 ELF files passed 390 process checks at each of the 4, 16 and
64 KiB page sizes. Linux maps complete pages for each load segment. The v25
callback layouts start the writable pointer table on a separate load page.
The array and TLS layouts start ordinary writable data on a separate page
after the RELRO load. The runner checks file offset congruence and load
page boundaries at 64 KiB. Earlier product manifests retain their original
layout checks.

Linux 6.1.128 guests also ran MIPS16e, microMIPS32, classic Release 6,
DSP and MSA programs from the same r22 build. The P5600 ran o32 MSA with
NaN2008. A little-endian Loongson guest ran n32 and n64 MSA. An I6400
guest with Linux R2 compatibility and relaxed NaN admission ran the same
R5 MSA programs in both byte orders. Across 54 boots, the distribution
QEMU CPUs completed 3,192 process checks on 1,514 ELF files from 466
configurations.

The other 186 configurations need microMIPS with 64-bit general-purpose
registers. Two supplemental QEMU CPU models use the scalar decoder and
floating-point register transfers from the pinned NeverSight Unicorn fork.
Across 12 boots of the same Linux 6.1.128 kernels at 64 KiB, every one of
their 606 original and updated programs returned its expected exit code.
Together the guests ran all 2,120 named ELF files in the 652-configuration
matrix. The records give the kernel and emulator identities, per-boot serial
digests, and the file SHA-256 and exit code for each supplemental run.
[Linux execution record](evidence/mips-elf-relink-linux-2026-11-29.json) ·
[microMIPS64 process results](evidence/mips-elf-relink-micromips64-2026-11-29.json).

Two big-endian Linux 6.1.128 Octeon kernels reported 8,192 and 32,768
bytes in `AT_PAGESZ`. At each page size, 42 classic R2 configurations
covering o32, n32 and n64 passed 195 process checks on 141 ELF files.
These include all four successive update orders, callbacks, TLS and the
entry-stack argument and environment controls.

The two kernels also ran 162 page-layout and hard/soft-float controls.
All 90 cases admitted by the selected page contract returned the expected
status. Among the 72 cases the contract refused, 54 returned the expected
status on this kernel and 18 terminated with `SIGSEGV`. For each ABI, a
64 KiB-compatible original ran normally and a 4 KiB-only section update
failed on both kernels. Selecting the guest page size rejected that
update and preserved the destination. The inplace update retained the
original layout and ran. The same board's U-Boot rejected both
little-endian kernel ELF files before Linux started. QMP reported a big-endian
CPU on this board at reset, including with `OcteonCN73XX,big-endian=off`.
Full-system results
at 8 and 32 KiB cover the big-endian guest. The static C++ suite below
also exercises those page sizes under little-endian QEMU user mode.
[Octeon process results](evidence/mips-elf-relink-octeon-2026-11-29.json).

To reproduce the Octeon runs, use the EBB7304 board and U-Boot revisions
in the record. Configure big-endian, 64-bit Linux with
`CONFIG_CAVIUM_OCTEON_SOC`, `CONFIG_MIPS32_O32` and `CONFIG_MIPS32_N32`.
Build once with `CONFIG_PAGE_SIZE_8KB` and once with `CONFIG_PAGE_SIZE_32KB`.
This firmware supplies a zero UART clock in its device tree. Before
`bootoctlinux`, set `clock-frequency` on `/soc@0/serial@1180000000800`
to the clock reported by U-Boot's `bdinfo` (1 GHz in these runs).
Run the classic R2 smoke script for all three ABIs on each guest.
[EBB7304 board and firmware boot test](https://github.com/patchew-project/qemu/blob/c5144642b37fc7f6e2fd42b018b3fca06360e1b7/tests/functional/mips64/test_octeon3.py).

To reproduce the supplemental CPUs, unpack the Ubuntu QEMU source package
and check out the Unicorn revision identified in the execution record.
Run the command below with those source directories. Copy the two generated
files into a disposable copy of the QEMU tree at the printed relative paths
and build it with the recorded configure options. Select
`microMIPS64R2-linux-test` or `microMIPS64R6-linux-test` on the Malta board.

```sh
python3 scripts/fixtures/mips_relink/linux_micro64_model.py QEMU_SOURCE UNICORN_SOURCE model-files
```

To repeat the classic R2 smoke checks, copy the products from `qualify` to a
filesystem that allows execution on the MIPS Linux guest. Give the ELF
files execute permission and run the guest script with the ABI and byte
order, for example `sh linux-smoke.sh /mnt/products n32 be`. Each run
checks 65 process exits.
[Guest smoke script](../scripts/fixtures/mips_relink/linux-smoke.sh).

When the original build uses a static library in a partial link, keep the
result of that `ld.lld -r` step as the manifest object. Rebuild it from the
same inputs and archive order for the replacement. The CI partial links use
fork `llvm-ar` to archive two definitions of `calc` and an unused member
with an unresolved reference. Each partial object must match a direct link
of the selected members byte for byte before the final executable runs.

For MIPS16 o32 hard float, the ordinary function pointer selects the
compiler's classic entry adapter and the symbol table retains the MIPS16
body. A MIPS16 function reading TLS calls the fork's classic o32
thread-pointer helper and accesses its variable in MIPS16 mode. Pre-R6
microMIPS small-data programs use `+long-calls` to call
the external classic function across ISA modes.

To build the tools from NeverD's pinned fork checkout, run

```sh
git submodule update --init third_party/llvm-project
cmake -S third_party/llvm-project/llvm -B build-mips-tools -G Ninja \
  -DCMAKE_BUILD_TYPE=Release '-DLLVM_ENABLE_PROJECTS=clang;lld' \
  -DLLVM_TARGETS_TO_BUILD=Mips -DLLVM_ENABLE_RTTI=ON
cmake --build build-mips-tools --target clang llc llvm-mc llvm-ar lld
```

Use `build-mips-tools/bin/ld.lld` as the linker and pass
`--clang build-mips-tools/bin/clang` to include the C calling-convention cases.
Run `python3 scripts/check_mips_elf_relink.py qualify --help` for all tool
paths, then `python3 scripts/check_mips_elf_relink.py execute --root products`
on Linux with QEMU user-mode and pyelftools. The n32 and n64 microMIPS
cases and the pre-R6 o32 microMIPS cases using the FPU run on the pinned
NeverSight Unicorn fork. Its runner configures the floating-point register
width from the ELF ABI record and implements the single-thread
`set_thread_area` call for the TLS fixture. Set `LIBUNICORN_PATH` to its
MIPS-enabled shared-library build and `PYTHONPATH` to
`third_party/unicorn/bindings/python`. The runner applies the ELF load
segments' memory permissions, starts at the entry point, and checks the ABI
exit syscall and its result. The manual **MIPS ELF relink**
workflow builds the programs on Linux, macOS and Windows and runs all three
sets on Linux.

The workflow also builds the fork's freestanding libunwind with the target
libc headers for each ABI. A guest probe walks through the updated function
and its caller and checks their instruction ranges and stack pointers.
The cases cover classic MIPS and microMIPS for all six ABI and byte-order
combinations, and MIPS16 for both o32 byte orders. A same-frame replacement
runs in both modes. A larger frame with the same code extent runs in
`section` mode. Its loaded unwind record changes outside the function, so
`inplace` rejects the update and preserves the prior output. Removing just
the function's unwind record causes the guest to report the missing frame.
With `--with-cleanups`, the workflow adds 12 Release 6 frame walks across
classic MIPS and microMIPS, using the target's NaN2008 libc headers. All
26 profiles also run the fork's unwinder and C exception personality. An
uncaught search leaves both cleanup values untouched. A forced unwind then records them in order from the callee and then
from the replacement. The original returns 41 and both replacements return 73.
Compiling the replacement without a cleanup table leaves its unwind frame
present and returns 184. The test checks the loaded exception table and the
frame's reference to it before running each file.

With `--with-cxx all-abis`, the suite runs a statically linked glibc C++
program on o32, n32 and n64, in both byte orders, on MIPS Release 2 and
Release 6. The Release 2 o32 caller enters a MIPS16 function. The other ten
configurations use classic instructions. The shorter `--with-cxx` invocation
selects the original MIPS16 o32 little-endian case.

The workflow uses `--with-cxx all-encodings` to run 26 configurations. It adds
classic o32 R2 in both byte orders and microMIPS on all twelve ABI, byte-order
and release combinations. The compiler builds the classic runtime once per
sysroot. Each driver calls a function declared in the selected instruction
mode and checks its callable address and physical unwind PC.

The distribution's Linux QEMU runs the classic guests, MIPS16 and microMIPS
o32 R6. The pinned NeverSight Unicorn CPU models also execute all classic and
microMIPS guests from the ELF entry. Their single-threaded test process supplies
the Linux initial stack, TLS, heap, resource limit, random bytes and read-only
relocation pages used by static glibc. An unexpected syscall or processor
exception fails the test. The overlapping cases check both execution paths
against the same linked file and exit status.

Each guest checks the frame address and one destructor invocation. The current
toolchain also repeats the call through a handler in the same instruction mode
as the updated function. The handler catches the integer by reference and
rethrows it. The guest checks that each of the two destructors runs exactly
once and both calls return the same result. On n64 the current fixture places
the entry point, updated function and exception tables above 4 GiB in both
byte orders. The Unicorn process also uses a 64-bit stack address.

The current C++ fixture also throws a derived object and rethrows it across
the updated function. Its handler catches the second nonempty base by
reference. The guest checks the exact subobject address, a four-byte offset
on o32 and n32 or an eight-byte offset on n64, and one destruction of the
exception object. A position-independent microMIPS n32 call passes its
RTTI address from a 32-bit GOT entry in a 64-bit argument register.

Catching the helper's `int` returns 41 in the original ELF and 73 after
either update.
Changing the inner catch type to `long` sends the exception to the outer
handler, which returns 181 after the section update. The same change affects
loaded exception data outside the function. The inplace update rejects it
and preserves the previous output. Each configuration runs with the GNU
libsupc++ personality and both the fork's libunwind and GNU libgcc. Both
layouts keep glibc's local entry symbol at its original address. The C++
fixture requests a 64 KiB Linux page layout for both modes, including when
the original executable was produced by an earlier fork release.

The r23 upgrade exercises consecutive C++ updates with both unwinders
across 26 configurations covering classic MIPS, MIPS16 and microMIPS.
After either first placement, restoring the original function in its current
or alternate slot returns 41. Moving the function and changing its catch
type returns 181. All 312 successful second updates matched independent
r24 links. The 104 inplace requests that would change a loaded exception
table preserved the previous file and its permissions.

NeverD Release builds using the r23 and r24 SDKs each ran 208 original and
first-stage cases and all 312 second updates. The 364 distinct ELF files
matched byte for byte between builds. For the six classic Release 2 ABI and
byte-order combinations, each build produced 324 checked process exits in
six Malta boots on Linux 4.19.249 and 6.12.40 with 4, 16 or 64 KiB pages.
The 324 pairs of r23 and r24 executions had identical function and
whole-process instruction counts.

For the other 20 configurations, each build ran 160 original or first-stage
programs and 240 second updates in 12 Linux 6.1.128 boots. Eight boots per
build used the MIPS16, microMIPS32 or classic Release 6 CPU models. The
four microMIPS64 boots used the supplemental CPU models for n32 and n64 in
both byte orders.

With r24 as both the original and replacement toolchain, the ordinary
`build` and `execute` commands exercise the same 26 configurations using
`--with-cxx all-encodings --second-updates`. The 208 original and first-stage
ELFs matched an independent Linux CI build byte for byte. All 312 second
updates matched direct r24 links. All 520 stages returned their expected
values in 14 Linux 6.1.128 boots, including four on the supplemental
microMIPS64 models. The 104 rejected inplace updates preserved the prior
file and its permissions.

Running the same commands with r23 as the original and replacement toolchain
gave 520 ELF pairs with identical loadable bytes, segment layouts and entry
addresses. On the same 14 kernel and CPU configurations, both releases returned
the expected values in all 1,040 process executions. For the 312 second
updates, two matched runs per release produced 624 pairs with equal whole-program
and target-function instruction counts. QEMU user mode covered 16 configurations
and the NeverSight Unicorn runtime covered ten. The host cost of running the
relink command is measured separately.
[File hashes, function placements and kernel results](evidence/mips-elf-relink-r24-typed-second-linux.json).

All 26 C++ configurations also ran under full Linux kernels with both
unwinders. We tested an r23 build and a build that retains the r22 original
ELF and link inputs for the r23 replacement. Across the two builds, the
original, inplace, section and changed-catch section variants produced
416 distinct ELF files. Each returned the expected value after Linux
loaded it. Distribution QEMU CPUs covered 18 configurations. The
supplemental microMIPS64 CPUs covered the eight n32 and n64 microMIPS
configurations on Linux 6.1.128.

The classic R2 page-size runs added 336 process exits on Linux 4.19.249,
6.1.128 and 6.12.40. Malta guests covered 4, 16 and 64 KiB in both byte
orders. The big-endian EBB7304 guests covered 8 and 32 KiB. The two
kernel matrices together recorded 752 successful process exits in 28 boots.
For little-endian o32, n32 and n64, QEMU user mode ran the original,
inplace, section and changed-catch ELFs with both unwinders at 8 and
32 KiB. Entry probes read the requested `AT_PAGESZ` values. All 48
process exits matched the results for the same files on the 4 and
16 KiB Malta kernels.
[Kernel, ELF and process results](evidence/mips-elf-relink-glibc-2026-11-30.json).

The r19-to-r20 C++ upgrade also runs all 26 configurations. In the 12 classic
configurations, the r19 caller, runtime and original ELF can be retained for
both modes. The r20 replacement is compiled with `-fno-ident`. In the test
layout an additional compiler string in `.comment` otherwise moves the section
table and changes its offset in the loaded ELF header.

In MIPS16 and microMIPS, r20 also changes the loaded exception tables. An
r19 image with the GNU unwinder can take the r20 replacement in `section`
mode. With the r19 fork unwinder the exception terminates the program.
For both update modes, keep the r19 caller object and rebuild the callee and
its exception tables with r20. When using fork libunwind, rebuild it with r20
as well. The resulting baseline and both updates pass the same catch and
destructor checks in all 14 compressed configurations.

The r20-to-r21 upgrade retains the full r20 C++ executable, caller, runtime
and exception tables in all 26 configurations. For this release pair, pass
`--keep-compressed-inputs` to `upgrade-cxx`. Pass the r20 compiler's
`clang --version` output to `execute-cxx-upgrade --original-clang-version`
to verify its producer record in each original ELF before running the guest.
The C upgrade also exercises position-independent replacements with saved
registers in both layouts.

Use `scripts/check_mips_relink_unwind.py build --help` for the fork and
sysroot paths and its `execute` command to replay the generated files.
Use `upgrade-cxx` and `execute-cxx-upgrade` for the cross-release checks.
For original r21 fixtures pass `--original-fixture rethrow` to reproduce
the nested handler and the high n64 link address. The workflow checks the
original producer and runs each updated program with both unwinders. The earlier scalar fixture
remains the default for r19 and r20 inputs.

## Implementation boundaries

- ELF identification and loading share class, ISA, ABI and encoding checks.
  Sectionless dynamic tables, MIPS global GOT suffixes and standard PLT veneers
  retain symbol identities. Data pointers and DWARF frame records use target
  byte order. In linked n64 code, retained RELA records can combine
  `R_MIPS_GPREL16`, `R_MIPS_SUB` and `R_MIPS_HI16` or `R_MIPS_LO16`.
  Each instruction field must match the linked GP minus the callable symbol
  and its addend. Source conversion preserves both the GOT and function
  identities. The loader reads runtime relocation tables from
  `PT_DYNAMIC`, including when a section table is present. A primary GOT cell
  for an undefined, default-visible global or weak `STT_OBJECT` binds the
  external object's address. A missing weak definition can resolve to zero.
  A symbolic `R_MIPS_REL32` initializer adds that binding to the signed
  pointer-width field in the ELF, including an unaligned field. n64 encodes
  this operation as `R_MIPS_REL32` followed by `R_MIPS_64`. The same
  relocation initializes secondary GOT entries when a program needs multiple
  GOTs. A shared library can also define the symbol named by the relocation.
  For a default-visible global or weak definition, the primary GOT holds the
  library's fallback address. The executable can supply its own definition
  of either the object or the function. The loader preserves this lookup
  when reading a pointer initializer. Hidden and protected definitions in
  the library keep their local targets.
  For an imported function, a zero-addend strong binding identifies
  the initial routine. Stores to a function-pointer variable can change its
  subsequent call target. Whole-file relinking supports these pointers in
  both layouts. The multi-GOT executable tests used 17,408 imported data
  objects on o32 and n32 and 9,216 on n64. Each program also called a
  function in the provider through a secondary GOT entry. Both provider
  versions returned the expected sums in both byte orders. TLS symbols in
  the primary GOT and unsupported symbolic or packed operations fail explicitly.
  Admitted scalar COPY objects
  remain external
  dependencies in generated C; their file bytes are not runtime initializers.
  Known libc objects retain their external header declarations. HighC rejects
  partial/overlapping access or indexed byte backings for other COPY objects
  until those backings have an external-object contract.
- For fixed-address non-PIC executables, a global register-info record in
  `.reginfo` or `.MIPS.options` supplies the ordinary function-entry `$gp`.
  The corresponding program headers also work in sectionless files. n32 sign
  extends the ELF32 value into its 64-bit GPR. GP-relative accesses in the
  upper half of the n32 address space retain their ELF32 storage identity
  when generated code is relinked. Each later register write takes effect
  normally.
- In a fixed-address ELF, the address used by a load or store can be a
  constant plus a bounded index or a choice between two constants. Each
  possible access must fit its data section without crossing a known
  object boundary. Only the memory operand uses the relocated storage.
  A separate integer use keeps the original value. An n32 address in a
  wide register must have the sign extension of the ELF32 address.
- In linked MIPS o32, n32 and n64 PIC and CPIC code, the ordinary entry can
  establish GP from its incoming `$t9` and a linker displacement. A
  microMIPS function receives its tagged entry address in `$t9`. The
  linker includes that low bit when computing the displacement. Source
  conversion follows saved copies of `$t9` across direct branches and loops.
  A branch-likely passes the pre-slot value on its skipped edge and the
  updated value on its taken edge. The classic `b` alias and
  `beql $zero,$zero` always execute their slot and have one successor.
  Every incoming path, including loop backedges, must establish the same
  value. After an ordinary call, a saved entry value survives in a
  register the ABI preserves. The call's executed delay slot participates in
  that proof. An independent entry ends it. The completed write must match
  the image-wide register-info GP. This covers assembler `.cpsetup` and
  Clang's calculation in a temporary GPR. The caller's incoming GP and later
  register writes keep their own values. A GP used as data is relative to the
  linked GOT even when its value lies outside the mapped image. A full-width
  GOT import load retains its symbol through n32's sign extension. A static
  GNU GOT with a single GP and no TLS can supply the initial address of a
  writable callback object. The call reads the object's current pointer.
  On o32, n32 and n64, a retained R_MIPS_32 or R_MIPS_64 relocation
  can identify a read-only word that holds the address of a callback
  object. The word must name the defined object exactly and have a single
  relocation. An initializer that identifies a local function then
  supplies argument evidence for calls through the object or its fields.
  The call still uses the pointer loaded at run time. On n32 the address
  calculation applies the field displacement to the sign-extended word.
  A writable local word in the primary dynamic GOT can initially point
  to a relocated callback variable or a table of callbacks. A constant
  nonzero displacement needs one ELF object covering the whole field.
  The call passes at least the initial local routine's integer arguments.
  Extra arguments prepared for a replacement routine survive.
  Both loads remain in the program. A complete C unit can define local
  GOT words beside the dynamic resolver when all accesses stay within
  the separately identified objects. A table of adjacent callback words
  retains shared storage when each word relocates to a known definition
  or is a zero word without a relocation, import or runtime owner.
  A later store can install a callback into an initially empty field.
  Without a binding or a prototype, an indirect call through a mutable
  pointer can lose a forwarded incoming integer argument in High or LLVM
  source. Retaining the DWARF caller and function-pointer types preserves
  that argument in the tested n32 Release 2, 3, 5 and 6 programs.
  A local GOT cell in a static or dynamically linked image can also hold
  a rounded 64 KiB page address outside the mapped image. After the two
  reserved words a dynamic GOT's local range ends at `DT_MIPS_LOCAL_GOTNO`.
  If the signed 16-bit displacement window overlaps only the GOT's own
  writable load segment, the leading data section can supply the storage
  for the page. Source conversion checks the full width of each access
  in the block, including masked array indices. Both C views initialize
  the writable GOT word relative to the section and keep subsequent loads
  live. Direct references to objects inside the section share its bytes.
  A partial load, a competing mapping or an unproved use of the page
  still prevents conversion.
  Scoped GP records cannot supply the image-wide GP proof.
- On n32, a load or store through a sign-extended ELF32 symbol uses that
  symbol's 32-bit address when the program is relinked. Other uses of the
  register retain all 64 bits. Tests move a PIC executable between the
  lower and upper halves of the address space, switch a writable callback
  from microMIPS to classic code, call it, and restore the original target.
  They cover both byte orders and Releases 2, 3, 5 and 6 with DWARF types.
  [Input hashes and execution results](evidence/mips-n32-high-got.json).
- When the incoming return address is saved only on the stack, its slot must
  stay private across calls. An untyped result passed to another opaque call
  can carry a frame address. Replacing that argument before the call, including
  in its executed delay slot, removes the earlier value from the proof.
  On o32, n32 and n64, a final store of the result in `v0` or its low
  bytes to an independently proved external destination cannot expose the
  frame to an earlier call. The remainder of that block must return without
  another call, store or external read. The saved link still needs an exact
  reload from private storage.
  A store before another call can also qualify when the value comes from a
  known direct leaf in the same linked ELF image. Its original, unpatched
  body must complete conversion independently. In a single block without
  memory access it must define all of `v0` from literals and integer argument
  registers, including the effects of the return delay slot. The proof
  follows both operands of integer comparisons and shifts. A conditional
  move needs the origins of its condition and both candidate values, even
  if its result is later truncated for a store. The caller must
  prove every possible argument free of frame pointers. A single-function
  selection may inspect the omitted leaf's original instructions using the
  same checks. It requires a complete lift at a known local entry and leaves
  the selected function list unchanged. This establishes
  only the stored value's origin. A callee's write boundary remains a
  separate check, and a retried caller supplies no facts to other callers.
  `LowToMedConverter::tryConvert` returns a diagnostic when this proof
  fails. The pipeline can retry after collecting direct callee facts
  without publishing a partial body. Direct `convert` calls still raise
  `LowToMedConversionError` on the same failure.
  On 32-bit o32, n32 and n64, a leaf may spill an argument in its own
  frame and reload it into `v0`. All memory accesses must stay within
  the active frame, and every return must restore the stack pointer.
  Each byte read from a spill needs a reaching store on every path.
  A narrower reload can select bytes of a naturally aligned integer
  spill. The entire containing store must reach the load on all paths
  with no partial overwrite. Its byte offset follows the target byte
  order. The same origin checks apply to the stored values and to
  branch conditions. A private slot alone does not establish what it contains.
  On n32 and n64, a direct call with an unknown stack argument count can
  still leave the caller's saved frame pointer private. The original leaf
  must have closed control flow. All loads and stores must fit between its
  current stack pointer and its entry stack pointer, excluding the entry
  address. Across branches each block needs a single reaching stack pointer
  definition, and every return must restore the entry value, including any
  adjustment in the delay slot. A leaf that reserves space without touching
  it must meet the same bounds. Computing its stack offsets does not count
  as a memory read or establish the origin of a returned value.
  On n32/n64 a full-GPR comparison can prove that an opaque result equals
  a literal or an independently known non-frame word. Separate comparisons
  can establish the same fact when the low and high 32-bit patterns both
  match the corresponding halves of that word on the path to the call.
  Either comparison may come first. A zero test can also establish equality
  from a full-width XOR or modular subtraction computed in an earlier block.
  If the bitwise OR of two differences is zero, each difference is zero.
  The proof uses the operands sampled when each difference was computed.
  A register copy or stack reload preserves the test for the bits it carries.
  At a merge or loop header, the selected difference must imply equality on
  every incoming edge. One path can use a full-width XOR or subtraction while
  another uses the OR of the low- and high-half XORs. Their zero tests establish
  the same equality when both pairs refer to the corresponding sampled bits.
  This also holds at a loop header reached by an entry XOR, a subtraction
  backedge and a folded-XOR backedge. On each backedge, the difference after
  the jump delay slot must still prove equality of both operand halves at zero.
  Replacing the difference on a single edge can invalidate the guard.
  When two paths share a latch, a branch-likely executes its delay slot
  only on the taken backedge. The untaken edge carries the pre-slot counter
  and difference to the exit test, including across a jump over the other arm.
  A value changed only on the backedge can qualify again if every path
  recomputes the full comparison before reaching the call.
  A single word can hold the OR of two 32-bit differences. A word
  spill of a 64-bit XOR can leave its high half unchecked.
  Full-width moves carry the established fact across basic blocks.
  At a join, every incoming path must qualify
  the actual argument. A comparison after the join can also qualify two
  registers that carry the same selected return word on every incoming edge.
  A subsequent opaque call needs a fresh comparison.
  It can check either the new result or an earlier result kept in an
  ABI-preserved register. A low-word comparison leaves the upper n32 bits
  unknown, and a call can invalidate a copy in a volatile register. Other
  arguments that reach the same call still need their own non-frame evidence.
  Loop backedges carry equality only when it holds on entry and after every
  iteration. Repeated executions of one call can return different words.
  Aligned doubleword copies through several allocated stack slots keep the
  sampled value. On both byte orders, two 32-bit stores can reconstruct a
  doubleword in memory. Two word loads can reconstruct it in a GPR when each
  half occupies its original bit positions. A signed high word is usable
  after shifting it left by 32. A signed low word must first have its upper
  bits cleared. A guard can precede or follow this reconstruction. Checking
  the low half again after a whole-word match preserves the proof when the
  original pieces are reassembled.
  Swapped, duplicated or mixed halves cannot establish equality with the
  original result. A fresh full-width guard can qualify the actual assembled
  value, including one changed by a narrow write. A store through an
  unresolved frame alias invalidates the sampled identities in memory.
  Before an open call, every exposed stack cell containing opaque bits must
  itself be checked or have those bits overwritten. Byte and halfword stores
  can collectively cover a slot. Every path to the call must overwrite each
  outstanding byte, including fragments kept in separate cells.
  The call invalidates those slot identities. An earlier sample in a preserved
  register can be checked again. A call with a known argument extent can
  preserve a spill outside its outgoing area when the frame stays private.
- Classic disassembly consumes four bytes. A delayed transfer and its slot
  form an eight-byte semantic execution unit. The branch reads its condition
  and indirect target before the slot, writes its link before the slot, and
  transfers after it. Branch-likely instructions annul the slot on the false
  path. The IR retains separate head/slot addresses and byte ownership; entry
  directly into a slot decodes that instruction independently.
- Integer arithmetic, shifts/rotates, comparisons, conditional moves, HI/LO
  multiplication and aligned integer loads/stores have explicit lifter rules.
  MIPS64 word results are sign extended where the ISA requires it. Writes to
  `$zero` discard the result without discarding required memory effects.
- SPECIAL3 `EXT`/`INS`, `DEXT`/`DEXTM`/`DEXTU`, `DINS`/`DINSM`/`DINSU`, and
  `SEB`/`SEH`/`WSBH`/`DSBH`/`DSHD` use the encoding descriptors in
  `MIPSBitfield.def`. Reserved fields and invalid bounds are refused before
  emitting effects. Word forms sign extend their result, including a full-width
  `EXT`; a 32-bit field extracted by `DEXT` remains zero extended.
- MIPS64 Release 2 word-input restrictions are explicit checks for word
  addition/subtraction, multiplication, count-leading operations, right
  shifts/rotates and the word SPECIAL3 forms. Variable shift counts and
  `SLL`/`SLLV` have no such restriction. A failed check refuses an architecturally
  UNPREDICTABLE input before observable writes, including a `$zero` destination;
  this strict analysis policy does not claim a guest architectural exception.
- `LWL`/`LWR` and MIPS64 `LDL`/`LDR` retain the exact byte span of each
  instruction, including a discarded destination. They do not combine a pair
  into a wider speculative read. Source lowering retains guest alignment bits
  when direct image data is rebound. Indexed merge reads into rebuilt image
  storage still require an explicit address contract.
- `SWL`/`SWR` share a partial-store contract across classic, microMIPS and
  MIPS16e2 encodings. Pre-R6 classic MIPS64 and microMIPS64 also lift
  `SDL`/`SDR`. Each instruction writes its selected bytes in target byte
  order and preserves the surrounding bytes. The emulator validates the full write span
  and observed source bytes before committing. Source image stores require a
  bounded writable backing and preserve guest alignment separately from its
  relocated host address. Source helpers use explicit classic MIPS mode when
  called from compressed code.
  A partial store also ends stack-memory argument recovery. If a known callee
  requires a slot whose value can no longer be proved, source retains an
  explicit unknown-value trap instead of omitting it or inventing zero. This
  also preserves required unknown slots when the bounded setup proof cannot
  finish. Unproved padding is conservatively refused in either case; ordinary
  pair padding from a complete setup walk keeps the existing ABI path.
- SPECIAL2 `MUL` computes the low word and explicitly invalidates both HI and
  LO. Dead unpredictable results can be removed; an observed result cannot
  become an old value or zero. MIPS64 word-input restrictions are checked.
  A partial MIPS64 `LWR` separates its exact low word from its implementation
  dependent upper word. A subsequent `LWL` can discard those upper bits;
  source emission refuses an observed upper word unless it proves a result
  shared by the ISA's permitted implementations.

- o32 uses `$a0`–`$a3`, a 16-byte caller argument area and aligned register pairs
  for 64-bit integers. n32 and n64 use registers 4–11 and eight-byte argument slots.
  n32 selects ELF32 with ABI2 and a 64-bit ISA. Its pointers and C `long`
  occupy four bytes, while its general registers and saved link occupy eight.
  Big-endian integer pairs put their high word first, and narrow stack scalars
  are right justified. Single-carrier results use `$v0`; o32 64-bit results
  use `$v0/$v1` in target word order. These placement rules are tested
  separately from source-signature reconstruction. The fixed integer-call
  adapter still declines split o32 values, register-padding holes and narrow
  big-endian overflow slots; complete typed ABI reconstruction is not claimed.

  HighC preserves integer bit reads of declared floating parameters, including
  o32 floats following an integer in GPRs. Its emitted bit carrier retains
  signedness so logical right shifts receive the required unsigned view.
  Typed source calls marshal the emitted integer view before consulting the
  parameter's floating declaration. This keeps forwarded values as bits in
  ordinary calls and the shared AArch64 authenticated-call packet path.
  Classic, microMIPS and MIPS16 FR=0/1 leaves are checked in both byte orders
  against original machine code, with Clang and GCC at O0/O2. MIPS16 source
  attributes use compiler-specific spelling from `MIPSInstructionModes.def`;
  LLVM still retains both the selected mode and excluded alternative.
  Parameter placement distinguishes an o32 MIPS16 body from its classic
  entry stub: the body receives leading floating arguments in GPRs. The same
  mode enters call classification, source binding and descriptor validation;
  classic and microMIPS entry rules keep their FPR prefix. Both C routes retain
  the target's mode on declarations even when its body is omitted. A complete
  fixed MIPS16 signature supplies logical parameter types when all recovered
  GPR bytes match, including both words of an o32 double in target byte order.
  Missing inputs, stack and variadic entry adapters need separate proof.
  Classic entry stubs can inherit an exact body declaration only after their
  actual LowIR transfers and delay slot prove every parameter byte; a name
  alone never establishes that association. The original call graph shares
  the transport proof without requiring a prototype. MIPS16 floating results
  require the byte-proven dual GPR/FPR result adapters described below.
  General runtime call and return helpers remain unqualified.

LowIR execution retains the common known bits of the two permitted partial
MIPS64 `LWR` upper words. Scalar COPY, SUBBYTES, CONCAT and integer extensions
transport that uncertainty, so a later complementary load can produce a fully
known value. Public register reads refuse a view containing unknown bits;
stores, arithmetic and control also refuse any unknown bits they observe.
Narrow reads can still consume a defined low word. This does not select a CPU's
implementation-dependent behavior or give uninitialized registers a zero value.

Before inferring parameters, source recovery checks merge-load pairs in a
single block. Register arithmetic and other merge loads may appear between
the two reads. Each partial value must reach its own complementary load at the addresses
required by the target byte order. Both reads retain their fault order, and
the second consumes the first result. The first load can discard its incoming
register bits only when every use of its result proves those bits unobservable.
A typed record call observes its explicit operands, live register views and
preserved register bytes. Its opcode and occurrence must match the original
instruction. An unbound call, a PHI, an exceptional edge or a branch prevents
the proof.
The physical occurrence proof also accepts four-byte MIPS16e2 merge loads;
two-byte slots and unproved instruction modes remain excluded.
Concrete LowIR transport and source parameter inference have separate validation
boundaries; this source proof does not initialize absent machine registers.

Classic MIPS II and later compare full GPRs for the conditional traps
`TEQ`, `TNE`, `TGE`, `TGEU`, `TLT` and `TLTU`. Their ten-bit code is
independent of the register comparison. Before Release 6 the immediate
forms sign-extend the immediate even for unsigned comparisons. The timed
evaluator delivers the Trap exception through the processor's scheduling
state. Ordinary LowIR stops on a true or unknown predicate. Generated
source traps on the true edge and continues on the false edge, including
when a compiler checks the divisor between `DIV` and `MFLO`.
The ordinary decoder ends the path when the encoding alone proves the
comparison true. This includes `TEQ` of a register with itself and
`TGEIU` against zero. A conditional comparison keeps its continuation.
The scheduled evaluator retains the original comparison and exception timing.

HighIR can omit a repeated alignment check after an unconditional check
in the same SSA block. Both addresses must have the same base and the
same low bits for the required alignment. For example, an aligned word at
`p` also admits a halfword at `p + 2` but does not admit a word there.
On MIPS64 the upper bits of a word operand must match its sign. A previous
check of the same value, an explicit sign extension from a word or a scalar
constant with those bits proves that condition. Calls and opaque intrinsics
end the local proofs. An unversioned register can yield a fresh unknown
on each read and cannot carry a proof. HighIR and LLVM source emission
share the word proof. Machine lifting still emits each check.

A bitwise operation on proved words applies the same operation to bit
31 and to every bit above it. This covers AND, OR, XOR and NOR. The
result has its own address alignment. A full-width addition can carry
out of the sign bit, so its result needs an independent check.

The n32 epilogue may use `ADDIU` to restore SP. Its word check observes
the bits of SP and leaves a private register save at `0(sp)` unobserved.
An actual read of the saved bytes, even a narrower one, still counts.

At a join, the proof checks each incoming value independently. Each must be
a sign-extended scalar constant or the result of a sign extension in the
matching predecessor, possibly copied into the destination register. This
also covers a loop initialized with a word and updated by `ADDIU` on every
backedge. The first iteration cannot rely on a check in the loop body.
An incomplete edge list, an exceptional entry or an ambiguous definition
keeps the check. LowIR and MedIR retain the checks through return recovery.

On classic MIPS32 and MIPS64 before Release 6, `MADD`, `MADDU`, `MSUB`
and `MSUBU` use HI and LO without requiring DSP. Only the other
accumulator banks require that extension. The low words of HI and LO
form a 64-bit accumulator. The instruction adds or subtracts the signed
or unsigned word product modulo 2^64. MIPS64 checks that both input
GPRs hold sign-extended words, including for unsigned multiplication,
and sign-extends each half of the result independently. See the
[MIPS64 specification, MSUB and MSUBU](https://bitsavers.org/components/mips/MIPS64_Specification_199911.pdf#page=50).

Classic, microMIPS and MIPS16 word `DIV`/`DIVU` capture both operands and define
HI/LO together. Signed division truncates toward zero; remainder follows the
dividend's sign. MIN32/-1 produces the truncated word quotient and zero
remainder. A zero divisor makes both LowIR results unknown, without inventing
an arithmetic exception or adopting a particular CPU's value. On MIPS64, both
word inputs must be sign-extended words and each result is sign-extended.
Pre-Release 6 classic MIPS64 and microMIPS64 also lift `DDIV` and `DDIVU`.
They consume two full 64-bit GPRs and write the 64-bit quotient to LO and
remainder to HI. In the signed case, MIN64/-1 produces MIN64 and zero.
Division by zero leaves both results unknown. The 32-bit microMIPS
encodings of `MFHI` and `MFLO` can read either result on n32 and n64.

Both C routes use `/` and `%` for live halves of a word division when a
conditional trap on a zero divisor immediately precedes or follows it.
Only the operand word checks, low-word extractions, projections of HI and
LO and their sign extensions belong to the division. A check
of a wide register must also have the word-input proof for that same SSA
value. The trap precedes the C arithmetic. For MIN32/-1 a divisor of +1
gives the required quotient and remainder without signed overflow.

Generated source requires a nonzero divisor for every retained division that
executes. A fully dead division can disappear. An unmatched live division
keeps its own domain check even if the program checks the divisor later.
The packed implementation uses unsigned word magnitudes and wraps signs.
Neither form needs a 64-bit runtime division helper on o32.
Word division's pure value effect is shared by DCE and leaf stack-return
proofs; fresh unknown results remain ineligible for common-subexpression reuse.
Inferred MIPS integer parameters retain their full o32/n64 register carrier.
Reading only a low byte or halfword does not prove that incoming upper bits
have the extension a narrow C parameter would require. Declared source types
remain a separate contract.

Coverage remains incomplete for historical MIPS I–III profiles, floating-point
forms outside the qualified slices, trapping arithmetic and the MSA/DSP forms outside the
slices below. Privileged instructions and reservations are admitted by profile
as described under MIPS16e2 and classic Release 6. Unsupported instructions, missing slots and transfers in a
delay slot produce errors, not replacement NOPs. General aggregate source ABI
classification, arbitrary PIC/gp recovery, raw-input target selection and
native code rewriting are not claimed. Unicorn is a test reference, not a
NeverD MIPS guest execution backend.

The SPECIAL3 and word-input rules follow the operation/restriction sections of
[MIPS64 Volume II, revision 2.50](https://0x04.net/~mwk/doc/mips/MD00087-2B-MIPS64BIS-AFP-02.50.pdf).
The [Ghidra MIPS definitions at e45e5a62](https://github.com/NationalSecurityAgency/ghidra/tree/e45e5a62fd66c2e48514931f6e356aff33a79fcb/Ghidra/Processors/MIPS/data/languages)
were a cross-check; the LowIR implementation and independent expectations are
owned here. Decoder recognition alone does not qualify instruction semantics.

## Classic MIPS32 DSP state and packed arithmetic

The initial DSP slice admits classic MIPS32r2/o32 ELF in either byte order when
`.MIPS.abiflags` declares the DSP ASE. It supports `RDDSP`, `WRDSP`, `ADDU.QB`,
`ADDU_S.QB`, `SUBU.QB`, `SUBU_S.QB`, `ADDQ.PH`, `ADDQ_S.PH`,
`SUBQ.PH` and `SUBQ_S.PH`. Pure integer forms include `SHRL.QB`/`SHRLV.QB`,
`SHRA.PH`/`SHRAV.PH`, `SHRA_R.PH`/`SHRAV_R.PH`,
`SHRA_R.W`/`SHRAV_R.W`, `PRECRQ.QB.PH` and `PRECRQ.PH.W`.
`PRECEQ.W.PHL/PHR`, `PRECEQU.PH.QBL/QBR/QBLA/QBRA`, and
`PRECEU.PH.QBL/QBR/QBLA/QBRA` preserve the specified byte/halfword positions;
PRECEQU appends seven fractional zero bits. `REPL.QB/PH` and `REPLV.QB/PH`
replicate immediate or register values, with signed ten-bit REPL.PH immediates.
`BITREV` reverses the low sixteen bits and zero-fills the upper half;
`RADDU.W.QB` sums the four unsigned RS bytes (maximum 1020). All these forms
leave DSPControl unchanged; reserved source/immediate bits are checked.
Variable counts are reduced modulo the lane width. Rounded arithmetic shifts
round in widened signed precision, including the identity at count zero.
Pack operations select the upper half of each source lane. These forms leave
DSPControl untouched and need no incoming DSPControl value, including when
their destination is `$zero`. Decoder reuse consumes the current
image's feature evidence; Capstone recognizing an encoding without that
evidence does not authorize its lift. DSPR2 is admitted when the ABI flags contain bit 0x2, alone or with the DSP bit.
The 46 revision-two instructions cover packed halving add/subtract, wrapping and
saturating halfword arithmetic, fractional multiplication, byte comparisons with
both GPR and DSPControl results, shifts, packing/alignment and cross-lane dot
products in all four accumulators. Discarding a GPR destination preserves sticky
flags and the specified AC0 clobbers. The 74Kf reference exercises all three
CMPGDU predicates with zero, ordinary and aliased destinations, including the
DSP-disabled exception. BALIGN positions 0 and 2 produce an
unpredictable destination. The classic DSP profile also includes indexed
loads, INSV, accumulator shifts, banked multiply/accumulate, CMP.PH, MTHLIP
and BPOSGE32. For CMP.PH only the two low condition bits are specified.
For MTHLIP an incoming POS greater than 32 makes only POS unpredictable.
The classic MIPS32/o32 profile covers both byte orders. [MIPS DSP instruction manual](https://docs.alexrp.com/mips/mips32_dsp_v3_01.pdf)

`ADDQ_S.W`/`SUBQ_S.W` saturate signed words and set sticky overflow bit 20.
`ADDSC` replaces carry bit 13 with unsigned carry-out; `ADDWC` adds that input
carry, wraps its word result and sets signed overflow without replacing carry.
These effects survive a `$zero` destination. `MODSUB` selects the 16-bit last
index from RT[23:8] when RS is zero, otherwise subtracts RT[7:0].
`CMPU.EQ/LT/LE.QB` replace the four condition bits; `PICK.QB/PH` select each
complete lane from RS or RT using condition bits 24 upward. Other state stays
unchanged, and pure MODSUB needs no incoming DSPControl.

`ABSQ_S.PH/W` clamp the minimum signed input to the signed maximum and set
sticky bit 20. `SHLL.QB/PH`, `SHLL_S.PH/W` and their variable forms set sticky
bit 22 when significant bits are lost; saturated signed results clamp to their
lane's signed limits. Counts are masked to the lane width, while reserved
immediate bits are rejected. All these state effects survive `$zero` outputs.
The revision 1.00 manual's SHLL_S positive-overflow pseudocode conflicts with
its signed-saturation description. The admitted result is `0x7fff`/`0x7fffffff`,
checked against independent original-target execution; the contradictory
all-ones pseudocode is not used as the oracle.
`CMPGU.EQ/LT/LE.QB` return four predicates in GPR bits 3..0 without observing
DSPControl. `CMP.EQ/LT/LE.PH` replace the two low condition bits. LowIR
tracks the two unpredictable upper condition bits separately. Native source
observes those bits on the issuing processor when they are used.

`MULEQ_S.W.PHL/PHR` expand a signed Q15 product to Q31, saturating
negative-one times negative-one to `0x7fffffff` and setting sticky OUFLAG21.
Like the other GPR-targeting multiplies, they invalidate HI/LO even for `$zero`.
`PRECRQ_RS.PH.W` widens before adding `0x8000`, saturates positive overflow,
and packs the high halfwords. `PRECRQU_S.QB.PH` does not round: negative Q15
values become zero, values above `0x7f80` become 255, and the remainder contributes
bits 14..7. Both pack operations set sticky OUFLAG22 on saturation, including
when the destination is `$zero`; `0x7f80` and `0x7f81` produce equal bytes but
different flag updates. HI/LO are preserved by these pack operations.

`MULEU_S.PH.QBL/QBR` saturate unsigned byte-by-halfword products to 65535.
`MULQ_RS.PH` rounds signed Q15 products toward positive infinity at halfway
values and saturates the pair of -1 operands to 32767. Both families set sticky
DSPControl bit 21 and leave HI/LO unpredictable, including with a `$zero`
destination. Explicit accumulator writes can redefine either value;
source refuses a retained observation of an unpredictable result.

The ten-bit control selector selects six field groups; its upper four bits are
ignored. Partial writes preserve unselected fields, and packed byte additions
and subtractions set the sticky overflow flag even when the destination is
`$zero`. Saturated addition clamps each overflowing lane to 255; saturated
subtraction clamps each underflowing lane to zero. Signed halfword operations
use two independent Q15 lanes: ordinary results wrap to 16 bits, and saturated
results clamp to [-32768, 32767]. Any lane overflow sets DSPControl bit 20
without clearing an existing flag, including when the destination is `$zero`.
Full writes
can initialize an absent concrete DSPControl value; reads and partial updates
never invent its initial state. Selector and encoding tables live in `.def`
files and are shared by the owning semantics.

DSPControl reads and writes remain effectful machine-state intrinsics through
SSA and dead-code elimination. HighC, LLVM and LLVMC project them to explicit
target state transfers. Their results remain visible to callers after return;
no extra source parameter or zero-initialized C local substitutes for machine
state. This source contract requires an enabled DSP execution environment and
an original-target compiler. Disabled-DSP exception delivery is not modeled.
Every generated function in a DSP image, including ordinary scalar functions
and generated helpers, disables automatic DSP instruction selection.
Without an image, all MIPS32 source has the same
contract because no image profile rules out live DSPControl. This also covers
pure arithmetic with no state intrinsics, siblings, helpers and source shards.
Clang applies negative target attributes to each function, including when
the translation unit enables `-mdsp`. MIPS GCC can rebuild DSP-preserving C
with `-mno-dsp -mno-dspr2` on the translation unit, including n32 and n64
microMIPS functions. Generated C diagnoses GCC builds that enable automatic
DSP or DSPR2 instruction selection. Big-endian MIPS32 source that also
requires the `no-msa` target attribute still requires Clang.
Explicit state transfers use local assembler directives. This prevents a
compiler from replacing ordinary wide arithmetic with `ADDSC`/`ADDWC` and
silently changing DSPControl. Source returns also require proof of the captured
incoming link; a DSP result written to `$ra` cannot become an ordinary C return.
Standalone MIPS32 LowIR with an explicit link write also requires this proof,
including a zero-selector `RDDSP ra,0` reduced to a constant copy. Cross-call
link spills remain outside the current source proof.

AC0 aliases classic HI/LO; AC1–AC3 have separate named high/low slots owned by
`MIPSRegisters.def`. Banked MFHI/MFLO/MTHI/MTLO and DPAU/DPSU.H.QBL/QBR,
DPAQ_S/DPSQ_S.W.PH and MULSAQ_S.W.PH are admitted. Byte products accumulate
without truncating the dot product; fractional halfword products saturate only
MIN×MIN, set sticky OU16+AC, and accumulate modulo 64 bits. Accumulator inputs
must be defined on every source path and survive the ABI call-clobber proof.
DPAQ_SA/DPSQ_SA.L.W saturate the fractional word product and the final
signed 64-bit sum or difference. MAQ_S/MAQ_SA.W.PHL/PHR select the high
or low halfword of each input. The SA variant also clamps the accumulator
to a signed word. Each saturation sets the bank's sticky OUTFLAG bit.

EXTR[V].W, EXTR[V]_R.W, EXTR[V]_RS.W and EXTR[V]_S.H implement immediate
and register counts. Word forms check the arithmetic shift and its rounded
value for OUTFLAG[23], including when the returned word is unrounded.
EXTP[V] and EXTPDP[V] extract size + 1 bits ending at POS[5:0] from the low
word of each accumulator half. Failure sets EFI, preserves POS and yields an
unknown GPR value. A successful DP extraction subtracts size + 1 from the
complete POS field, modulo 64 on MIPS32 and modulo 128 on MIPS64 (including
n32). On MIPS64, immediate EXTP sign-extends its word result. EXTPV, EXTPDP
and EXTPDPV zero-extend theirs. Source code traps if it needs an undefined result.
MIPS64r2/n64 uses the word and packed DSP/DSPR2 operations from revision 3.02
of the MIPS64 DSP specification. Arithmetic consumes the low word of each
accumulator half and sign-extends each written half independently. The four
banked register transfers copy the entire GPR-width half. The pinned Unicorn
preserves the full width in all four banks, including non-word values in
AC1–AC3. These transfers are checked by independent expectations and
original/generated execution. Discarded MFHI/MFLO results still require
DSP enablement when they address a nonzero bank. Indexed
memory instructions use the full address registers, including the DSP-only
doubleword load `LDX`. Both C views preserve DSPControl under the n64 ABI.
An n64 source return requires the complete eight-byte incoming link, including
when it is restored from a leaf stack slot. A four-byte spill suffices on o32.
Standalone IR that writes the link and calls a direct target needs the image
to establish the callee mode on either ABI. Classic n64 also lifts all 101 GNU 2.47 packed .OB, .QH and .PW forms from the early DSP64 extension,
including octal-byte, quad-halfword and paired-word arithmetic, shifts, compares,
picks and packing. Revision 2.40 deprecated this extension. ELF advertises DSP
without identifying its historical revision. Concrete use of these encodings
therefore requires a processor implementing them. Twenty dot-product and selected-lane instructions update complete 128-bit
HI/LO accumulators. Q15/Q31 product saturation, carry/borrow, Q31/Q63 result
saturation and the selected bank's sticky overflow flag remain explicit IR
operations. Classic `DMADD`/`DMSUB` and `DMADDU`/`DMSUBU` add or subtract
the sum of two signed or unsigned 32×32-bit lane products in the selected
128-bit accumulator. Signed products retain their full 64-bit value and
sign-extend into the accumulator before addition or subtraction.
Carry and borrow propagate between LO and HI. DSPControl is preserved.
Classic `DEXTR.W/.L` and `DEXTRV.W/.L` extract
the low word or doubleword after shifting the complete 128-bit accumulator.
`DEXTR_R.W/.L` and `DEXTRV_R.W/.L` round the shifted value;
`DEXTR_RS.W/.L` and `DEXTRV_RS.W/.L` additionally saturate it to the signed
destination range. `DEXTR_S.H` and `DEXTRV_S.H` saturate a shifted halfword
without rounding. Overflow sets sticky DSPControl bit 23 even when the
destination is `$zero`. Immediate counts use five bits; variable halfword
counts use five and variable word/doubleword counts use six. The rounded
range check retains both accumulator halves, including a rounding carry
from LO into HI. Extraction preserves every accumulator bank.
`DEXTP[V]` and `DEXTPDP[V]` extract up to 64 bits ending at the seven-bit
POS, including fields crossing HI/LO and fields wholly within HI. A failed
extraction sets EFI, preserves POS and returns an unpredictable value.
Successful decrement forms update POS modulo 128. EFI and POS updates still
occur when the destination is `$zero`; discarded results also retain the
DSP-enabled check in the original executor. `DSHILO`/`DSHILOV` shift
the complete accumulator logically by a signed seven-bit count, including
the -64 endpoint. `DMTHLIP` moves LO to HI, writes the full GPR to LO and
advances POS by 64; a POS greater than 64 leaves POS unpredictable.
`DINSV` shares the INSV bitfield owner with 64-bit source/destination values
and seven-bit positions. Empty or out-of-range fields remain unpredictable.
The scalar-result contract preserves both 32- and 64-bit extraction values
through LowIR, LLVM and C. Retained unpredictable extraction results trap
in generated C to bound its source domain; this is not a guest exception.

APInt unit tests cover all counts, all 128 positions and four accumulator
banks in both byte orders. GNU-assembled source round trips separately execute
the original forms and both C views, including mixed-width extraction helpers.
The pinned Unicorn fixes legacy DEXTR's signed-LO shift, DEXTP's undefined
host shifts and the DSHILO -64 endpoint. Original-machine comparisons cover
negative LO, zero and full-width fields, fields wholly in HI, and the -64
shift through both C views. Its dedicated regression constructs expected
bits independently for every register count and position in all four banks
and both byte orders. The rounded-extraction and word-product additions use
APInt expectations and original instructions through the pinned reference.
The reference fixes include truncated signed products, rounded word overflow,
negative halfword saturation and the variable halfword count operand.
Their [qualification receipt](evidence/mips-dsp64-rounded-products-2026-11-17.json)
records the classic n64 slice; it does not establish execution on historical
physical CPUs or support for deprecated microMIPS64 encodings. In n64 DSPControl,
POS has seven bits and CCOND has eight. RDDSP zero-extends selected bits.
BPOSGE32 tests the complete POS against 32 before its delay slot executes.
MTHLIP adds 32 to an incoming POS of 0 through 32. Larger values leave only
POS unpredictable. These rules also apply to the admitted microMIPS forms.
See the register model and revision history in the
[MIPS64 DSP Module, revision 3.02](https://docs.alexrp.com/mips/mips64_dsp_v3_02.pdf)
and [microMIPS64 DSP Module, revision 3.02](https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00765-2B-microMIPS64DSP-AFP-03.02.pdf).

Classic AC0 partial writes preserve the pre-R6 unread-result restriction:
MULT/MULTU/DIV/DIVU and their doubleword forms establish pending
history; MFHI/MFLO consume it even when their destination is `$zero`. A partial
write before consumption makes the other half unpredictable. A pure transport
intrinsic carries unknown bits in LowIR; source propagation must discharge it
or discard its dead output before ABI recovery. Unknown live history refuses.
This differs from the removed MIPS I–III two-instruction read-to-write hazard.
The rule does not couple AC1–AC3 halves.

The operation rules follow the
[MIPS32 DSP ASE manual, revision 1.00](https://0x04.net/~mwk/doc/mips/MD00374-2B-MIPS32DSP-AFP-01.00.pdf).
The pinned Unicorn model is checked with Status.MX enabled. Its packed
arithmetic, shift and admitted GPR-multiply translators preserve DSPControl
effects for zero destinations and still check the enabled state. The source runner rejects any
original/generated disagreement with the independent expectations. Historical
receipts below retain the zero-destination defect of the older reference.

## microMIPS instruction and source boundaries

The loader accepts linked r2 and r6 microMIPS ELF for o32, n32 and n64 in either
byte order. It checks the ELF header against any available
`.MIPS.abiflags` evidence. `st_other` supplies each defined function's encoding;
an even `st_value` can name a microMIPS function. Entry tags, symbol ranges and
incoming control-flow modes must agree. Mixed images retain local mode evidence
through discovery, CFG construction and SDK instruction-flow requests; an
unknown destination is not silently treated as classic code.

The scalar decoder maps explicit microMIPS encodings into the existing integer
semantic forms. The current set includes MOVE16, ADDU16/SUBU16, SLL16/SRL16,
LI16, compact byte/halfword/word memory forms, SP/GP-relative word accesses,
the 32-bit immediate/register forms listed in `MicroMIPSInteger.def`,
BEQZ16/BNEZ16/B16, BEQ/BNE, J/JAL/JALS/JALX and the supported JR/JALR forms.
Pre-R6 LUI, SEB, SEH and WSBH normalize to their classic word semantics,
including sign extension into 64-bit GPRs. Their literal physical encodings
are checked against GNU as and original execution in both byte orders.
microMIPS32r2 DSP/DSPR2 and microMIPS32r5 MSA use the same scalar/vector
semantics as their classic encodings. The physical decoder preserves the two
halfwords in target order, the instruction address, operand detail and size.
The MSA branch displacement counts halfwords. Optional instructions require
the corresponding ELF feature and local encoding evidence. Unlisted encodings
produce a lift error.

Pre-R6 microMIPS floating encodings share the classic COP1 semantic owner.
`MicroMIPSLegacyFloat.def` supplies the legacy-only arithmetic and paired-single
fields; shared S/D encodings remain in `MicroMIPSFloat.def`. The qualified slice
includes scalar arithmetic and conversions, COP1X multiply-add, all S/D/PS
predicates, conditional moves, PS packing/alignment, ordinary and indexed FP
memory, and FPR/control transfers. DMFC1/DMTC1 require 64-bit GPRs. Explicit FP
ABI evidence determines FR pairing. BC1F/T use halfword displacements and
capture FCC before a two- or four-byte slot changes it. Reusing a decoder across
R6 must distinguish legacy MOVF from R6 RINT even when the physical word is the
same. Reserved fields remain errors.

The tests compare 160 independently GNU-assembled classic/micro encoding pairs
and execute physical micro instructions in both byte orders and GPR widths,
including FR=0 on o32. The original and regenerated floating source leaves use
Clang for o32 and GCC for n64, with scalar results, FCSR and memory compared at
O0/O2. PS source tests use n64 integer carriers; they do not establish a vector
call ABI. The generic Unicorn CPU profiles are bounded execution references,
not complete physical processor models. Source-call qualification is described
separately below.

The [2026-11-15 physical microMIPS FP receipt](evidence/mips-micro-legacy-fp-2026-11-15.json)
records 160 independently assembled encoding forms, 406,272 arithmetic
comparisons, 448 memory cases and 512 branch/slot cases in both byte orders.
Its source matrix contains 1,128 builds and 52,808 rebuilt execution comparisons.
These checks qualify the listed instruction and source slices. The subsequent
compressed call matrix covers the ABI slice below; full microMIPS ISA coverage
remains separate work.

Physical instructions occupy two or four bytes, including four-byte heads at
addresses congruent to two modulo four. The execution-unit record keeps the
actual head and slot widths. JALR16/JALRS16 require four/two-byte slots, JRC has
no slot, and a slot cannot itself transfer control. Link values retain the
caller's mode tag, while direct JALX destinations and serialized indirect
targets have distinct validation rules. Defined function GOT cells use callable
tags; data symbol addresses keep their original bits.

Both source routes retain explicit microMIPS/nomicromips and nomips16 function
attributes. A source return must prove the captured incoming RA, including its
mode bit, from the original instruction boundaries and SSA. Tail calls and unproved stack restores
across calls remain outside this source proof. Source tests currently target
bounded integer and floating leaves, memory effects, o32 stack arguments and
branch/slot capture. The Release 2 floating call matrix additionally executes
microMIPS callers with microMIPS or classic callees: o32 FR=0/FR=1, n32 and n64,
in both byte orders. It covers fixed and variadic signatures, FP overflow onto
the stack, runtime indirect targets, and floating, narrow-integer, two-register
integer, pointer and void results. Both HighC and LLVMC are recompiled with GNU
MIPS GCC at O0/O2; original and rebuilt callers check result bits, FCSR, saved
FPRs, SP and the tagged return link. Direct interworking uses JALX; indirect
interworking uses the runtime target's mode tag.

The [2026-11-15 compressed call receipt](evidence/mips-compressed-call-abi-2026-11-15.json)
records 448 original ELF profiles and 8,960 original execution cases, followed
by 2,176 source builds and 43,520 rebuilt comparisons. Its reference pin fixes
microMIPS SWM word stores and 64-bit LWM sign extension, with an independent
regression that fails against the previous executor.

That microMIPS matrix does not qualify MIPS16 hard-float calls. The separate
MIPS16 matrix checks `float, uint32_t` body entries and typed direct calls
returning `uint32_t`, in FR=0/1 and both byte orders. HighC and LLVMC rebuild
each side against the original other side, and both functions together, with
Clang/GCC at O0/O2. The compiler starts in classic mode, so the generated
attributes must select MIPS16 and its GPR parameter transport.
The [2026-11-16 MIPS16 carrier receipt](evidence/mips16-floating-carriers-2026-11-16.json)
records 288 source builds and 36,864 rebuilt comparisons across this call matrix
and the leading/after-integer floating leaf matrices. Its 1,319 local owner tests
include four native-source tests that timed out in the parallel run and passed
unchanged on individual reruns. Eight classic-stub source refusals are counted
separately from successful reconstruction.
Classic linker entry stubs remain distinct physical functions and need a
verified prototype association; their names alone do not establish it.
[GCC's MIPS16 function-stub implementation](https://gnu.googlesource.com/gcc/+/refs/tags/releases/gcc-12.1.0/gcc/config/mips/mips.cc)
describes this FPR-to-GPR bridge. Indirect runtime stubs still require their
own result and control-flow qualification.

An o32 compressed caller may call a classic GNU runtime stub with the tagged
function pointer in v0. The source projection checks the instructions that
copy argument and result words, the indirect jump, its t9 delay-slot copy
and the saved link for a returning call. A call-site declaration supplies
the actual prototype. A variadic occurrence has no FPR argument prefix and
requires the promoted types of its unnamed arguments. The original LowIR
retains the direct call to the runtime stub. The
[indirect-call roundtrip](../unittests/lift/mips/mips16-indirect-call-roundtrip.py)
exercises both byte orders, FR=0/1 and classic/compressed targets.
It includes a variadic call with a named float and unsigned word, followed by
a promoted double in a2/a3 and an unsigned word on the stack. The callee
combines all four operands into the returned double's bits.

The [MIPS16 call roundtrip](../unittests/lift/mips/mips16-floating-call-roundtrip.py)
also covers split double parameters and proven classic entry stubs, in both
byte orders and FR=0/1. GCC originals are compared with GCC and Clang rebuilds
of either isolated side and of the combined caller/callee, through HighC and
LLVMC at O0/O2. The proof rejects altered target tags, unproven register
targets, stores in the delay slot, and missing or mismatched declarations.
Source definitions of compiler-generated stubs use a distinct identifier so
regenerated stubs cannot collide; original addresses and names remain in
metadata. GNU rebuilds use fixed-width rotate helpers with modulo counts and
single evaluation. Tests and paired performance receipts are retained in the
task's ignored build directory; the entry adapter does not establish a
universal speed ranking or qualify other firmware.

Clang 22 misses an entry stub when only a function attribute enables MIPS16
inside a classic compilation unit; its FR=1 double stubs also use the wrong
high-word register. Independent original-code executions distinguish these
compiler failures from source reconstruction. The corrected compiler in
[NeverSight LLVM PR #12](https://github.com/NeverSight/llvm-project/pull/12)
passed the float/double reconstruction matrix and three-host fork CI and has
been merged. The installed MIPS backend is also qualified by
[LLVM PR #13](https://github.com/NeverSight/llvm-project/pull/13); consuming a
new NeverD dependency snapshot requires its own build qualification.

MIPS16 o32 scalar `float` and `double` results now admit byte-proven classic
return helpers. The proof checks the decoded operations, physical delay slot,
unchanged incoming link and exact GPR-to-FPR words in both byte orders and
FR=0/1. Names do not confer a contract. HighC and LLVMC project the helper's
effects into a private source body before SSA; published LowIR and original
call targets remain intact. Machine lift does not inherit this source-only
qualification. Proven classic parameter adapters can also accompany a scalar
floating result.

Complete source units omit these result helpers with an explicit function
audit and retain the native runtime when linking the rebuilt program. A
standalone source request for a helper fails clearly: its incoming result
registers do not form an ordinary C function signature. This prevents an empty
helper definition from replacing the actual register transport. Selected source
units honor audited omissions; machine lift still requires every selected body.

The [scalar runtime receipt](evidence/mips16-scalar-runtime-2026-11-17.json)
records separate pointer-input and floating-input matrices against unmodified
GCC 12.4 runtime helpers. Each matrix has 16 profiles, 384 source rebuilds and
12,288 independent execution comparisons, including NaN payloads, asymmetric
double words and preserved machine state. The return-link proof follows
numerical result spills and external scalar input loads before any possible
frame escape, including predecessor blocks. Passing a frame-derived argument,
or reading after an external store or call without a stronger memory contract,
does not acquire that proof. Variadic/runtime conversion adapters and MIPS64
compressed floating results remain unqualified.

Type declarations now retain `float _Complex` and `double _Complex` through
C parsing/rendering, DWARF import and source prototype conversion. They keep
their complex passing class rather than becoming a same-sized integer or
ordinary two-field record. Fixed o32, n32 and n64 calls with scalar parameters
can return these two-component complex values. The source ABI uses f0/f2 and preserves
the MIPS16 v0/v1 and a0/a1 word aliases in target byte order. A component that
already occupies its full ABI register is not zero-extended into the same
width. HighC and LLVMC construct and extract components as raw floating values,
including NaN payloads and signed zero, and evaluate each call once.

The return-link proof also handles GCC's double arguments assembled by two
word stores before `ldc1`. It follows every requested byte in target byte
order on every reaching predecessor; missing bytes, frame-derived values and
overwrites of the saved link still reject source reconstruction. A later
floating result spill can depend on the argument currently being proved.
Only completed positive provenance proofs are cached, so a recursive query's
temporary failure cannot invalidate an otherwise proven call.

The [complex result receipt](evidence/mips16-complex-runtime-2026-11-17.json)
records separate caller/callee objects and
complete source units with GCC and Clang at O0/O2, for both byte orders,
FR=0/1 and classic/MIPS16 callers. The original uses the unmodified GNU
runtime; rebuilt freestanding programs also link the tested guest `memcpy`
required by compiler-generated aggregate copies. No emulator-side memory
hook replaces that code. This qualifies complex results with scalar parameters,
not complex parameters, variadic complex calls or general
indirect runtime adapters. Extended complex types remain opaque when DWARF
describes them and are refused as source declarations.

The n32/n64 complex-result checks have their own independent compiler
fixtures in `unittests/lift/mips/n32-n64-complex-roundtrip.py`. They bind
classic MIPS64r2 hard-float declarations with scalar parameters and compare
both C routes with separately compiled GCC/Clang objects, including direct
and indirect calls with an explicit call-site ABI. A callback parameter's type
alone does not establish the contract of an arbitrary indirect instruction.
n32 retains four-byte pointers and eight-byte argument
positions; the result's real and imaginary components occupy f0 and f2 in
both byte orders. This does not qualify compressed n32/n64 complex runtime
adapters, complex parameters, variadic complex calls or general record ABIs.

The return-link proof permits saved FP/SP values only in stack storage that
remains private at every call. The boundary includes each callee's entire
outgoing argument area, including unused bytes of a partial argument slot.
Pointer spills need a bounded argument extent; an unknown or open variadic
call's minimum ABI area does not establish that bound. External stores,
passed or reloaded frame addresses, an unknown call SP, and a second call
that exposes an earlier spill remain unproved. Logical OR/XOR
with architectural zero retains its full-width copy identity before this
proof; word ADDU still has its distinct truncation and extension semantics.

Two additional complete-unit matrices rebuild the HighC call closure and LLVMC
image, linking only the resulting translation unit and the original runtime.
Each covers 16 profiles, 128 builds and 4,096 executions with the same byte
orders, FR modes, compilers and observations. The unit and isolated-function
receipts identify their different tested commits explicitly.

Numeric microMIPS code identities are admitted for defined targets in Releases
2, 3, 5 and 6 with explicit ELF mode evidence in o32, n32 and n64. MIPS16
numerical identities remain limited to r2/o32. Both source backends reject
unknown-mode imports, including whole or partial GOT reads. Direct control
identities, serialized callables and code-byte/data addresses retain distinct
roles. The NeverSight LLVM SDK uses the fork's `Fi8` data layout, so stronger function
code alignment cannot clear the callable ISA tag during LLVM optimization.
Recompiling numeric observations requires NeverSight Clang with the qualified
[MIPS function-pointer layout fix](https://github.com/NeverSight/llvm-project/commit/df115daf54a117501223f3a6a88bfcd9bf4fa5a8):
ordinary Clang 22 can fold the low bit to zero despite a mode attribute.
The runtime matrix relocates rebuilt callees, then checks symbol-relative
integer values, masks, offsets, equality and actual indirect calls.
The n32/n64 matrix additionally observes the complete 64-bit result of direct
and indirect calls to separate classic and microMIPS targets. N32 upper-half
addresses retain their canonical register representation; n64 cases execute
above 4 GiB. External microMIPS references do not require the compiler to emit
a microMIPS body. Reconstructed bodies still require compiler support for
that encoding.

When HighC recovers a 32-bit integer declaration for an n32/n64 register
parameter, a full 64-bit GPR read restores its ABI sign extension even for
`uint32_t`. Narrow reads keep their logical width, so explicit zero extension
remains distinct. The n32 integer view of a pointer parameter likewise keeps
the canonical sign extension. These rules apply to known incoming argument
registers; they do not assign values to stack padding or unknown live-ins.

Linked ELF instruction fields can retain function identity through
`R_MIPS_HI16/LO16/HIGHER/HIGHEST` records. The loader checks the symbol,
instruction mode, bytes and addend; ELF32 implicit HI/LO pairs follow relocation
table order, including a LO instruction scheduled before HI in different
registers. Shared source projection applies each field's carry, shift and
truncation to the rebuilt symbol address while keeping physical LowIR unchanged.
Address arithmetic and bit projection retain that symbol's identity.
This currently covers classic LUI, ADDIU, DADDIU and ORI fields naming defined
function symbols. Release 6 uses the same LUI operation for AUI with a zero
base register. It does not cover compressed instruction relocation encodings
or infer an address from an equal numeric literal. Without relocation or other
authenticated use evidence, the original integer bits remain scalar. Conflicting,
mismatched or unpaired claimed fields refuse source reconstruction.

The microMIPS operation and slot rules were checked against
[microMIPS32 Volume II, revision 5.04](https://s3-eu-west-1.amazonaws.com/downloads-mips/documents/MD00582-2B-microMIPS32-AFP-05.04.pdf)
and the pinned [GNU simulator definitions](https://gnu.googlesource.com/binutils-gdb/+/d01e823438c7dc264d6885fbbfeace4d8955dcb7/sim/mips/micromips.igen).
On n64, tagged callable addresses, computed jumps, link registers and memory
addresses retain all 64 bits. The r2 scalar subset adds doubleword arithmetic,
shifts, rotates, bit fields, byte shuffles, HI/LO division, LD/SD, LWU,
LDL/LDR and SDL/SDR.
The micro doubleword merge transfers use a signed 12-bit displacement.
For micro functions, HighC and LLVMC select GCC's `micromips` attribute or
Clang's `micromips,nomips16` pair. A call-site prototype also retains the
original direct target's known instruction mode on its external declaration;
omitting that body does not turn a compressed callee into a classic one.
GCC requires `-minterlink-compressed` for
calls between compressed functions and classic helpers in the same output.
The MIPS source prelude supplies a single-evaluation, size-checked raw bit copy
for GCC C, whose frontend lacks Clang's `__builtin_bit_cast`. This preserves
pointer/integer and floating bit patterns without aliasing through another type.
Classic functions in mixed-mode outputs use the same compatibility definition.
LLVMC emits it only when the selected bodies or record definitions use the
bit-copy builtin, so unrelated floating functions cannot enlarge an integer
function's cached source text.
Both emitters retain native `__int128` for n32: its pointers are 32 bits, but
the GNU-compatible compiler type follows its 64-bit register architecture.
Targets lacking that type continue to use the existing `_BitInt(128)` mapping.
Compilation stops if Clang reports no microMIPS attribute for the selected
target. GCC's MIPS attributes are
documented in the [GCC manual](https://gcc.gnu.org/onlinedocs/gcc/MIPS-Attributes.html).
Both r2 widths also lift LWL/LWR and SWL/SWR with a signed 12-bit
displacement. The source fixtures compare the returned word and surrounding
bytes for aligned and unaligned pairs. Word DSP and DSPR2 instructions use
the same revision 3.02 accumulator rules as classic n64. GNU as encodes the
113 DSP and 46 DSPR2 forms in micro mode. Indexed doubleword LDX has a qualified classic encoding.

microMIPS32r6 compact transfers use halfword displacements, the physical
length of the instruction and tagged return links. A second branch may
immediately follow a compact branch. JIC preserves the link register and
JIALC writes it. Both scalar micro revisions lift NOT16, AND16, OR16,
XOR16, the ANDI16 mask table and the four compact add-immediate forms.
MOVEP copies both architectural registers. LWM16/SWM16 transfer saved
registers followed by RA in address order. A later memory fault preserves
earlier transfers. JRADDIUSP/JRCADDIUSP return to the tagged RA and add the
encoded word offset to SP. The pre-R6 profile also reads HI/LO through MFHI16
and MFLO16. The decoder and lifter also cover the R6 compact three-register
word arithmetic, PC-relative operations, scalar and paired word reservations,
selected RDHWR, CP0 word/high transfers, DI/EI, CACHE, PREF, EHB and PAUSE.
The physical decoder corrects the register fields for LSA/ALIGN and signed
nine-bit offsets for CACHE/PREF. The encoding source is the
[microMIPS32 Instruction Set Reference Manual, revision 6.05](https://docs.alexrp.com/mips/micromips32_insns_v6_05.pdf).
The compact register lists and pre-R6 merge fields were also checked against
[Ghidra’s microMIPS SLEIGH definitions](https://github.com/NationalSecurityAgency/ghidra/blob/42db038f3c88c6bd7e9bedbb919138111f8b77fd/Ghidra/Processors/MIPS/data/languages/mipsmicro.sinc).

The n64 Release 6 profile adds the doubleword multiply, high multiply, divide,
remainder, count, shuffle and align encodings, DAHI/DATI/DAUI, DMFC0/DMTC0,
LDPC and scalar/paired doubleword reservations. Shared integer, shift and
load/store forms preserve 64-bit operands. Tests compare the compact words
with GNU-assembled classic encodings at a PC above 4 GiB in both byte orders.
The diagrams for DLSA and DSRA32 disagree with the opcode map. One candidate
for each overlaps DINSM. NeverD rejects those ambiguous words in the R6 profile.
See the [microMIPS64 Instruction Set Reference Manual, revision 6.05](https://docs.alexrp.com/mips/micromips64_insns_v6_05.pdf).

## MIPS16e32 integer and control subset

Linked MIPS32 R1 and R2 o32 ELF can declare MIPS16 in the header and, when present,
`.MIPS.abiflags`. Function symbols use `STO_MIPS_MIPS16`; its overlapping
microMIPS bit does not change the ISA family. Conflicting flags, symbols,
entry tags or mode ranges are errors. MIPS16 and microMIPS cannot coexist in
one admitted image. Classic-to-MIPS16 JALX has an explicit destination mode;
register transfers carry a separate MIPS16 target-bit contract even when the
source instruction is classic MIPS. Serialized callables retain bit zero;
ordinary data pointers do not acquire a code tag.

The scalar set is `LI`, `ADDIU`, `ADJSP`, `CMPI`, `SLTI`/`SLTIU`,
`ADDU`/`SUBU`, `AND`/`OR`/`XOR`/`NOT`, `CMP`, `SLT`/`SLTU`, `NEG`,
`SLL`/`SRL`/`SRA`, `SLLV`/`SRLV`/`SRAV`, `MULT`/`MULTU`,
`MFHI`/`MFLO`, and both compact/full-GPR `MOVE` directions.
`CMP` writes the full XOR result to T, while the comparisons write a boolean.
Short shifts encode counts 1..8 (zero means eight); extended shifts encode
0..31 in prefix bits 10:6 and reject nonzero reserved prefix/suffix fields.
Variable shifts mask the count to five bits. Multiply produces both HI/LO
halves through the classic semantics; moves from HI/LO preserve their known-bit
state and never initialize an absent value.
Before source optimization, the shared MIPS qualification requires HI/LO reads
to come from definitions on every incoming path. Entry values and call-clobbered
values have no ordinary C ABI carrier and are refused, including without an
image. This check also applies to classic MIPS32/64; an unknown accumulator
return must not silently turn into a void function.
Ordinary `LB`/`LBU`/`LH`/`LHU`/`LW` and `SB`/`SH`/`SW`,
SP-relative word loads/stores, and the RA stack store reuse the classic memory
semantics. Short memory offsets are unsigned and scaled by access width;
extended offsets are signed, unscaled 16-bit values. `EXTEND` and its suffix
form one four-byte instruction, including at addresses two modulo four.
`MIPS16Integer.def` owns the scalar and memory encoding descriptions.

Short and extended `SAVE`/`RESTORE` have a distinct encoding kind. Their ordered
word accesses reuse the ordinary memory owner. SAVE writes incoming argument
homes first, followed by ra, extended saved registers, s1, s0 and static argument
registers in descending stack addresses. RESTORE loads only the static/saved
registers from the old SP plus frame size. SP changes after every access
succeeds; a fault retains previous individual effects and the old SP. Frames
with no accesses impose no alignment check. Short frame zero means 128 bytes;
extended zero means zero bytes. Reserved aregs 15 is refused. A short frame can
occupy a two-byte delay slot; the transfer still captures its target/link first.
These operations are not alignment padding during function discovery.
In a leaf, saving other registers does not by itself invalidate the saved
return link; overlapping and unresolved writes still invalidate its proof.

PC/SP-relative `ADDIU` and PC-relative `LW` are supported. PC-relative operations
clear the base PC's low two bits before adding the offset; they never align the
sum. In a delay slot the base is the transfer head's first halfword, while the
LowIR operation keeps the slot's own address. Memory checks, sign extension and
base/destination overlap remain owned by the shared MIPS memory lifter.

`B`, `BEQZ`/`BNEZ`, `BTEQZ`/`BTNEZ`, `JRC` and `JALRC` have no delay slot.
An unconditional B has one successor. `JR` and `JALR` require one two-byte,
non-extended, non-control slot. `JAL`/`JALX` have a four-byte head and the same
two-byte slot; their link is the tagged head address plus six. JALR/JALRC links
advance by four/two, respectively. Indirect targets are captured before link
and slot writes. JALX selects classic MIPS at its destination. Local mode
evidence must agree across the whole head/slot unit, including during function
discovery. SDK listings continue to show physical instructions separately.

HighC and LLVMC retain `mips16,nomicromips` attributes. Source returns require
the captured-entry-RA proof shared with microMIPS. A call may preserve the entry
link in a callee-saved GPR and restore it before return; a caller-saved register,
an overwritten save or an unproved stack restore across a call is refused.
Direct calls also require image evidence for the destination mode. Numeric
r2/o32 code identities use the toolchain contract described above. Source tests
use Clang assembly
output plus GNU MIPS as/ld, with adverse `-mmicromips` compiler defaults, and
verify ELF flags, symbol tags, memory, saved registers and actual callee entry.
The GNU assembler's [`.insn` directive](https://sourceware.org/binutils/docs-2.29/as/MIPS-insn.html)
marks literal instruction fixtures so their symbols retain the code mode.

MIPS16e2 r2/o32 requires both MIPS16 (0x400) and MIPS16e2 (0x4000) in an
explicit ABI-flags record. Reused decoders refresh this evidence. The admitted
four-byte EXTEND forms are GP-based ADDIU, ANDI/ORI/XORI/LUI, GP-relative
LB/LBU/LH/LHU/LW/SB/SH/SW, LWL/LWR/SWL/SWR, EXT/INS (including zero-source INS),
and MOVZ/MOVN/MOVTZ/MOVTN (including zero sources). Field limits and reserved
bits are checked before normalization into the existing classic owners.
T moves use register 24; their physical text spelling does not replace the
canonical condition operand. EHB and all 32 SYNC stypes are admitted as
ordering intrinsics shared with classic MIPS32/64. The current compressed slot
path requires exactly two physical bytes and refuses four-byte e2 slots; this
is a support boundary, not a claim that every such slot is architecturally
invalid.

The encoding/operation authority is
[MIPS16e2 Volume IV-a, MD01172 revision 1.00](https://jnastarot.io/arch_index/pdf/MD01172-2B-MIPS16e2-AFP-01.00.pdf).
The GNU fixture uses `-mmips16e2 -mmt` to publish both features in ELF
`.MIPS.abiflags`. Local `.set` directives only enable the instructions for assembly.
The pinned Unicorn predates e2, so it is **not** an original-e2 oracle. Literal
GNU bytes, independent LowIR expectations and execution of generated old-MIPS16
source are separate checks. Hardware or independent original-e2 execution
remains unavailable. These compressed system operations use the MIPS32/o32 profile. The following system/atomic slice is
qualified at LowIR, not as native source or original-e2 hardware execution. No path treats a misdecoded operand or unknown instruction as
valid semantics. The immediate, memory, call and slot rules follow
[MIPS16e Volume IV-a, revision 2.63](https://jnastarot.io/arch_index/pdf/MD00076-2B-MIPS1632-AFP-02.63.pdf)
and were cross-checked against the pinned Ghidra definitions linked above.

MIPS16e2 `LL`/`SC`, `RDHWR` (indices 0–3 and 29–31), `DI`/`EI` (with or
without a result), `MFC0`/`MTC0` with a five-bit register and three-bit selector, and `PAUSE` retain explicit effectful intrinsics. Reserved fields and
feature evidence are checked before effects. SC captures the original address
and stored value before overwriting its GPR with 0/1. An unused result cannot
remove the memory/reservation or system effect. SC ends stack-memory argument
recovery, so an earlier outgoing stack value cannot survive a conditional write.
Classic MIPS32 and MIPS64 Releases 1, 2, 3 and 5 also lift `LL` and `SC`
with a signed 16-bit offset. MIPS64 additionally lifts `LLD` and `SCD`.
Addresses use the entire GPR. A word load sign-extends on MIPS64 and a
word store reads just the low four bytes. The zero register discards a
result without suppressing the access. Release 6 uses separate encodings
described below.

The same classic releases admit `MFC0` and `MTC0`. MIPS64 also admits
`DMFC0` and `DMTC0` with an explicit doubleword view supplied by the board.
The register number and selector travel together through every transfer.
High-word transfers still require the Release 6 profile here. Releases 2,
3 and 5 also admit `DI`, `EI` and `RDHWR` for indices 0–3 and 29–31 with
selector zero. The first four hardware reads sign-extend a word on MIPS64.
UserLocal and the implementation-specific observations keep the full GPR.
Release 1 retains the SSNOP interpretation of the later EHB encoding.

`NdOpEmulator::setMIPSReservationModel` explicitly selects a flat,
synchronizable ordinary-RAM model with identity virtual/physical addresses,
Config5.LLB=1 and a supplied power-of-two coherence granule of at least four
bytes. It assumes no unreported interference or cache eviction. Incoming
reservation knowledge is unknown until LL or an explicitly reported clear.
Aligned mapped reads establish or replace the reservation. SC checks full
mapping and write permission even on a known failure, matches the LL address,
and clears the reservation after completion. Same-granule committed stores
invalidate it even after an ABA change; unknown calls, skipped unknown effects
and reset forget it. `clearMIPSReservation` reports an observed ERET, coherent
invalidation or spurious failure without changing memory. Rejected operations
leave architectural outputs/reservation state unchanged; rejection is not
modeled guest exception delivery. Both strict and lenient execution require the
same admission. With this profile enabled, ordinary LowOp inputs must be fully
known even in lenient mode; partial-unknown transports are conservatively refused.
MIPS scalar intrinsics keep their own narrower observed-byte rules. Skipping a
budget-limited ordinary write forgets reservation knowledge; an operation that
stops without writing preserves it. Virtual aliases, MMIO, arbitrary SMP and unreported events are
outside this declared model.

`stepMIPSSystem` binds a caller-authenticated `MIPSSystemContext` for one
operation. RDHWR requires CP0 usability or the selected HWREna bit and consumes
a matching hardware-register observation on success. It never guesses Count
progression or the existence of UserLocal. DI/EI require known Status and CP0
permission, return the old word, change only IE and mark an execution hazard.
While that obligation is pending, only a bound EHB can clear it; SYNC cannot.
Unbound system execution refuses. Context authentication and interrupt/event
sequencing belong to the caller; this API does not simulate interrupt delivery,
CP0 pipeline timing or privilege transitions.

`MIPSCP0.def` admits selector-zero reads of Status (12), EPC (14), and
ErrorEPC (30), and writes to EPC/ErrorEPC. These are explicit software-visible
32-bit word views: all bits, including the low ISA-mode marker, are preserved.
They do not change the current decode mode or implement exception return.
Status reads share the DI/EI state owner. CP0 usability is required independently
of HWREna; an unknown read or write operand refuses. A successful write establishes
that view and an execution-hazard obligation, discharged by bound EHB. Board-specific CP0 reads and writes, including masked Status writes and Count or Config views, require a bound `MIPSCP0Platform`. Its callback performs the transfer on the issuing context and can decline unsupported views. RDHWR 30/31 consume a matching implementation-specific observation.
The explicit MT ABI feature (0x40) additionally enables the built-in read views of MVPControl
(0,1), VPEControl (1,1) and VPEConf0 (1,2). The intrinsic key is `(sel << 5) | reg`,
so existing selector-zero identities remain stable. DMT/EMT update only TE;
DVPE/EVPE update only EVP when VPEConf0.MVP is set. Each returns the prior
control word, including retained effects when the result is discarded, and
requires CP0 usability, declared MT implementation and known bound state.
Bound EHB permits a subsequent control-register observation. Disabling peer
issue takes an instruction hazard barrier such as JR.HB or ERET. A caller
observing that boundary invokes `completeInstructionHazardBarrier()`.
Until then the affected TC or VPE gate returns unknown. The two gates have
independent scopes. Which runnable peer a scheduler selects belongs to the
platform. The [MT manual rev1.12, p42](https://docs.alexrp.com/mips/mips32_mt.pdf)
resolves the inverted MVP condition in the older e2 pseudocode. The pinned
Unicorn MT helpers are stubs and are not a semantic oracle for these forms.

CACHE/PREF preserve the five-bit operation or hint and the effective address
as effectful LowIR intrinsics. MIPS16e2 uses a signed nine-bit offset and a
32-bit address. Classic Releases 1, 2, 3 and 5 use a signed 16-bit offset and
the full GPR width. The board receives the issuing ISA revision. Both may write memory
(PREF PrepareForStore included), so they end outgoing stack-memory setup proofs.
Dead-code elimination retains both. A bound `MIPSCachePlatform` translates
the virtual address as a data read and receives the selected cache, exact
operation or hint, original instruction address and physical address. CACHE
requires CP0 usability. PREF suppresses address exceptions and uncached
accesses. Missing translation evidence stops the step. A synchronous board
can use single-line maintenance for index/hit invalidation, dirty writeback,
fill and fetch-and-lock. Eviction uses the old physical tag and line contents.
Line geometry, tag layout, replacement policy, coherence and bus errors
depend on the board. Native C projection of these privileged effects is unavailable.
The EPC/ErrorEPC software word view is also described in the vendor
[CPU reference manual, sections 50.13.25 and 50.13.55](https://ww1.microchip.com/downloads/aemDocuments/documents/WSG/ProductDocuments/ReferenceManuals/PIC32_Family_Reference_Manual_CPU.pdf).

`PAUSE` retains an effectful intrinsic and is forbidden in a delay slot. In the
explicit reservation model it completes only when LLBit is known clear; a held
or unknown reservation refuses without changing it. An observed external clear
may then permit execution. No scheduling, interrupt wakeup, or EPC update on the
blocked/descheduling path is inferred. Classic PAUSE is also refused outside
this admitted profile, rather than falling through the zero-destination SLL rule.

HighC, LLVM and LLVMC explicitly refuse native lowering of this stateful slice.
An audited unit lists each refused body with its entry and reason. It can
still emit the other functions, treating calls to the omitted bodies as
external. A strict request for one such body fails. Fast pseudocode keeps
the linked load and conditional store as separate effectful operations.
An isolated LL/SC asm helper would permit compiler spills or calls inside the
reservation interval; ordinary loads/stores or compare-exchange are not a
replacement. A future native-source contract must own the whole reservation or
privileged execution region. Encoding and model tests are separate from native
hardware equivalence and source execution qualification.

EHB/SYNC remain effectful through SSA and dead-code elimination. They order
execution or memory but do not overwrite saved data, so a saved-return proof
can cross them. Native source uses non-inlined classic-mode helpers containing
the original barrier and exact stype, including under compressed compiler
defaults. The LowIR emulator observes only its sequential ordinary-memory
contract when no system context is bound; a bound EHB additionally clears the
explicit execution-hazard obligation described above. No multicore,
device/cache, privileged hazard, or original-e2 execution equivalence is
claimed. In particular the qualified native-source domain has no incoming
CP0/privileged execution hazard: helper calls and their instruction fetches
precede the EHB and cannot establish equivalence for arbitrary hazard states.
Source inspection checks that the barriers and helper noinline attributes
survive optimization without a global `-fno-inline` option.
Selected-function output includes its helper definitions. Input symbols with
the same spelling cannot be reused as an internal barrier implementation.

## Classic MIPS32 MSA vectors and control registers

The r5/o32 integer profile includes horizontal add/subtract, widening dot
products and their accumulates, mixed-signedness saturated subtraction, and
Q-format multiply/add/subtract with optional rounding. DIV/MOD observe the
issuing CPU's result for a zero divisor lane. Concrete portable evaluation
covers defined inputs, and original-target source uses the MSA instruction.
LD/ST use signed element-scaled offsets, allow unaligned addresses, and
preserve target byte order within each element. Each LowIR memory operation
accesses a complete element. Both C views use byte-aligned scalar aliases
for ordinary RAM in an MSA image so the target compiler can generate legal
loads and stores at odd addresses. LDI, MOVE.V, scalar element
moves and the immediate mask operations share the vector register bank.
BZ/BNZ test their predicate before the delay slot. The element forms test
for any zero or all nonzero lanes, while .V tests the whole register.

The o32 MSA profile requires classic or microMIPS32 Release 5 ELF in either byte
order, with `.MIPS.abiflags` explicitly declaring MSA, 128-bit CPR1 registers
and FP64 ABI tag 6. A reused decoder consumes the current revision as well as
feature evidence; architecture-only initialization remains Release 2 without
MSA. The n64 profile is described below. Other revisions and DSP/MSA
combinations are refused.

`FILL.W`, `INSERT.W`, `COPY_S.W`, all four B/H/W/D formats of `ADDV` and
`SUBV`, `CEQ`, `CLT_S`/`CLT_U`, `CLE_S`/`CLE_U`, `MIN_S`/`MIN_U`,
`MAX_S`/`MAX_U`, `SLL`/`SRL`/`SRA`, `BCLR`/`BSET`/`BNEG`, `MULV`/`MADDV`/`MSUBV`, `MAX_A`/`MIN_A`,
`ADD_A`/`ADDS_A`, `ADDS_S`/`ADDS_U`, `SUBS_S`/`SUBS_U`,
`AVE_S`/`AVE_U`, `AVER_S`/`AVER_U`, and `AND.V`/`OR.V`/`NOR.V`/`XOR.V` use exact encoding descriptors in
`MIPSMSA.def`. Additional forms are `ANDI/ORI/NORI/XORI.B`,
`BSEL/BMNZ/BMZ.V`, and B/H/W/D formats of `PCNT`, `NLZC`, `NLOC`,
`SLLI/SRLI/SRAI`, `BCLRI/BSETI/BNEGI`, `ASUB_S/ASUB_U`, `SAT_S/SAT_U`,
`ADDVI/SUBVI`, `CEQI`, `CLTI_S/U`, `CLEI_S/U`, `MAXI_S/U` and `MINI_S/U`.
SRAR/SRLR/SRARI/SRLRI and BINSL/BINSR/BINSLI/BINSRI support B/H/W/D too.
Rounded shifts add the highest discarded bit after shifting. A zero count
preserves the lane without an invalid shift. Insertion copies count+1 source
bits into the destination. A full-width immediate insertion can initialize an
unknown destination. Register-count insertions require the prior destination
in strict emulation, including when every runtime count selects a full lane.
The lifter captures aliased inputs before the vector write. Rounded shifts
only depend on the source and count.
The I5 arithmetic operands are unsigned; CEQI and the signed comparisons/extrema
sign-extend the five-bit immediate. Comparison masks cover the entire element,
including 64-bit lanes.
Absolute difference preserves the full unsigned magnitude, including signed
min/max pairs. Saturation clamps to the signed/unsigned range of m+1 bits while
retaining the lane width; m=0 and full-width saturation are defined. BIT immediates have a prefix-coded
width; the reserved `1111xxx` field is rejected. Counts define the zero/full
lane cases without poison. BSEL uses old WD as its mask; BMNZ/BMZ use WT and
merge selected WS bits with old WD. Every input is captured before writing an
aliased destination. The 32 W registers are 128-bit containers. Lane zero occupies
the low bits in both byte orders; addition and subtraction wrap independently
within each 8/16/32/64-bit lane. Integer comparisons set every bit of a true
lane to one and every bit of a false lane to zero; signed and unsigned ordering
have separate rules. Min/max selects the complete winning lane using the same
signed/unsigned ordering, including 64-bit extrema. Shifts and bit edits use
the low log2(lane width) bits of each corresponding count/index lane. Multiply
retains the low lane-width product independently for every lane. MADDV/MSUBV
add/subtract it from the captured old destination lane. Absolute min/max uses
unsigned magnitudes, so the minimum signed value has the greatest magnitude;
equal magnitudes select WT, including opposite signs. Logical
operations consume all 128 bits. Absolute addition uses unsigned magnitudes;
ADD_A wraps, while ADDS_A clamps their sum to the signed maximum, including
MIN+MIN. Signed and unsigned saturating add/subtract use their respective lane
ranges. AVE rounds the widened sum down; AVER rounds it up, including negative
signed ties. The implementation avoids overflowing a host signed integer or
requiring a 128-bit carrier for each 64-bit-lane sum.
Inputs are captured before an overlapping destination is written. F registers
share the low 64 bits of their corresponding W register.
Release 6 scalar floating writes define the low FPR view and leave the
remaining W bits unpredictable. A single-word result also leaves the FPR
high word unpredictable. Reads of defined low bytes retain their values.

LowIR accepts all 32 W registers. Source qualification is narrower and runs
before SSA/dead-code elimination. Each vector input must be initialized on every incoming leaf path. Calls and writes to the saved
F20/F22/.../F30 low views require a separate ABI proof. Without an Image, all
W20..W31 writes are refused because other o32 FPABIs preserve additional views.
The n64 profile preserves F24 through F31. Returns must retain the
captured entry RA, including when `COPY_S.W` writes RA in a delay slot. General
vector ABI and saved-FPR restoration remain future work. Both C paths use Clang's bit-precise integer support for any surviving
128-bit scalar temporaries on MIPS32.

Big-endian MSA scalar source carries a `-msa` LLVM feature and a Clang
`target("no-msa")` C constraint, including helper functions. Clang 22.1.6
miscompiles a vectorized unsigned 64-bit comparison against 32: its MSA
constant-splat bitcast emits `LDI.D 32; SHF.W 0xb1`, changing the bound to
`32 << 32`. The scalar C and optimized LLVM comparison remain correct; the
constraint prevents that instruction selection while retaining scalar
optimization. The compiler's
[constant-splat selector](https://github.com/llvm/llvm-project/blob/llvmorg-22.1.6/llvm/lib/Target/Mips/MipsSEISelDAGToDAG.cpp)
also documents big-endian bitcast limitations. This is a source-compiler
boundary, not a change to MSA instruction semantics. Little-endian and known
non-MSA images keep their existing profile.

`MIPSSourceCompiler.h` composes this constraint with DSPControl preservation.
Image-less big-endian MIPS32 source needs both; one complete target attribute
is emitted because separate declaration and pragma attributes do not compose
in Clang. LLVM functions, declarations, C source shards and helpers retain the
same constraints. The original-versus-generated source matrix includes the
`CLEI_U.D 31` case that exposed the compiler defect.

Integer permutation forms cover ILVEV/ILVOD, ILVL/ILVR, PCKEV/PCKOD, VSHF,
SLD/SLDI, SPLAT/SPLATI and INSVE in all four widths, and SHF.B/H/W. SLD
slides byte columns within each row. VSHF uses the captured old destination
as its selector and zeros lanes selected by either of bits 7 and 6.

The MSA floating-point forms in `MIPSMSAFloat.def` include arithmetic,
fused operations, estimates, conversions, classification and ordered or
unordered comparisons. FCLASS.W/D expand to integer LowIR and distinguish
all ten IEEE classes. Other forms carry their original sources, fused
destination when needed, and an ordered MSACSR effect through LLVM and both
C paths. Original-target native helpers execute the encoded FP instruction
in the caller's FP environment. A P5600 executor can bind to LowIR for
concrete evaluation. In LowIR, enabled FP exceptions commit MSACSR while preserving
the old vector destination. Native source comparisons observe the trap,
MSACSR and prior memory effects. Physical exception frames and handler EPCs
belong to the compiled program. Approximation and NaN results depend on the
target implementation.

CFCMSA/CTCMSA cover all 32 selectors. The concrete context carries MSAIR,
the writable MSACSR mask, and optional privileged partition control registers
with the number of free physical registers. Native floating-point helpers
require WRP clear because their scratch register numbers differ from the
original. The vector execution profile requires MSA enabled with CU1/FR
configured. General partitioned vector execution, disabled-unit exception
delivery and scalar FP call ABI recovery remain outside this profile.
Classic and microMIPS64r5 use n64 hard double (FP ABI 1, CPR1 size 128).
Both support the full-width memory base, COPY_S.D, COPY_U.W, INSERT.D, FILL.D
and DLSA. COPY_U.D is reserved. The concrete evaluator uses I6400 for n64
and P5600 for o32. Scalar Release 6 FPR transfers, conditional selects, bitwise
moves and CLASS use the shared low FPR views. The operation and alias rules follow the
[MIPS32 MSA manual, revision 1.12](https://docs.alexrp.com/mips/mips32_simd.pdf), sections ADDV, SUBV, CEQ, CLT/CLE, MIN/MAX,
SLL/SRL/SRA, BCLR/BSET/BNEG, MULV/MADDV/MSUBV, MAX_A/MIN_A, ADD_A/ADDS_A, ADDS/SUBS, AVE/AVER,
AND/OR/NOR/XOR, ADDVI/SUBVI, CEQI, CLTI/CLEI, MAXI/MINI,
COPY_S, FILL and INSERT. Owned execution
fixtures validate scalar results, output bytes and the ABI-preserved low FPR
views against an enabled P5600 reference. The pinned Unicorn includes fixes
for signed host-limit construction and absolute `INT64_MIN` magnitudes, and
preserves QEMU's wrapping-arithmetic build contract. Every reference lane,
saved register and regenerated result must match the independent expectation.
No unimplemented W-register API is used as an oracle.

A complete debug record layout does not by itself establish its MIPS return
carriers. Until a source entry contract binds that return, HighC keeps the
recovered result representation instead of changing between integer and
floating register banks based only on the debug type.

## Ordinary memory source qualification

LowIR preserves ordinary load/store checks and fault order, including dead load
results and loads in delay slots. HighC/LLVM/LLVMC equivalence for ordinary RAM
accesses is qualified only when every original access is valid, within accessible
storage, and aligned as required by the target. This does not cover MMIO or
architectural memory-fault delivery. Ordinary C dereferences and existing
MedIR/compiler dead-code elimination can remove an unused load: an unmapped
`LBU v0,0(a0); LI v0,1; JRC ra` faults in the original and LowIR, while generated
C may return 1. The same limitation applies to classic MIPS. This is an open
source-effect contract limitation, not a passing fault-equivalence case; the
explicit merge-load intrinsics have their separately tested effect contract.

## Tests

The owned fixtures in `unittests/lift/mips` do not contain vendor firmware.
The ELF tests construct bytes independently of the loader. Integer semantics
have mathematical expectations and a pinned Unicorn differential reference.
Control tests cover pre-slot operand capture, visible links, annulment and
independently entered slots. Pipeline tests check C/LLVM generation and target
data layouts for all four width/byte-order combinations. Merge-load tests cover
every offset, bounded memory, discarded results, base/destination aliasing and
faults. MUL tests distinguish unread HI/LO clobbers, separately restored
accumulators and invalid MIPS64 word inputs.
Partial-value tests also cover both merge orders with arbitrary old upper
words, common known-bit slices, sign extension of unknown sign bits, narrow
versus wide stores, malformed transports, partial register writes, temporary
reuse, explicit seeding, reset and preserved/volatile call state. MFHI/MFLO can
transport an unpredictable result; querying or computing with that result
still refuses it until the observed bits are overwritten.
Complete-pair source fixtures also leave the destination uninitialized, exercise
both orders at every offset with fixed and seeded random old machine values,
and compare independently assembled expected bytes. Page-edge faults check
whether the preceding merge read occurred. Branch-likely load fixtures check
that an annulled invalid-memory slot returns normally and an executed slot faults.
Bitfield tests enumerate every legal position/size and every raw five-bit field
combination using independent expectations. Shuffle tests check byte/halfword
order, sign extension, aliases and `$zero`; pinned Unicorn checks defined
boundary inputs. Source fixtures cover all 13 forms, full-width fields,
annulled invalid-word slots and retained checks for discarded results.

```sh
python3 scripts/build.py build-mips --target NeverDMIPSTests NeverDMIPSIntegerTests NeverDMIPSFlowTests NeverDMIPSSDKTests NeverDMIPSPipelineTests neverd --parallel 4
ctest --test-dir build-mips --build-config Release -L '^NeverDMIPS.*Tests$' --output-on-failure --parallel 4
```

The additional `unittests/lift/mips/roundtrip.py` runner compiles generated
HighC and LLVMC for their original targets and compares return values and
memory effects against the assembly originals in pinned Unicorn. LLVMC binds
original-image storage; either source route explicitly binds omitted original
callees. See the
[testing guide](testing.md#mips-elf-analysis-and-source-roundtrips) for setup.
A registered test is not a claim that it has passed on every host.

Use `roundtrip.py --encoding micro` for the seven microMIPS assembly leaves in
both byte orders and both C backends. The runner selects M14Kc, follows each ELF
symbol's mode bit and recompiles each result for its original target. The
BEQZ16 fixture specifies literal displacement bytes: the local-label spelling
in the tested Clang 22 assembler emitted a zero displacement. Both branch
outcomes are checked by original-target execution. Memory tests also compare
literal 16/32-bit encodings with independent byte expectations and Unicorn,
including sign extension, aliases, exact stores and failed/discarded loads.

For MIPS16, the fixed-address decoder sends detailed no-text requests directly
to the Capstone MIPS16 decoder and its shared instruction mapper. The
`mips16` and `mips16el` profiles of `neverd-mips-bench` compare this path
with the public Capstone iterator on the same bytes. Text output and skip-data
use the ordinary Capstone path. [Capstone implementation and differential tests](https://github.com/NeverSight/capstone/pull/30).

`neverd-mips-bench micromips|micromipsel capstone|decode|lift CODE REPEATS`
uses matching microMIPS options for physical Capstone/Decoder comparisons.
Decode plus lift is a separate workload. The paired regression runner continues
to compare identical classic inputs and TP-Link requests against the retained
baseline; support for new encodings is not a same-output speedup claim.

The merge-load/MUL qualification used macOS arm64 Release, integrated with
dev `e320fec5b`: 1,294 focused/shared CTest cases passed, including 169 MIPS
cases. All 200 source roundtrip groups (25 kernels, four profiles, two backends)
passed 992 normal inputs and 24 expected read-fault cases. The latter check
discarded destinations and a JALR slot fault before callee entry. HighC image
merge fixtures execute with the original image unmapped. Disposable roundtrip
objects and executables are deleted after success; sources and hashes remain.

The shared checks cover byte projection, liveness, return classification and
call contracts on x86-64, i386, ARM and AArch64. CTest used four concurrent
tests with `NEVERD_THREADS=1`; an earlier AAPCS64 source-compilation timeout
passed both in isolation and in the final run. Linux/Windows host builds and
GUI operation were not exercised. Local receipts are
`build-mips/ctest-mips-merge-final.log`,
`build-mips/roundtrip-merge-final/results.json` and
`build-mips/qualification-merge.json`.

After integrating dev `1d27c2d2b`, the Release CLI and MIPS targets rebuilt
successfully, all 169 MIPS tests passed again, and the selected firmware views
were regenerated. This follow-up covers the intervening SDK changes; the
broader and source-roundtrip results above remain tied to their recorded build.

The partial-value follow-up on dev `a72fcd510` passed 330 MIPS/shared cases.
After adding the fully unknown-destination regression, all 64 MIPS integer
cases and 691 jump-table cases passed. Six jump-table cases were skipped:
two require a compiler-generated table shape this compiler did not produce,
one requires an x86-64 Linux host, and three require unavailable QEMU user-mode
executors. The selected firmware views still emit successfully. Receipts are
`build-mips/ctest-partial-values-shared.log`,
`build-mips/ctest-partial-values-jumptable.log` and
`build-mips/partial-values/qualification.json`. The 200-group source result
above belongs to the preceding merge-load increment, not a rerun of this one.
The final integration with dev `9e7932d73` and Capstone `20a8dd5f` rebuilt the
CLI/MIPS targets, passed all 189 MIPS cases and regenerated the selected
firmware views. The broader jump-table qualification remains tied to its
recorded earlier dependency snapshot.

The complete-pair source follow-up on dev `537264cf` passed 240 roundtrip
groups (30 kernels, four profiles, both C routes): 3,832 normal inputs and 96
expected read faults. These include uninitialized destinations, both page-edge
fault orders and annulled/executed invalid-memory likely slots. The selected
Archer C7 views were regenerated successfully. The source receipt is
`build-mips/roundtrip-source-pairs-final/results.json`; the wider qualification
is recorded in `build-mips/source-merge-pairs/qualification.json`.
All 221 MIPS cases passed across the broad run and the final 69-case
pipeline/proof suite, including actual base/destination aliasing and reversed
address relations. The broader 818-case selection initially passed 808 cases;
nine timed-out generated-source matrices completed on isolated reruns (eight
through CTest, one direct run in 33 seconds). One x64/AArch64 native-hint
assertion also fails with unchanged dev production code and the MIPS proof
absent from the binary. It is recorded as an existing failure, not a passing
check. These shared results retain their original dependency snapshot.
Integrations with dev `aac568578` and then `4c57243f`, using Capstone
`8b81f225`, each passed all 221 MIPS cases and repeated all 240 source groups
with identical generated source hashes. The final build also regenerated all
selected firmware views with unchanged source hashes and verified call LLVM.
Its original source receipt was
`build-mips/roundtrip-source-pairs-shared-dev/results.json`; the integration
commands and binary hashes are in
`build-mips/source-merge-pairs/shared-dev-integration.json`. Earlier detailed
reports, including that source receipt, are retained in verified local archives.

The SPECIAL3/word-contract follow-up, integrated with dev `97f5f3797` and
Capstone `6787c2f3`, passed all 248 MIPS cases, including exhaustive raw field
admission and both endian forms of the MIPS64 word checks. All 344 source
groups passed 4,600 normal inputs, 96 expected read faults and 24 explicit
strict-word refusals. Source hashes and selected firmware C/LLVM hashes were
unchanged by the dev integration; the `ubus` call LLVM module verified again.
The current receipts are `build-mips/roundtrip-bitfields-dev/results.json` and
`build-mips/bitfield-coverage/qualification.json`. Successful temporary
objects/executables were removed; current source, hashes and compact receipts
remain. This qualification used macOS arm64 Release, not Linux/Windows hosts
or the still-unsupported profiles/extensions listed above.

The microMIPS follow-up passed all 294 MIPS tests. The broader shared-boundary,
pointer projection and metadata run selected 1,298 cases: 1,252 passed and 46
existing fixture/toolchain-dependent cases were skipped, with no failures.
All 344 classic source groups and 20 microMIPS source groups passed on macOS
arm64 Release. The micro groups cover 44 inputs across both byte orders and
both C backends. Import-memory regressions cover ordinary, partial, merge and
dynamically indexed reads; adjacent ordinary data and external parameter
storage remain admitted. Compact receipts are in
`build-mips/compressed-ase/checkpoint.json`; the roundtrip producers remove
their generated sources, objects and ELFs after their readers finish.

The initial DSP32 addition passed all 313 MIPS tests. Its shared regression
selected 1,317 tests: 1,271 passed and the same 46 fixture/toolchain-dependent
cases were skipped. All 344 classic and 20 micro source groups still passed.
The nine DSP leaves passed 72 source groups at `-O0`/`-O2` and 1,080 scalar and
post-return DSPControl observations. Receipts distinguish 24 original-model
zero-destination flag disagreements from generated-code results, which all
matched independent expectations. Standalone RA writes, module/shard target
attributes and generated helper scope have dedicated regressions. Compiler
probes separately execute guarded wide arithmetic and non-inlined helpers.
Raw results and managed cleanup receipts remain under
`build-mips/compressed-ase/` and `build-mips/roundtrip-dsp-final/`; this does not
qualify the DSP/MSA families listed as unsupported above.

The [2026-11-10 qualification](evidence/mips16e2-dsp-msa-2026-11-10.json)
records EHB/SYNC, 13 additional DSP forms and 43 additional MSA forms. It also
records the shared ABI repair found during dev integration: pair-aligned stack
arguments retain their actual reaching stores, wide lanes follow target byte
order, and missing predecessor lane evidence leaves required arguments unknown.
The final integration has separate build, dependency and executable hashes from
the performance comparison. Both C backends still produce byte-identical Archer
C7 `ubus` call-handler and discovered-function output against the baseline.

MIPS16 delay-slot queries now use the shared jump normalizer instead of fully
normalizing each scalar instruction. The performance qualification separates an
identical-dependency normalizer control from the complete feature increment,
using seven warmed, alternating pairs on the same Release baseline. It covers
short and mixed MIPS16 streams, 12 decode/lift profiles and complete firmware
requests, retaining CPU, wall, RSS and output fingerprints separately. Newly
supported forms have their own throughput measurements. Local results and a
rejected barrier-dispatch experiment remain in the ignored
`build-mips/mips16e2-next/qualification.json`; they do not establish universal
improvement or a cross-tool speed ranking.

The [system/atomic and packed-integer increment](https://github.com/NeverSight/NeverD/pull/2293)
qualifies LL/SC, RDHWR and DI/EI at their explicit LowIR state boundaries,
three packed DSP multiplies, and ASUB/SAT in all four MSA lane widths. Release
verification after the shared ABI/LLVM dev integration passed 2,002 CTest
cases with 82 host, compiler or fixture skips; all 539 MIPS cases ran. All six
source matrices passed 3,604 groups, plus 28 stateful e2 source refusals and
standalone/wide-value controls. The four Archer C7 `ubus` outputs remained
byte-identical. Original e2 hardware and native stateful source execution are
still outside the qualified domain described above.

The feature comparison retains seven warmed alternating pairs across fourteen
profiles, long/mixed compressed streams and complete firmware requests. Newly
admitted forms have separate throughput measurements. The later shared-dev
integration has its own build/products, source matrices, firmware checks and
42 matching primitive fingerprints; its timing is not inferred from the earlier
feature products. Exact receipts and compressed source evidence remain in
`build-mips/mips-system-atomic/`, including `qualification.json` and
`final-integration.json`. Test executables and one-use comparison/dependency
builds are removed after their last readers; the current CLI/SDK, incremental
cache and qualified reference library are retained.

The [CP0/PAUSE, DSP packing and MSA I5 increment](https://github.com/NeverSight/NeverD/pull/2301)
adds the bounded CP0 word views and PAUSE model above, four DSP forms and
eleven MSA immediate families in all four lane widths. Independent original
DSP/MSA instruction checks passed 7,464 observations before the source
comparisons. The full integrated Release selection passed 1,578 cases with
36 explicit host/compiler/fixture skips. The subsequent compiler-helper fix
passed all 126 MIPS pipeline cases. The later shared C integration selection
passed 1,243 cases with 73 explicit skips. The qualification and build identities
are recorded in the [qualification receipt](evidence/mips-cp0-immediate-2026-11-11.json).

The six source matrices qualify 4,724 groups. The 1,252 classic, microMIPS,
MIPS16 and MIPS16e2 groups execute on the final products; the 648 DSP and 2,824
MSA groups retain their completed execution evidence only after regenerating
all 1,736 distinct C outputs and matching complete source, input ELF,
toolchain and reference-library hashes. This is explicit reuse of identical
source evidence, not a claim that those executions were repeated. There are
also 52 stateful e2 source refusals, 24 standalone DSP execution groups,
12 external compiler feature probes, four live MSA wide-carrier groups and
four wide-storage/declaration checks. The compiler probes include DSPControl
read/write helpers under adverse `-mdsp -mmsa` defaults. All four Archer C7
`ubus` outputs retain their previous hashes.

Performance evidence separates the same-base feature comparison, long/mixed
compressed streams, newly admitted instruction throughput and the later shared
dev/source-compiler changes. Seven warmed alternating pairs retain CPU,
wall time, memory and output fingerprints; the final firmware comparison uses
20 complete requests per sample with matching snapshot layouts. These runs
do not establish universal improvement or a cross-tool ranking. Raw reports,
compiler-failure traces, recovery indexes and cleanup receipts remain in
`build-mips/mips-cp0-immediate/`; completed raw reports are compressed and
reproducible test/snapshot products are retired after their final readers.
The [CP0/MT, DSP accumulator and MSA qualification](evidence/mips-system-accumulators-2026-11-11.json)
covers the selected CP0 views, the four MT controls, CACHE/PREF ordering,
banked accumulator transfers, seven DSP dot-product families and 32 MSA rounded
shift and bit-insertion forms. The MT tests check prior control values, master
VPE permissions and execution hazards. The DSP and MSA tests compare the original
instructions and the recompiled C with independent expected values in both byte
orders. That qualification covered the cache instruction operands and execution
hazards. The later cache and MT state contracts are described above.

The MIPS16 comparison includes the original mixed instruction stream. One
multiply and two HI/LO reads now emit three additional LowIR operations to
track an unread accumulator result. A second comparison uses identical LowIR
on both versions. The firmware workload checks the Archer C7 V5 `ubus` call
handler at `0x4012d0` and the discovered functions through both C backends.
The selected LLVMC handler changed block and return layout. Running the original
handler with five modeled imports and both recompiled C views at `-O0` and
`-O2` matched all twelve input cases. The other three firmware outputs kept
their prior hashes. Local samples, build identities and cleanup receipts are in
`build-mips/mips-system-accumulators/`.

The [cache, MT, DSP and MSA qualification](evidence/mips-cache-mt-dsp-msa-2026-11-11.json)
records 18 DSP forms, 51 MSA permutations, 102 MSA floating-point forms and
both control transfers across all 32 selectors. The big- and little-endian
74Kf/P5600 runs compared 208 assembly functions with 1,664 recompiled outputs
from HighC and LLVMC at `-O0` and `-O2`. All 45,520 execution comparisons
matched, including discarded results, DSPControl, MSACSR and enabled FP traps.
MIPS16e2 cache and MT cases use the bound platform model described above.
The receipt includes the input bytes and LowIR fingerprints for the
decode/lift benchmarks. Local paired timings and the single-function Archer
C7 comparison with Ghidra are in
`build-mips/mips-cache-mt-dsp-msa/qualification.json`.

### Classic DSPR2, MSA and compressed system validation

The [DSPR2/MSA execution and performance receipt](evidence/mips-dspr2-msa-2026-11-11.json)
records both byte orders. LLVM assembled 113 classic DSP forms, all 46 DSPR2
forms and 526 MIPS32 MSA mnemonic/width combinations. NeverD lifted both
copies of each stream with matching LowIR fingerprints. The 74Kf and P5600
execution suites compared 1,552 HighC/LLVMC builds with the original ELF
across 18,080 inputs, including unaligned vector loads/stores at odd addresses.
The MIPS16e2 fixture independently assembled the board CP0 and RDHWR transfers.
Its generated MIPS16 code passed 16,640 executions against the ISA expectations.

The receipt includes paired CPU-time samples against the previous NeverD
baseline and Ghidra SLEIGH, with separate Capstone physical decode timings.
The comparison uses classic MIPS32r2/o32 DSP, MIPS32r5/o32 MSA, and compressed
MIPS16e2 r2/o32. DSP64, compressed DSP/MSA and the Release 6 DSP compact
branch BPOSGE32C have separate ISA and ABI requirements.

## Classic Release 6 instructions

Linked MIPS32r6/o32 and MIPS64r6/n64 ELF select a revision-specific integer
decoder. It covers three-register multiply, multiply-high, divide and modulo,
conditional selects, count-leading operations, bit/byte alignment, scaled and
upper-immediate arithmetic, PC-relative address generation and loads, and
compact conditional, unconditional and indirect transfers. Word and doubleword
results retain their specified GPR width. A zero divisor produces an explicit
unpredictable result. Compact links save PC+4, use the physical immediate
scale and do not consume a delay slot. A control transfer in a conditional
compact branch's forbidden slot faults on fallthrough. Lifting a conditional compact
branch requires the following instruction's bytes to check that constraint.
Surviving legacy delayed transfers retain their slot. NAL writes PC+8 before
executing its delay slot. Removed HI/LO and branch-likely encodings
cannot use the Release 2 lifter through this profile.

Release 6 also lifts signed nine-bit-offset `LL/SC` and `LLD/SCD`, and
offset-free `LLWP/SCWP` and `LLDP/SCDP`. Doubleword elements require n64.
The first GPR in a pair carries the least significant element in either byte
order. The emulator checks the full naturally aligned memory span, including
write permission on a failed conditional store. Its flat-memory reservation
model takes the target coherence granule. The two-argument overload with
`PairedTransfers=true` also binds Config5.XNP=0. An unresolved reservation or
an inconsistent same-address pairing stops evaluation. A failed comparison
against a different mapped address returns zero and leaves memory untouched.

`MFC0/MTC0`, `MFHC0/MTHC0`, n64 `DMFC0/DMTC0`, `RDHWR`, `DI/EI`,
`EHB`, `PAUSE`, `CACHE` and `PREF` retain their machine-state dependencies
in LowIR. A board supplies implemented CP0 views, including MVH support for
high-word transfers. Selected performance registers use the encoded RDHWR
selector. A cache request includes the ISA revision and full virtual address.
Source generation currently declines live reservation and board-state effects.
General privileged execution and optional Release 6 ASEs require
additional coverage. The [testing guide](testing.md)
covers the linked GNU fixtures. The encoding and execution rules follow the
[MIPS64 Instruction Set Reference Manual, revision 6.06](https://docs.alexrp.com/mips/mips64_insns_v6_06.pdf).

The [MIPS64 DSP, microMIPS ASE and Release 6 qualification](evidence/mips64-micro-r6-2026-11-11.json)
records the linked big- and little-endian corpora, per-form comparisons and
independent execution checks. Both C views were recompiled at `-O0` and
`-O2`, including the Archer C7 V5 `ubus call` handler.

The [microMIPS64 and compact R6 measurements](evidence/mips-micro64-compact-r6-2026-11-12.json)
record 779 passing tests and 636 executions of physical n64 DSP/DSPR2
instructions in GNU sim. The source tests include 144 builds of the profile
kernels and compare the Archer C7 V5 handler on 12 original and 48 rebuilt
cases. On an Apple M4 Max, the four o32 compressed instruction corpora with
matching instruction boundaries reached 5.15–5.42 million instructions per CPU
second in NeverD and 1.08–1.15 million in SLEIGH. Against the previous NeverD
build on the full microMIPS corpus, the median paired big-endian CPU time
increased by 4.23% for decode and 2.13% for lift. Individual paired timings
varied in both directions. The receipt includes little-endian results, input
hashes and the excluded SLEIGH delay-slot case.

## TP-Link firmware workflow

Start with the actual extracted ELF profile instead of assuming a device is
MIPS64. The official Archer C7 V5 US firmware selected for this work contains
387 ELF children, all ELF32 big endian MIPS. Of these, 385 declare MIPS32r2/o32;
two historical MIPS I objects remain outside the initial profile.

Firmware unpacking precedes NeverD instruction analysis. This image exposes an
XZ-compressed SquashFS filesystem directly, so tpbreak is unnecessary. For
supported encrypted formats, [tpbreak](https://afflicted.sh/blog/posts/tpbreak.html)
can help obtain the contents; it does not supply MIPS instruction semantics or
prove that modified firmware can be signed.

See [the Archer C7 analysis receipt](firmware/archer-c7-v5.md) for the official
source, hashes, extraction boundary and selected analysis target. Firmware
containers/mapping are tracked separately by [#1727](https://github.com/NeverSight/NeverD/issues/1727);
the ISA work belongs to [#97](https://github.com/NeverSight/NeverD/issues/97).


### Historical MIPS I–III scheduling

Linked classic MIPS I/II o32 and MIPS III o32/n32/n64 ELF profiles are admitted
in both byte orders. The shared physical-word catalog rejects instructions
introduced in later ISAs, release-only aliases and conflicting ABI evidence.
MIPS I/II floating profiles require paired 32-bit FPRs. MIPS III o32 ELF32
uses 64-bit GPRs with four-byte pointers and argument words, four argument
registers, and a 16-byte caller home area. GNU and Clang producers can declare
a 32-bit or 64-bit GPR size in the ABI record. Both use the historical ISA
from the ELF flags. Hard-double o32 uses paired FPRs when CPR1 is 32-bit.
A bound R4000 Status register enables doubleword operations in kernel mode
and selects SX or UX in supervisor or user mode. A prohibited doubleword
instruction takes the reserved-instruction exception before writing its GPR.
Without CP0, an o32 caller can bind `HistoricalO32DoublewordEnabled` for an
independently observed execution mode.

On these processors some results are there late: a MIPS I load's register one
instruction after the load. A compiler fills the gap, and then the code means
what it means on a later processor, which waits. Whoever reads a whole
function, the CFG builder and the fast route, takes it that way and checks its
graph for the rest (`mips::findTimingHazard`): on no way through the function
may an instruction use a result that is not there yet, by the schedule below.
A delay slot counts for the ways that run it, and what a call's slot loads
counts for the first instructions of a callee at a known address. Results are
taken as delivered where a function starts and where a call comes back, since
functions hand values over so by convention. C, LLVM IR and the fast text of a
function that passes say nothing of the timing. A function that fails is left
out, with the address of the instruction that comes too early.

For an evaluator that follows the processor, a decoder gives each admitted
I–III instruction ordered begin/retire operations, which stay in LowIR and
MedIR (`Decoder::setMIPSTimingMarks`). A branch and its executed delay slot
retire separately; a branch-likely annulled slot does not age the schedule.
Physical register reads survive lowering even when their computed result is
discarded. Call-site argument inference does not introduce physical
dependencies.

Execution requires a caller-bound `MIPSSystemContext::Historical` snapshot.
The same state can continue across basic blocks, calls and distinct emulator
instances; a function entry does not imply an empty pipeline. The schedule
checks MIPS I load delays, I–III coprocessor move and condition dependencies,
FR=0 register pairs, and the two-instruction HI/LO read-to-write restriction.
LWL/LWR may forward the preceding memory-load destination into their merge
operand, while the base register remains an ordinary read. The first MTHI or
MTLO after an unread product makes the companion accumulator unavailable.
Failed attempts do not retire or consume a delay period.

Unbound execution, including lenient constant recovery, refuses these ordered
operations, and HighC and LLVM source refuse to leave them out. Floating
arithmetic additionally requires an executor that explicitly declares the
historical ISA; the modern pre-R6 FPU does not claim R3000/R4000
floating-point exception, NaN or subnormal behavior.

For a raw historical code span, `neverd-mips-bench` accepts `mips1`, `mips2`
and `mips3`. Append `el` for little-endian bytes. The `capstone` and `decode`
stages use the same configured Capstone handle. The `lift` stage includes
the historical begin/retire operations and executed delay slots.

A historical scheduling snapshot can additionally bind a processor's CP0 state.
The R30xx and R4000 have distinct exception rules. A MIPS II CW4011 snapshot
selects its R3000- or R4000-compatible exception mode. Historical CP0 moves use
selector zero. The bound state supplies Status, Cause, EPC and an observed bad
address. Both CW4011 compatibility modes expose the aligned 32-bit ErrorEPC
through word transfers. A dependent read or exception return requires an
intervening retired instruction. In R4000-compatible mode an active ERL
selects ErrorEPC for ERET. On the R4000, ErrorEPC accepts word and doubleword
transfers, and word writes to either exception PC sign-extend to 64 bits.
A R4000 handler can update its exception level in kernel mode and prepare KSU/UX/SX
under an active exception level. Cause writes change only the software
interrupt bits. Accepted Status writes track interrupt visibility and
coprocessor usability separately. On R30xx an ordinary enable becomes
eligible after the next two instructions retire. During a disable, an old
source can still interrupt either instruction. Simultaneous changes to IEc
and IM can also expose a line masked at both endpoints. For such a pending
source, execution stops before writeback until the board supplies the
recognition result with `HistoricalSchedule::observeInterruptRecognition`.
An unchanged enabled source remains eligible throughout the window.
Register updates and hazard aging occur on successful physical retirement.

SYSCALL and BREAK enter the common exception handler, including inside delay
slots. The branch occurrence and its outcome accompany an executed slot.
R30xx shifts KU/IE into the mode stack. R4000 retains the original EPC and BD
when EXL is already set. The CW4011 also records the branch outcome in BT.
RFE restores the KU/IE stack. ERET selects EPC or the observed ErrorEPC and
clears the load-linked reservation. A misaligned R4000 return destination
raises an instruction-fetch address error after ERET restores Status. Signed
ADD/SUB and immediate forms
deliver overflow before writeback. Aligned scalar integer loads and stores
report address errors before accessing memory. MIPS II and III conditional register and
immediate traps compare at the GPR width. A true predicate records Cause
code 13 and the appropriate EPC and BD before the instruction retires. A
false predicate completes normally. A disabled coprocessor
sets the CE field. Interrupts sample the observed IP and IM bits at issue
after the corresponding write hazard. The platform can update its six
hardware interrupt lines between physical instructions. A recorded issue PC can
bind that sample to an instruction or an executed delay slot. A failed issue
preserves the sample for retry.

When an IRQ and a modeled synchronous fault belong to the same R4000
instruction, the synchronous fault supplies the exception code and the IRQ
remains visible in Cause.IP. This includes instruction fetch, scalar integer
data alignment and translation, integer overflow and trap, SYSCALL/BREAK,
unusable coprocessors and restricted doubleword operations. A successful
operand check lets the IRQ enter before a load, store or GPR write takes
effect. In an executed delay slot, EPC names the branch and Cause.BD is set.
The issue sample establishes which instruction competes with the IRQ.
Measuring the time from the CPU pin to recognition still requires a common
hardware clock for both events. Cause.IP reflects the current line levels. A line may have fallen by the time the handler reads Cause.
[R4000 exception priorities](https://www.eecg.utoronto.ca/~moshovos/ACA/R4000.pdf#page=153),
[R4000 interrupt exception](https://www.eecg.utoronto.ca/~moshovos/ACA/R4000.pdf#page=173).

A cold-reset snapshot for R30xx or R4000 supplies the unspecified register
values. The first physical instruction must come from the uncached boot ROM
at physical address `0x1fc00000`. A bound MMU snapshot checks guest
instruction fetches against physical bytes. Aligned and byte scalar integer
transfers translate through a complete 64-entry R3000A or 48-entry R4000
table. R4000 translations support even and odd pages, global pairs and
variable page sizes. With extended addressing active, mapped addresses
retain their region and all 40 virtual address bits during TLB lookup.
User, supervisor and kernel access follow the R4000 segment bounds.
For a defined `xkphys` cache attribute, the low 36 bits supply the physical
address directly. Fetching or accessing a hole in the extended address
space raises Address Error. The R4000 selects the refill vector from the
interrupted mode's UX, SX or KX bit. Extended addressing adds `0x80` to
the refill vector. A miss with EXL
already set uses the general vector and preserves EPC. Invalid entries and
writes to clean pages also use the general vector. The big- and little-endian
system tests stamp the vector actually entered in the guest ROM. In QEMU
8.2.2, a kernel miss at a low address follows UX when UX and KX differ.
The native regression checks these split settings against the R4000 rule.
[R4000 manual, chapters 4 and 5](https://www.cs.columbia.edu/~youngjin/download/MIPSR4000.pdf#page=152),
[RM5200 manual, comparison with R4000 refill selection](https://erikarn.github.io/mips/cpu/rm5200um_v3.2.pdf).

Optional Context and XContext samples preserve the board's page-table base.
R4000PC/SC revisions 2.2 and 3.0 also have a documented load-interlock
case at a page boundary that selects the general vector after an instruction
cache miss. Replaying that silicon erratum requires the pipeline and cache
state. The manufacturer's report gives no write-to-first-translation interval.
[R4000PC/SC revision errata, item 11](https://repo.oss.cipunited.com/archives/docs/MIPS/R4x00/R4000_3.0_2.2_PC_SC_errata.pdf#page=3).

The big- and little-endian R4000 guest ROMs map two pages with identical
low 32 bits, fill both translations, rewrite the high tag with `TLBWI`,
then read and execute from the replacement frame. A guest exception handler
reads the full EPC to identify the executed virtual page. This tests access
order. Measuring elapsed hardware cycles requires a trace that records the
TLB write and the first use of its new physical frame on the same clock.
[R4000 manual, segment tables 4-1 through 4-5](https://techpubs.jurassic.nl/library/manuals/2000/007-2489-001/pdf/007-2489-001.pdf#page=98).

On an N64, the registered `TLB64Execute` probe maps two 16 KiB pages
with the same low address bits. The high page returns 64 and its low alias
would return 32. The author reports zero failures in the hardware run.
NeverD replays the two distinct instruction words through an R4000 MMU
snapshot in both byte orders.
[VR4300 probe](https://github.com/thelemmy/nemu64-test/blob/c918c15794bcc80483352e50905bec43025f739c/src/tests/tlb64/mod.rs#L630-L710),
[registered cases](https://github.com/thelemmy/nemu64-test/blob/c918c15794bcc80483352e50905bec43025f739c/src/tests/testlist.rs#L1128-L1129),
[hardware run](https://github.com/thelemmy/nemu64-test/commit/c918c15794bcc80483352e50905bec43025f739c).

The snapshot executor leaves non-sign-extended addresses in 32-bit mode,
reserved `xkphys` cache attributes and extended user addresses above the
low 2 GiB under ERL unresolved. TLB management instructions, reverse-endian
user data, cache-isolation data accesses and CW4011 MMU behavior also need
additional processor-specific evidence.

On a 40 MHz R3000 DECstation 5000/240 running Mach 3.0, the IOASIC counter
measured a first-level user TLB miss handler at 10 CPU cycles with a
page-table load that hit in cache and 30–40 on a cache miss. On a 100 MHz
R4000 SGI Indy, the Calibrator's pointer-chasing experiment reported a
46-cycle TLB miss penalty. Both measurements include work beyond the TLB
write. Neither timestamps the first fetch or load that sees the new mapping.
[Bala et al., table 1](https://www.usenix.org/conference/osdi-94/software-prefetching-and-caching-translation-lookaside-buffers),
[CWI measurements, SGI Indy “boktor”](https://homepages.cwi.nl/~manegold/Calibrator/DB/boktor.pdf).

The Monster monitor on an R2000 DECstation 3100 timed software markers at
the entry and exit of TLB miss handlers. On the SGI POWER 4D/340, a bus
monitor recorded cache misses on four 33 MHz R3000s with 60 ns timestamps.
The SGI kernel emitted the TLB index, virtual and physical page numbers, and
process ID through additional uncached reads. Neither record pairs a TLB
array write with the first translation using that entry. A first use that
hits in cache can be absent from the SGI bus trace.
[Nagle et al., section 3.1](https://tnm.engin.umich.edu/wp-content/uploads/sites/353/2021/03/1992.12.SoftwareTLB_Management.pdf#page=3),
[Torrellas et al., section 2.2](https://courses.grainger.illinois.edu/CS533/sp2025/reading_list/10a.pdf#page=2).

The R6000 power-on diagnostic writes a translation with `SCACHE`, reads the
mapped virtual address and compares the result with an uncached physical
alias. On this processor the full translation resides in secondary-cache
SRAM. The diagnostic identifies the mapping and readback but supplies no
timestamps for the entry update and its first use.
[R6000 cache design, slides 16–20](https://old.hotchips.org/wp-content/uploads/hc_archives/hc02/2_Mon/HC2.S1/HC2.1.3.pdf#page=8),
[TLB write routine](https://github.com/calmsacibis995/RISC_os-src/blob/acfe9c314eedb635713ed5ebd31c00e09bec2eb0/SA/diags/pon/pon_tlb_6000.s#L85-L107),
[power-on readback](https://github.com/calmsacibis995/RISC_os-src/blob/acfe9c314eedb635713ed5ebd31c00e09bec2eb0/SA/diags/pon/pon_vm_6000.c#L149-L167).

For R4000PC/SC revisions 2.2 and 3.0, item 27 of the silicon errata puts
`TLBWR` in a taken branch-likely delay slot, followed by `NOP` and `ERET`.
The R4000 guest test uses that sequence in both byte orders. A probe miss
installs a new frame. A hit annuls the write and retains the old frame.
Different trap instructions identify the first mapped fetch. A separate
return to unmapped ROM checks the value of the first mapped load.
The native lifter test checks fetch and load against successive MMU snapshots.
The erratum specifies instruction order and the guest runs report architectural
results. Neither supplies the clock edge at which the physical TLB changed.
[MIPS R4000PC/SC errata, item 27, pp. 5–6](https://repo.oss.cipunited.com/archives/docs/MIPS/R4x00/R4000_3.0_2.2_PC_SC_errata.pdf#page=6).

The VR4300 cross-page probe maps adjacent 4 KiB virtual pages to physical
frames separated by an intervening frame. The probe expects `v0 = 0x300`
after a taken branch at offset `0xffc` executes the odd page's delay slot
and its target.
The native regression replays the branch in both byte orders. It checks the
old and replacement slots against distinct physical words, then invalidates
the odd page and checks the fault address, branch EPC and Cause.BD. The MMU
snapshots identify which frame the slot used. The time of the TLB write on
silicon remains open.
[VR4300 split-page probe](https://github.com/lemmy-64/n64-systemtest/blob/196f5421173220eb2f63a7a99c64795dc0ea0698/src/tests/tlb/cross_page_exec.rs#L112-L129).

The N64 test maintainer reports a full hardware run with zero failures in
3,935 cases. That revision registers the split-page branch test. Its separate
timing group uses CP0 Count and expects one CPU cycle for a single `TLBWI`
or `TLBWR` in the measured code. The timing group is opt-in and the run
summary gives no per-case samples. Neither case records when a replacement
entry became visible alongside the first access that used it.
[N64 hardware run](https://github.com/thelemmy/nemu64-test/commit/c918c15794bcc80483352e50905bec43025f739c),
[registered tests](https://github.com/thelemmy/nemu64-test/blob/c918c15794bcc80483352e50905bec43025f739c/src/tests/testlist.rs#L1106),
[TLB timing cases](https://github.com/thelemmy/nemu64-test/blob/c918c15794bcc80483352e50905bec43025f739c/src/tests/timing/mod.rs#L517-L546).

IDT's HP16500 listing for an R3051 shows three boot ROM reads. The first
fetch at physical `0x1fc00000` supplies a jump, the read at `0x1fc00004`
supplies its NOP delay slot, and the target at `0x1fc00220` supplies
`lui v0,0x10`. Relative to the first read, the other two appear at 760 ns
and 1.52 µs on that setup. The regression replays the captured words in
both byte orders against the physical ROM addresses. The listing leaves
the board's byte order and the time of reset release unspecified. The R3051
hardware manual specifies that the CPU samples reset release against a
falling SysClk edge and requests the vector word on the sixth rising edge
after detection. The analyzer listing begins at the read.
[IDT application note AN-93, figures 1 and 2](https://ftp.zx.net.nz/pub/micro/wumips/79R3041/71256SA/849.pdf),
[R3051 hardware manual, chapter 10, Reset Behavior](https://stuff.mit.edu/afs/sipb/contrib/doc/specs/ic/cpu/mips/r3051.pdf#page=131).

Tektronix's TMS 420 example labels bus sample 0 as reset initiation.
The first external ROM read at `0x1fc00000` carries a 480 ns timestamp.
The jump, NOP delay slot and target load set `v0` to `0x20100000` in
a software replay of the three displayed words in either byte order.
The probe latches groups at different times and stores one state per bus
cycle. HP's R3900 note illustrates separate bus and program-counter
captures and gives calculated cross-trigger delays for a 75 MHz clock.
The two examples leave the physical reset-release-to-fetch,
TLB-write-to-first-use and IRQ-pin-to-acceptance intervals open.
[Tektronix TMS 420, figure 2-1 and table 2-4](https://download.tek.com/manual/070982600.pdf#page=31)
and [HP 5965-1529E, pp. 2–3](https://hpwiki.mcguirescientificservices.com/_media/application_notes%3A5965-1529e.pdf#page=2).

The ACIS Mongoose, an R3000 implementation, has a separate microboot
configuration read at virtual address `0xbffffffc` before it sets the PC
to the reset vector `0xbfc00000`. Its memory map omits a TLB. The design
documents this ordering without a sampled interval.
[MIT ACIS boot hardware, section 5.2.3](https://acisweb.mit.edu/acis/sprelim/hardware.html).

On Stanford's FAST board, an oscilloscope recorded the R3000's 25 MHz
system clock, its instruction-request output and the FPGA's instruction-ready
signal. Three uncached bus reads are visible. The instrument captured a
steady-state read every three clocks (120 ns). The trace omits reset release
and the internal fetch stage, so it gives no reset-to-first-fetch interval.
[Davis et al., figure 5](https://www.microsoft.com/en-us/research/wp-content/uploads/2005/11/DASCMP2005_FAST.pdf#page=7).

Crescent Heart recorded reset release and the first boot instruction read on
the same asynchronous logic-analyzer timebase for two MIPS III processors.
Each interval starts at the rising edge of `ResetB` and ends when the CPU
first presents the read on its external bus.

| Processor | First request in figure 5.1 | Time from reset release | Range read from the published pixels |
| --- | --- | ---: | ---: |
| R4300 | `PValidB` falls on the first `ReadReq` | 200 ns | 196–204 ns |
| R4600 | `ValidOutB` falls on the four-byte read of `0x1fc00000` | 64 ns | 62–66 ns |

The R4300 capture also shows the ROM response `0x0bf00158`. Its cursors at
238 and 598 ns identify the request and response transactions. The first
request edge precedes the 238 ns cursor. On the R4600 the CPU holds the
request while the board is busy. The ranges reflect the resolution of the
published waveforms. Board wait states, pipeline fetch and instruction
retirement are separate events. Figure 4.3 of each manual supplies the boot
jump, delay slot and target words used by the big- and little-endian lift
tests. The tests bind the ROM at its physical addresses and check each
instruction through the MIPS III unmapped reset segment in both byte orders.
The compatible R4000 reset profile supplies the test's initial CP0 state.
[R4300 probe manual, figure 5.1](https://archive.org/download/manualzilla-id-5722005/5722005.pdf#page=47),
[R4XXX probe manual, R4600 figure 5.1](https://web.archive.org/web/20030728054757id_/http://www.c-h-s.com/r4xxxps.pdf#page=58).

To reproduce the intervals, download both linked manuals and run the
[waveform reader](../unittests/lift/mips/historical-reset-capture.py) with
Python and PyMuPDF. It checks each PDF's SHA-256 and reports the signal name,
edge polarity and pixel bracket for each endpoint, plus their separation in
nanoseconds. The [expected measurements](../unittests/lift/mips/historical-reset-capture.expected.json)
record the readings from both figures.

```sh
python3 unittests/lift/mips/historical-reset-capture.py r4300ps.pdf r4xxxps.pdf
```

The R3051 debug interface exposes instruction-cache address bits during idle
bus cycles. The tag is sampled half a clock after the index. IDT documents
that stalls, including micro-TLB misses, can produce erroneous addresses and
that the interface does not signal exception recognition. Figure 11.1 gives
the signal timing. A physical reset-to-fetch or interrupt measurement still
requires a capture with both endpoints.
[IDT R3051/2 hardware user's manual, chapter 11](https://www.bitsavers.org/components/idt/risc/1992_IDTR3051_R3052_RISController_Hardware_Users_Manual_Rev1.3_19920821.pdf).

A separate PlayStation logic-analyzer observation identifies the boot ROM
timing change after the BIOS writes the memory controller. The fetch at
`0xbfc00014` still uses the reset wait states, and `0xbfc00018` uses the
new setting. The report gives the two fetch addresses without a timestamp
for CPU reset release.
[PlayStation bus investigation, Memory Control](https://github.com/psx-spx/psx-spx.github.io/blob/386f231a2176/docs/memorycontrol.md#L60-L74).

The hardware regressions compare a little-endian DECstation 5000/133 load
with its console instruction, EPC, fault address and exception fields. The SGI
IP12 and IP20 PROM reports identify the vector and access direction. Their
tests use representative load/store instructions and constructed TLB contents.
These captures do not time reset release, a TLB write, or the external IRQ
edge against the instruction clock.
[DECstation R3000A console](https://mail-index.netbsd.org/port-pmax/2011/04/21/msg000100.html),
[SGI IP12 console](https://mail-index.netbsd.org/port-sgimips/2018/08/26/msg000766.html),
[SGI IP20 R4000 console](https://mail-index.netbsd.org/netbsd-bugs/2018/08/13/msg058468.html).

DEC measured interrupts on a DECstation 5000/200 running ULTRIX 4.2A. A
TURBOchannel option recorded its interrupt assertion on a 25 MHz clock. In
one refresh-synchronized run, 35% of 21,342 samples reached the device
handler's timer read in 283 cycles (11.32 µs). In a separate run the option
timestamped a write from a probe just after exception entry. Figure 9 places
most of those writes within 20 cycles of assertion. That interval includes
board delivery, exception entry, and the probe write. The experiment does
not resolve the instruction at which the CPU recognized the input.
[DEC PRL Research Report 19, sections 3.1–3.2, figures 6 and 9](https://ftpmirror.your.org/pub/misc/bitsavers/pdf/dec/tech_reports/PRL-RR-19.pdf#page=16).

On a Tandem R4400, CITCAT used a hardware branch counter and uncached
exception-handler stores of EPC and Cause to locate the interrupted
instruction. The capture omitted the originating interrupt signal. Its
instruction boundary therefore has no corresponding pin-edge timestamp.
[Rose, section 4.3](https://charltonrose.com/citcat/msthesis/msthesis.pdf#page=31).

Tektronix captured an R3000/A exception in its DAS 9200 reference memory.
Figure 4-10 shows the interrupted instruction stream at sample 703 and the
general vector at sample 709. The display omits the interrupt input. In the
separate timing acquisition, the six-bit input group stays at `0x37` throughout
samples 137–159 in figure 5-1. Figure 5-2 displays the exception signal and
a 530 ns trigger-to-cursor interval. Neither figure locates an input edge
against CPU recognition. The original reference memories are named
`R3000_Demo` and `R3K_Timg_96`. The 92DM74 application disk also uses
`R3K_Timg_96` for a module setup and a display format. The reference-memory
file holds the channel samples.
[Tektronix 92DM74, figure 4-10](https://download.tek.com/manual/070809000.pdf#page=70),
[figures 5-1 and 5-2](https://download.tek.com/manual/070809000.pdf#page=80).

The same `R3000_Demo` acquisition shows two synchronous `SYSCALL` instructions
at physical addresses `0x1fc14994` and `0x1fc14998`. The analyzer measured
190 ns from each instruction sample to the first general-vector instruction
at physical `0x80`. The two sample pairs are 1645–1651 and 2281–2287.
For the first pair, the six relative timestamps are 30, 30, 30, 40, 30
and 30 ns. At sample 1651 the probe reports `INST_RUN/EXC1W` and
`0x3c1aa000` (`lui k0,0xa000`). The timestamps have 10 ns resolution.
The regression replays both instruction pairs in each byte order and checks
the exception PC, vector and resulting `k0`. The physical observations start
at software traps. Measuring external IRQ recognition still requires the CPU
input transition in the capture.
[Two recorded intervals, figure 4-6](https://download.tek.com/manual/070809000.pdf#page=59),
[individual samples, figure 4-11](https://download.tek.com/manual/070809000.pdf#page=72).

The HP E2401A R3000 inverse-assembler disk contains three HP 16500 analyzer
setups with labels for reset, interrupt and exception signals. All three
contain channel configuration and symbols. None contains an acquisition
record with the interrupt edge and CPU recognition on a common clock.
[HP E2401A disk image](https://ftpmirror.your.org/pub/misc/bitsavers/test_equipment/hp/logic_analyzer_preprocessors/inv_asm/R3000.IMD),
[original disk label](https://ftpmirror.your.org/pub/misc/bitsavers/test_equipment/hp/logic_analyzer_preprocessors/inv_asm/R3000.jpg).

IDT gives separate R3051/2 pipeline latencies to the general exception
vector while the pipeline runs. A direct, externally synchronized interrupt
takes one cycle and an internally synchronized input takes two. A stalled
pipeline defers recognition. Table 1 gives 4–25 cycles from assertion to
service entry for the example priority handler with code and stack in cache.
A physical pin-to-recognition measurement still needs
the CPU input transition and an identifiable recognition event on the same
timebase. NeverD accepts the observed interrupt state at an instruction boundary.
[IDT application note AN-131, table 1 and Pipeline Latency, pp. 103–104](https://ftp.zx.net.nz/pub/micro/wumips/79R3041/71256SA/861.pdf#page=1).

The VR4300 test ROM also compares back-to-back writes that assert and clear
a software interrupt with a sequence that inserts one NOP. The latter checks
that EPC identifies the clearing instruction. Both sequences drive Cause
from software, so the recorded instruction boundary carries no CPU-pin time.
[VR4300 software interrupt probes](https://github.com/thelemmy/nemu64-test/blob/9a8b9f7d94ee2f6f57d7feed70c98c22cdc30e6c/src/tests/exception_instructions/mod.rs#L641-L748).

On a little-endian Sony SCPH-5501 (PRId 2, US ROM 3.0), the
`irqsio` memory-card reports give the instruction count between enabling
Status.IEc with IP2 pending and exception entry. All 18 trials in three
distinct reports retired two instructions. The handler sampled Status
`0x40000404` and root counter 2 at 54–68 clocks. The regression checks
the retirement count, exception vector and Status using representative
instructions. The timing of the electrical IRQ pin was outside this probe.
[Board and test description](https://psx.wiki/tests/irqsio/),
[card-b](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-b/irqsio/14IEX.txt),
[card-g](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-g/irqsio/14IEX.txt),
[card-g3](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-g3/irqsio/14IEX.txt).

In a separate `14IEX` trial, root counter 2 interrupts a three-word loop.
Each of the three card reports records the same 16 EPC/BD pairs for timer
targets 100 through 115. Five entries have BD set. At a branch and at its
delay slot the saved EPC is word 2 relative to the mode write. Only the slot
sets BD. The other instruction saves word 1. Both endian encodings of a
representative loop reproduce those three exception states when the input
is supplied at the observed instruction boundaries. The board ran
little-endian. The reports record handler state and timer settings without
an electrical timestamp for the CPU interrupt pin.
[Original card report, timer loop](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-b/irqsio/14IEX.txt).

In the two linear timer sweeps, each report lists 16 settings, 100–107
and 150–157. Across all 48 observations the handler's timer 2 reading
exceeds the programmed compare value by 35–46 system-clock counts, with a
median of 40. For each column, subtract its programmed target from the
reading to the right of `@`. The value to the left counts instructions.
These are timer and handler measurements on the board's counter.
[Timer sweeps on card-b](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-b/irqsio/14IEX.txt),
[card-g](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-g/irqsio/14IEX.txt),
[card-g3](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-g3/irqsio/14IEX.txt).

The same board's `04IP2` probe reads Cause after a peripheral write with
IEc cleared. Enabling the pending source in I_MASK, or acknowledging it
in I_STAT, changes the sampled IP2 after two intervening NOPs. Forcing
the source in DICR first changes the sample after four NOPs. The separate
DICR-to-handler experiment retired eight instructions. Replaying those
device-triggered paths requires a model of the PlayStation interrupt controller.
[Cause.IP2 samples](https://psx.wiki/tests/raw/20260927T0000Z-5501a-card-b/irqsio/04IP2.txt).

Sony's DTL-H2700 tutorial capture records two VBLANK rising edges, at
zero-based samples 1 and 566104. The first subsequent samples with BIOS
`/CS2` and sub-bus `/RD` both asserted are 19 and 566128. Both reads show
`0xc2035c` on address pins A23–A0. The observed intervals are 18 and 24
sample clocks. The four recorded peripheral IRQ inputs stay high throughout
the 1,131,520 examined frames. The recording has no channel for the CPU's
interrupt recognition, internal fetch, or TLB write.
[Sony's analyzer technical reference, p. 1](https://psx.arthus.net/sdk/Psy-Q/DOCS/Devrefs/tech205.pdf#page=9),
[signal assignments and PAD format](https://github.com/psx-spx/psx-spx.github.io/blob/1e53a60b7e1f62e73b0d710250e52216150617b6/docs/psxdevboardprotocol.md#pa-capture-frame-format).

Run the [capture reader](../unittests/lift/mips/historical-pa-capture.py) on
`psyq/PA/DATA/TUTO3.PAD` from the [archived SDK](https://psx.arthus.net/sdk/Psy-Q/PSYQ_SDK.zip).
It verifies the file hash and excludes the trailing 1,024-frame block, in
which all 128 inputs read high. Including that block creates an extra VBLANK
edge. The [expected readings](../unittests/lift/mips/historical-pa-capture.expected.json)
include the PAD frame count and both pairs of sample indices.

The CW4011 integration is described in the
[LSI L64364 ATMizer II manual, chapter 4](https://www.ic72.com/pdf_file/l/123798.pdf).

The timing rules are based on the
[R3000 family manual](https://cgi.cse.unsw.edu.au/~cs3231/doc/R3000.pdf)
and [R4000 manual](https://www.cs.columbia.edu/~youngjin/download/MIPSR4000.pdf).
Independent instruction replay qualifies valid integer values, not the timing
behavior of a historical physical processor.

### The PlayStation 2's R5900

An ELF32 file whose flags name the R5900 (`EF_MIPS_MACH_5900`) with MIPS III
is admitted little-endian, for EABI with 64-bit registers as the console's
own tools build it (`Arch::MIPS64EABIEL`), for n32 (`Arch::MIPS64N32EL`),
or for o32 in 32-bit mode as Clang builds for `-march=r5900`
(`Arch::MIPS64O32EL`). GNU tools' ABI record must name the R5900's
instructions as the extension of the ISA (`AFL_EXT_5900`). Any other machine
flag is still refused. EABI passes eight integer arguments in `a0`–`a3` and
`t0`–`t3`, named floats in `f12`–`f19`, which it counts apart from the
integer registers, and the rest in words of eight bytes from the stack
pointer, with no home area; addresses are four bytes and the stack is
aligned to eight. A record wider than a word goes by reference, which the
record placements do not describe.

The processor's instruction set (`mips::r5900StandardInstructionAvailable`,
shared by the decoder and the lifter) is MIPS III's without doubleword
multiplication and division, `LL`/`SC` and their doubleword forms,
`LDC1`/`SDC1`, the doubleword moves of coprocessor 0 and the formats of
double precision and long words, with MIPS IV's `MOVN`, `MOVZ` and `PREF`.
It interlocks HI and LO and has no load delay, so its code carries no marks
of timing and the default route lifts it. Every word GNU binutils names for
the Emotion Engine decodes by name (`mips::r5900OwnMnemonic`): its own
instructions, its breakpoint and performance counter registers, the vector
unit's macro instructions with their destination masks, the moves, loads
and stores of the vector unit's registers, and the branches on coprocessor
0's and 2's conditions, which have delay slots. A word that sets a field
its form leaves clear has no name.

`mult` and `multu` that name a destination, `madd` and `maddu`, which also
write it, the second multiply/divide pipeline (`mult1`, `multu1`, `div1`,
`divu1`, `madd1`, `maddu1` and the moves of `hi1` and `lo1`) and `lq`/`sq`
are lifted as the PCSX2 interpreter defines them; a division by zero traps,
as MIPS III's does in the default route. The registers are 128 bits wide:
the GPRs hold their low halves and `mipsreg::upper` their high halves,
which `lq` and `sq` move with the low ones from the address without its low
four bits; instructions of MIPS I–IV leave the high halves as they were, as
that interpreter writes only the low halves. The multimedia instructions
whose lanes QEMU's TX79 translator defines are lifted lane by lane on the
two halves: `psub` and `padd` of words, halfwords and bytes without
saturation, the signed `pcgt` and `pceq` that set a true lane's bits,
`pand`, `por`, `pxor`, `pnor`, `ppacw`, `pextlw`, `pextuw`, `pextlh`,
`pextlb`, `pcpyld`, `pcpyud`, `pcpyh` and `prot3w`. So are those whose
lanes the PCSX2 interpreter defines: the signed and unsigned saturating
`padds`, `psubs`, `paddu` and `psubu`, `pmax`, `pmin`, `pabs` with the most
negative number's magnitude the greatest, the shifts `psll`, `psrl` and
`psra` of halfwords and words and `psllvw`, `psrlvw` and `psravw`, `plzcw`,
`ppach`, `ppacb`, `pinth`, `pinteh`, `prevh`, `pexeh`, `pexew`, `pexch`,
`pexcw`, `pextuh`, `pextub`, and `pmfhi`, `pmflo`, `pmthi` and `pmtlo`,
which move the 128-bit HI and LO, pipeline 1's above pipeline 0's, with
the five formats of `pmfhl` and `pmthl`, `pext5`, `ppac5`, `padsbh`, the
lane multiplies `pmultw`, `pmultuw`, `pmadduw`, `pmulth`, `pmaddh`, `pmsubh`
and `phmadh`, the divisions `pdivw`, `pdivuw` and `pdivbw`, whose zero
divisor traps as MIPS III's division does, and the shift-amount register:
`mtsa`, `mtsab` and `mtsah` set it in bytes, `mfsa` reads it, and `qfsrv`
shifts rs above rt right by its bytes. `sync.p` is SYNC's encoding with its
type 16 and is lifted as that SYNC. `pmaddw` and `pmsubw`, whose high words
the interpreter derives from a multiply error it emulates, and `phmsbh`,
whose odd words it gives as undocumented, `ei` and `di`, the vector unit's
instructions, coprocessor 0's registers, the TLB instructions, `ERET`,
`CACHE` and the branches on coprocessor 0's and 2's conditions are refused
by name. `PREF` lifts as on other MIPS cores, whose source the C writer
refuses.

The floating-point unit holds 32 registers of single precision, an
accumulator (`mipsreg::FPAccumulator`) and one condition
(`mipsreg::FPCondition`). Its moves, loads and stores, `abs.s`, `neg.s`,
`mov.s` and `c.f.s` are lifted as the bits they move. Its arithmetic is not
IEEE 754's: it rounds toward zero and has no infinities, NaNs or denormals,
an exponent of all ones being an ordinary number. Each arithmetic
instruction, the multiply-adds of the accumulator, `max.s`, `min.s`,
`rsqrt.s`, the conversions and the comparisons included, is lifted as one
native operation (`neverd_r5900_add_s` and its family) that C and LLVM
output run on the processor's own unit, the instruction words written out
so that no assembler needs to know them: an accumulator it reads is put in
place with `suba.s` of zero and one it writes is read back with `msub.s` of
zeros, both exact. A comparison writes the condition, which `bc1f`, `bc1t`
and their likely forms test; FCSR, which nothing else the lifter takes
reads, is refused by name through `cfc1` and `ctc1`. `sqrt.s` takes its
operand from ft and leaves fs clear, as the processor's manual has it; with
fs set, as GNU as writes it, it is refused by name. The unit has no
doubles, long words or rounding conversions, and those words do not
decode.

o32 code on the 64-bit registers saves the return address and the
callee-saved registers with word stores and restores them with
sign-extending word loads; the default route does not yet take those as
the prologue and epilogue, so it refuses such a function for a return
target it cannot prove, or leaves a saved register's incoming value
undefined and traps where it is stored. EABI and n32 code saves and
restores whole registers, which the default route reads as it reads n64's.

### Historical MIPS IV and V

Linked classic n32/n64 ELF files can select MIPS IV or MIPS V in either byte
order. `e_flags` and `.MIPS.abiflags` must agree about the historical architecture
level; this level is separate from the MIPS32/MIPS64 release number. Historical
profiles reject modern ASE declarations, compressed mode and NaN2008 evidence.
The shared availability catalog gates physical words before decoder fallbacks
and at direct lift entry, including after decoder reuse. It does not imply that
every architecturally available instruction has a semantic implementation.
Trapping arithmetic, privileged operations and reservations retain the limits
listed above. For MIPS IV/V o32, ELF loading and static relinking preserve
32-bit pointers and the 64-bit register architecture in both byte orders.
Instruction decoding and lifting for these two o32 profiles require separate
qualification. I–III scheduling has the execution and reconstruction
boundaries described above.

IV admits the implemented integer and scalar COP1/COP1X slice; V additionally
admits paired-single and LUXC1/SUXC1. ROTR, EXT, MFHC1 and other release-only
forms cannot enter through a Capstone alias. The historical SLL-to-zero words
later used for EHB and PAUSE keep their original shift semantics. IV condition
branches and conditional moves read the conditions from FCSR; V also admits
FCCR/FEXR/FENR. Floating execution uses the existing pre-R6 computational
contract after historical instruction admission, including legacy NaNs,
rounding, sticky flags and enabled exceptions. It does not substitute Release 6
floating behavior or establish a historical physical-CPU timing model.
The paired-single decoder supplies missing pack, unpack, shuffle and alignment
operand records while retaining the physical instruction for lifting.

`profile-roundtrip.py --historical-isa 4|5 --historical-abi n32|n64` assembles
original historical ELF profiles, then executes their HighC and LLVMC outputs
at O0/O2. Clang 22 lacks a MIPS V code generator: the V source check uses its
MIPS IV scalar code generator and the semantic helpers' original PS words.
GNU as assembles that unedited output for V, so both original and rebuilt ELF
headers and ABI records retain V. The receipt records source, code-generation
and rebuilt ISA separately.
The original-instruction reference is the pinned compatible MIPS64r2 FPU;
physical MIPS IV/V hardware is not qualified. The availability rules follow
[MIPS IV ISA revision 3.2](https://www.infania.net/misc1/sgi_techpubs/techpubs/007-2597-001.pdf)
and the historical notes in
[MIPS64 Volume II revision 2.50](https://0x04.net/~mwk/doc/mips/MD00087-2B-MIPS64BIS-AFP-02.50.pdf).

The [2026-11-15 historical qualification receipt](evidence/mips-historical-2026-11-15.json)
records 940 original ELF profiles, 3,760 source builds and 163,440 executions
across both ABIs, byte orders, C views and optimization levels. The LowIR
arithmetic matrix adds 264,576 original-instruction comparisons. These results
qualify the stated slice, not full historical ISA coverage.

### Classic Release 2 scalar FPU

The scalar FP owner admits classic pre-R6 COP1/COP1X with explicit register-mode
evidence: o32 FP64 (GNU FP ABI 6) or n32/n64 hard double (ABI 1) establishes
FR=1. o32 hard double (ABI 1) with 32-bit CPR1 evidence establishes FR=0.
Conflicting CPR1 widths, EF_MIPS_FP64 with FR=0, and FR=0 under Release 6 are
rejected. FPXX and integer-only images do not establish an FPR mode. Both GPR
widths and byte orders share the instruction owner. Historical MIPS I–III
profiles remain outside this profile. Pre-R6 microMIPS uses this semantic owner
with the separate physical encoding and source qualification described above.

FR=0 LowIR retains 32 independent physical FPR words. Doubles join the even
register's low word with its odd partner's high word in either byte order;
a single write preserves the partner. Double operations and memory accesses
reject odd register operands, and long fixed-point, paired-single and
LUXC1/SUXC1 encodings are refused. Source projection combines physical words
into even-register ABI carriers before SSA. Unknown incoming scratch words
remain explicit until the byte-use proof establishes that they are unobserved.
Neither this projection nor parameter inference initializes machine registers.

FR=1 paired-single supports ADD/SUB/MUL, ABS/NEG, all 16 paired comparisons,
and COP1X MADD/MSUB/NMADD/NMSUB. Both lane exceptions are combined before
writeback. Comparisons require an even condition selector; MOVF/T.PS selects
the two lanes independently. MOV/MOVZ/MOVN, CVT.PS.S, CVT.S.PL/PU,
PLL/PLU/PUL/PUU and ALNV.PS preserve their specified bit patterns. ALNV
requires a low-three-bit offset of zero or four for a defined result; other
offsets produce explicit unknown bits. Decoder adapters retain the original
bytes and fill Capstone's missing PS forms using the shared catalogs.
Native PS source round trips currently use n64 integer argument/result carriers.
Native MIPS32 PS execution and PS vector calling conventions are not qualified.

`MIPSLegacyFloat.def` extends the common scalar operation catalog with legacy
ABS/NEG, the 16 S/D predicates and COP1X MADD/MSUB/NMADD/NMSUB. Together with
the shared arithmetic and conversion forms there are 109 operations. Unlike
R6 ABS/NEG, the legacy forms can raise Invalid. Comparisons write their selected
FCC0–FCC7, preserve the other condition bits and retain FCSR exception effects.
The bound scalar executor must match the ISA revision; the Unicorn adapter uses
MIPS64R2_GENERIC for these operations, including o32. This binding supplies an
FPU, while LowIR owns GPR width and FR=0 pairing; 74Kf does not implement PS. A pending enabled exception
commits FCSR and suppresses destination writeback. This is an explicit reference
CPU policy, not an assertion that all implementations produce identical NaNs
or reciprocal estimates.

Register/control transfers, MOV.S/D, MOVF/T in GPRs and FPRs, and MOVZ/N.S/D
have explicit rules. An untaken FP move preserves the full destination;
a taken word write leaves its high word unpredictable. BC1F/T and their likely
forms snapshot the selected FCC before the slot, including a slot that writes
FCCR. A false likely branch annuls that write.

LWC1/LDC1/SWC1/SDC1 and LWXC1/LDXC1/SWXC1/SDXC1 check natural alignment before
memory or register effects. LUXC1/SUXC1 instead clear the low three effective
address bits, as specified for FR=1. The existing source-domain checks for
alignment and initialized memory continue to apply.

HighC and LLVMC preserve the arithmetic and control operations with native
target assembly and reuse the scalar ABI and byte-provenance checks described
below. No host floating-point evaluation substitutes for the target's FCSR.
The pinned Unicorn includes [the scalar legacy ABS/NEG exception fix](https://github.com/NeverSight/unicorn/pull/28)
and [the paired-single sign/exception fix](https://github.com/NeverSight/unicorn/pull/29).
Its [MSVC target configuration fix](https://github.com/NeverSight/unicorn/pull/34)
also restores the natural-alignment checks already enabled by Unix builds.
The [native Windows receipt](evidence/mips-msvc-reference-alignment-2026-11-15.json)
records the failing previous reference, three passing corrected runs and the
R6 unaligned-memory control.
The independent sign tests distinguish pre-R6 arithmetic NaN behavior from R6
bit operations, including enabled Invalid exceptions and preserved destinations.
The rules follow [MIPS64 Volume II, revision 2.50](https://0x04.net/~mwk/doc/mips/MD00087-2B-MIPS64BIS-AFP-02.50.pdf).
The [qualification receipt](evidence/mips-classic-fp-2026-11-14.json) records
the bit/exception comparisons, both source projections and the o32/n32/n64
fixed, variadic and indirect call roundtrips in both byte orders.
The [FR=0 and paired-single receipt](evidence/mips-fr0-paired-2026-11-15.json)
adds physical register-pair observations, PS lane/exception checks and FR=0
source ABI roundtrips. It records the historical ISA and legacy DSP64 gaps
separately from the qualified profiles.

### Release 6 scalar FPU

Classic and microMIPS scalar FP use a common COP1 semantic owner in both GPR
widths and byte orders. The 98 arithmetic, conversion and comparison forms
include fused MADDF/MSUBF and all 22 implemented mask predicates in each FP
width. Classification, selectors, register transfers and FP memory accesses
also have explicit lift rules. Classic BC1EQZ/BC1NEZ retain their delay slots.
The microMIPS BC1EQZC/BC1NEZC forms have halfword-scaled compact targets.

The ordered arithmetic intrinsics carry numeric FPR bit patterns and preserve
FCSR dependencies. A caller-bound Release 6 scalar FPU executor supplies
implementation-specific results. The optional Unicorn adapter selects
MIPS32R6_GENERIC or I6400, restores the supplied FCSR, and executes the original
operation. An enabled exception commits Cause state and suppresses the FPR
destination. FIR/FCSR and the FCCR/FEXR/FENR views are explicit control effects.
An unavailable implementation or unpredictable control write stops evaluation.

HighC and LLVMC retain native COP1 operations through volatile assembly,
including ambient FCSR and enabled exceptions. Their source qualification
requires initialized FPR bytes on every incoming path and an explicit FR=1 ELF
profile. Scalar float/double parameters and results follow o32 FP64 or
n32/n64 hard float. The o32 fixed FP prefix uses f12/f14 and consumes aligned
integer word positions. N32 and n64 share argument positions between a0–a7 and
f12–f19. Floating overflow values start at the lowest addressed bytes of their
stack slots in either byte order.

Complete declarations bind integer, pointer and floating operands before SSA.
This includes scalar-only signatures and `void(void)` in o32, n32 and n64.
For local callees, including private functions, an exact-entry declaration from
the loaded image's authenticated debug reader supplies the same contract as a
fixed C prototype.
Names-only information, unknown return types, variadic declarations and custom
parameter locations do not establish this fixed call contract.
Integer/pointer/void signatures do not require a floating-point profile. An
unspecified, soft-float or FPXX profile still does not authorize floating
arguments, floating results or FPR accesses. Call descriptors are checked in
either case. A reader that keeps each FPR as eight bytes, as the fast
decompile route does, may ask the decoder to read o32 FPXX code that leaves
the odd single-precision registers alone as FR=1
(`Decoder::setMIPSFPXXAsFR1`, `MIPSImageMetadata::hasScalarFPXXABI`): such
code means the same under either mode, and an instruction that names an
odd-numbered FPR is then not lifted. The default pipeline does not ask, so
FPXX establishes no FPR mode for it.

An explicit import declaration takes precedence. For selected GNU ELF
imports, `gnuScalarPrototype` supplies argument and result widths when
no declaration was selected. In particular, `strlen` and `strnlen` return
unsigned `size_t`, while `read` and `write` take a `size_t` count and return
signed `ssize_t`. These types, `long` and the original `off_t` all have the
pointer width. The distinction matters on n32, where registers are wider
than pointers. Comparisons such as `memcmp` still return a signed `int`.

For `fread` and `fwrite`, both input factors and the returned element
count are unsigned `size_t`. The offset in `fseek` and the result of
`ftell` are signed `long`. File descriptors, character arguments and
stream status results use `int` even in n64. A call of `clearerr` or
`rewind` has no result.

The GNU declaration of `free` takes one pointer and has no result. A
returning call with a validated void scalar signature clobbers v0. On a
path around the call the register may still hold its incoming value. A
join of these paths does not define a result. A write after the join, for
example `li v0,7` before a return, still supplies the result on both paths.

The GNU declarations of `strcpy`, `strncpy`, `strcat`, `strncat`, `memcpy`,
`memmove` and `memset` return their destination. The return-link check
can therefore trace a published pointer through a bound call after it
proves the destination, the other arguments and the target independent of
the current frame. A patched import or a user prototype does not establish
that relation. The call and its actual result remain in the source.

For a copy into the frame the write range still has to leave the saved
link intact. With or without a declaration, the check follows the writes
of a0 and a2, including those in the delay slot. For n32 it matches the
low word of each bound operand to the same full register definition.
The exemption applies only to the destination of a bounded byte transfer.

The GNU message lookup routines can return catalog storage or the original
message when no translation is available. The call must be bound to the
original import. Check every incoming argument, including both messages
of a plural lookup and the target-width unsigned long count. A message
in the current frame cannot qualify the result as external storage.
The C writers retain the original function and argument list even when
glibc supplies forwarding macros in optimized builds.

For GNU byte searches the result may be an interior pointer into the
first argument. Its exact offset and a possible null result still come
from the call. A caller can publish the result only after the frame
analysis accounts for every input. The character in `strchr`, `strrchr`,
`strchrnul`, `memchr`, `memrchr` and `rawmemchr` is an `int`. The bounded
memory searches take a `size_t` count. The two strings in `strstr`,
`strcasestr` and `strpbrk` are pointers. For `memmem` each pointer has
its own `size_t` length.

The GNU accessors `__errno_location`, `__ctype_b_loc`,
`__ctype_tolower_loc` and `__ctype_toupper_loc` return the address of
library storage for the calling thread. Use the startup table's declaration
only for a verified import with no arguments and a pointer-sized result.
The caller may publish that address. A ctype table pointer still requires
a load from the returned address at run time.

The six integer conversions from `strtol` through `strtoumax` take a
string, a pointer to the end pointer and an `int` base. The result of
`strtol` or `strtoul` has the width of `long`. The signed and unsigned
`long long` and `intmax_t` variants return 64 bits in all three ABIs.
The offset and result of `lseek64` are both signed 64-bit values.

On o32, `lseek64` takes a file descriptor in a0, an offset in a2/a3 in
target word order and an origin at sp+16. The a1 slot is padding. The
result occupies v0/v1. On n32 and n64 the three arguments occupy a0, a1
and a2, and v0 holds the whole result.

For a typed import loaded through the global pointer, the pipeline proves
the linked slot address from the entry value of t9 on every incoming path.
It requires an unmodified caller and slot and preserves the runtime load
and indirect call. On n64 the entire eight-byte address identifies the
slot. On n32 and wide o32, a register call can carry a four-byte pointer
sign-extended by `lw`. The early call analysis checks the original load
width and retains its location. A zero-extended word or a doubleword load
does not establish this ELF32 pointer.

A load before a branch or in its executed delay slot can supply a later
call. Each path to the call must carry the same slot. An annulled slot
contributes no load on its skipped edge. The target of `jalr` is captured
before its own delay slot, even when that slot writes a different value
to t9. On o32 the call can use this evidence before the ABI clobbers GP.

With 32-bit o32 registers the caller can also save its computed GP in a
private frame word. A reload after a call uses that word only if all paths
agree on the save. The word must lie above the four argument homes at the
stack pointer the callee sees, including any adjustment in the delay slot.
The call must use an unmodified GNU import with its original fixed register
arguments and must not write through caller pointers. This covers string
comparisons and scalar queries such as `getpid`. Stores outside the frame
can invalidate the import itself. An overlapping store to the saved word
invalidates later reloads without changing a value already in a register.

HighC names the import only when the observation still reaches the call.
At a PHI it checks the load and the intervening memory effects on each
incoming edge. A possible intervening write keeps the captured operand
even when the original slot supplies a signature.

The fast route can name a call through t9 when each immediate predecessor
leaves it a load of the same import. It checks stores and other effects
after each load and before the call, including the call's delay slot.
A store to the stack or to known bytes outside the slot leaves the
import alone. A store to any byte of the slot, or through an unknown
pointer, keeps the captured operand. Replacing t9 in the delay slot
does not redirect the call.

For o32 the first outgoing stack argument and a saved gp can occupy
the same offset. Once the local callee's argument count is known, the
fast route rechecks the slot before attributing a result to a later
call through that gp. A bound GNU `free` leaves no result to forward.
The check keeps independent writes to v0 and reads by the caller.
When a delay slot leaves part of an address in v0 on the path around
the call, the other path must use that same definition. A lone high
immediate must also match the ELF displacement from the function to gp.

For an untyped direct n32 or n64 call, the original callee can establish
that an integer argument register is never observed before a full overwrite
or return. This holds only if every path agrees. A read in a delay slot, a
store of the register or a call that could forward the value prevents the
proof. The saved-link check can ignore that register at this call while
still checking every later use. The argument list can drop a trailing
clobber at a join only when the corresponding entry register is unread.
A later argument retains its position. The proof supplies no bound on
stack arguments and says nothing about floating registers.

For a captured PIC call through an original import slot, the check can
limit the implicit reads to a fixed prefix of integer registers. This
requires the original nonvariadic GNU declaration, matching scalar carriers
and a slot that could not have been replaced before the load. A later read
can still observe another entry register. It does not establish a required
argument on a path that already crossed the call. Selecting only the
caller uses the same checks for the omitted callee and its imports.

For a variadic call, supply the prototype and the promoted types of the
unnamed arguments at its original call occurrence. O32 passes even named
floating arguments of a variadic call in the integer argument slots. N32 and
n64 retain FPRs for named FP arguments and use integer slots for unnamed
arguments. An indirect call keeps the runtime target operand.

A floating result uses f0. Integer results use v0, or v0/v1 in target word
order for an o32 64-bit result or an n32/n64 128-bit result. Narrow integers
retain their declared signedness. Both signed and unsigned 32-bit results are
sign-extended in n32/n64 registers. A pointer uses its ABI width, and a void
call defines no result carrier. Direct and indirect tail transfers preserve
the complete integer result register; n32's four-byte pointer width does not
narrow its eight-byte result carrier. Direct tail calls also retain the full
machine address width, so an explicit source prototype binds the same call
occurrence as an ordinary MIPS64 call. The ABI preserves the low eight bytes of even
F20–F30 on o32 and n32, or F24–F31 on n64. Unqualified FP profiles, unknown
call types, aggregate results and general saved-FPR restoration require
additional evidence. The register assignments follow the
[SGI n32/n64 calling convention](https://techpubs.jurassic.nl/library/manuals/2000/007-2816-005/sgi_html/ch02.html).

An unframed classic ELF function can also return the integer result of a
direct jump to another independently identified procedure without a prototype.
The proof checks the incoming link and stack pointer on every path, including
delay slots. It keeps loads and their possible faults. An earlier call, store,
opaque effect, write to either register, or patch in either procedure prevents
this inference. The final return must use the exact value produced by the
transfer. A guessed entry is insufficient.

A conditional branch or straight-line fallthrough into another procedure
can end in a synthetic call and return. This pair has no instruction bytes
at the destination. For unframed classic ELF code, both procedures need
independent entry symbols. The proof checks the branch operand and both
successors, any straight-line prefix before the destination, and the exact
call and return operations. A path starting at the caller's entry can
also fall through after ordinary instructions. The synthetic pair alone
cannot establish the transfer.

For a conditional callback in an unframed classic ELF procedure, a delayed
`jr $t9` can forward a full integer word when the call site has a fixed
signature with register arguments. The jump captures `$t9` before the delay
slot, while the callee sees arguments after the slot. The caller needs an
independent function entry and unchanged SP and RA on every path. The check
rejects a missing signature, a lost target snapshot or a narrowed return
carrier. In particular, an n32 integer word still occupies eight bytes.

Natural C record transport for o32, n32 and n64 is classified in
`neverd/ir/MIPS/SourceRecordABI.h`. Each piece records its offset in the object,
its register or stack slot, and its position in the carrier. On o32 every
record result uses caller-provided storage and the callee returns its address
in v0. The private machine body captures v0 at the return, including when a
callee saves the address before a loop and writes its last byte in the return
delay slot. Large n32/n64 results use caller-provided storage and leave v0
unspecified. A typed call passes the original result address as LLVM `sret`.
The saved-link check accounts for every byte that the result writes into a
private frame, including the last byte of a short final word. An o32 double or long long
alongside a record uses an aligned pair of physical words. Both C backends
recombine the words in target order for the single typed argument. An o32
record can also split a field across argument registers and stack words. Its
LLVM call includes the unused alignment word when the flattened record needs
eight-byte alignment after an odd number of slots. An n32 record word retains
all 64 data bits when the source pointer width is 32. LLVMC handles the
nonstandard integer funnel shifts that LLVM creates when packing byte fields.
A by-value parameter keeps every physical operand live through C emission.
An indirect call may use its caller’s frame for a hidden result when its
address derives from the authenticated incoming stack register.
Both C emitters can build
a typed entry around a recovered body
when the machine inputs match the declared layout. The return can occupy
one register, a pair of GPRs or FPRs, or the caller's storage. A short final
word uses only the object's remaining bytes, including on big-endian targets.
When the body takes the address of a stack-passed record, the stack slots
that hold that object share one backing store. A byte loop can update its
partial final word before a later load, including in a hidden-result callee.
Direct calls and explicitly typed indirect calls retain the register bank and
byte offset of each independently placed field. A result written in the
return delay slot is captured before SSA loses its physical register name. Reconstructing a source type requires an
explicit local declaration or matching debug information and a complete
by-value field layout. An eight-byte union of `double` and an unsigned
64-bit integer retains its C type for arguments and returns in either member
order. n32/n64 carry its bits in the integer argument and result registers;
o32 uses an aligned argument pair and a caller-provided result address.
The local C declaration supplies alignment. DWARF-only value conversion
requires explicit eight-byte alignment because packed and natural unions can
have identical member DIEs. Other union shapes retain their display types.

When HighC reconstructs a record from individual arguments or result words,
it initializes nested structures and arrays in the enclosing member's type.
Field reads through a declared record retain its member names through nested
anonymous structures and array elements.

A nonleaf's saved link is accepted only when exact reaching stores preserve
the original RA and mode, its slot lies outside the callee's complete outgoing
argument area, and no argument or other store exposes the private frame.
For a call with a bound scalar signature, an integer or floating-point
result can supply numerical bytes to a spill once the call target and
all arguments have independent non-frame origins. This covers only the
declared result width. Pointer results require a separate proof of origin,
such as the imported destination and message contracts above. A spill
must still leave every saved-link byte intact.

An untyped PIC call can observe argument-register writes that reach it,
including its delay slot and loop backedges. On n32 and n64, a full-register
equality guard can qualify a forwarded result on that edge. A later call with a
declared by-value record still checks the pieces selected by its own signature.
A store after either call must preserve every byte of the saved link. For example,
a single unsigned field that fills an ABI slot occupies one argument GPR,
including a four-byte slot on o32. A four-byte integer field in an eight-byte
n32 or n64 register uses its high half on big-endian machines and its low half
on little-endian machines when passed or returned as a record. A caller may
sign-extend that field after the call. The saved-link analysis follows the
field's sign byte and leaves the unused half unproven, including after an
unaligned word load with an implementation-dependent upper word.
Saving the incoming frame pointer or another frame address does not expose
the frame when every byte of that spill remains private at every call.
A merge load from caller-owned input can supply a record argument when both
the memory bytes and the retained register bytes exclude the private frame.
For a merge store into a private stack slot the analysis follows each written
byte in target order. A write covering even one saved-link byte invalidates
that byte's previous value. A merge store to an output pointer requires
evidence that the stored bytes cannot expose the private frame.
For record callers that copy an argument into a private stack buffer in a
counted loop, the proof follows the loop's actual byte addresses and bound.
When a declared callee writes its result into a known private stack buffer,
the analysis checks the exact result bytes before tracing other frame uses.
A call with an unknown frame effect, an uninitialized private byte or an
overlapping write to the saved link prevents this reconstruction.
The shared call-stack proof computes that intersection using complete outgoing
argument slots. An unknown call SP, an external store or a frame-derived call
argument cannot obtain this exception.
Byte provenance ignores unread upper FPR bytes; stack arguments require their
own reaching-store proof. A validated alignment guard preserves computed stack
addresses and reaching stores; malformed guards and opaque effects invalidate
that evidence. This also qualifies the aligned pre-R6 floating stores used for
outgoing overflow and variadic arguments. A validated MIPS64 word check in
the caller preserves bytes already stored for a typed indirect call on the
execution path that reaches it.
In n32, an eight-byte saved link can survive a declared call beside a four-byte
pointer spill, including word-sized or doubleword-sized stack adjustments.
Unknown call-stack state and writes overlapping that link slot still fail
qualification.

For GNU ELF signal-set routines, a local `sigset_t` can be borrowed for a
call without exposing the saved link. This requires an original import with
the matching fixed signature at each returning call, private caller stores,
and a known outgoing area. An unconditional failure with no successor at
the end of a separate path cannot reach the saved-link reload. Its target
still needs a provenance check, and the function gets no write boundary
that another caller could reuse. Both mask arguments are checked after the
delay slot. Each frame buffer must start outside the outgoing area, have
unsigned-long alignment, and end at or below the first byte of the saved
link. The user-space object occupies 128 bytes on o32, n32 and n64. A
non-frame output that could replace an import slot is allowed only at the
last call of a terminal block. In n32 the low word of a proven frame address
and a direct access to that location share the same C storage.

Function-scoped instruction mode is preserved, including physical microMIPS FP
assembly. LLVMC copies floating views of integer storage as object bytes;
ordinary C assignment would change these bit patterns numerically.

The independent GNU/LLVM encoding fixtures cover both byte orders. Original
execution covers classic MIPS32/64 and physical microMIPS32/64. The pinned
generic microMIPS64r2 model executes signed and unsigned doubleword products
and quotients through HI/LO, leading-bit counts and the DSBH/DSHD permutations.
[Pre-R6 execution tests](https://github.com/NeverSight/unicorn/pull/38).

I6400 supplies the classic 64-bit reference. The pinned Unicorn fork adds a
[generic microMIPS64 R6 model](https://github.com/NeverSight/unicorn/pull/23)
using its existing QEMU micro decoder; it is not a claim about I6400 hardware.
The 112 FP forms execute their original micro bytes in both GPR widths and byte
orders, with finite values, NaNs and rounding changes. Reference tests also
cover double transfers and compact FP branches. Its [native doubleword decoder](https://github.com/NeverSight/unicorn/pull/24) also executes physical integer
encodings directly: 21 forms, 18 wide/signed operand pairs and both byte orders
are compared against NeverD, including every GPR and next PC. The test
executes above 4 GiB with Status.KX and an identity-mapped virtual address
space. A doubleword load/store at 0x100040000 must copy eight bytes while
leaving the page with the same low address bits at 0x40000 unchanged.
Fixed call round trips use explicit classic o32 and n64 FR=1 profiles in HighC
and LLVMC at O0 and O2: single/double precision, an integer parameter after an
FP entry parameter, nine-argument overflow, and a floating call argument after
an integer (including o32 register pairs). Word, pointer and void callees
make the upper bits of n64 results and FCSR side effects observable. Each
rebuilt caller is compared with the original for result bits, FCSR, SP, RA
and ABI-preserved FPRs. The [execution receipt](evidence/mips-micro64-fp-calls-2026-11-13.json)
records 224 rebuilt callers and 4,480 comparisons, including signed and
unsigned narrow arguments observed at the full width of the register.
Single-precision result inference follows the arithmetic operation rather than
the FPR container. A final source byte-use proof may canonicalize unread upper
bits; stores, calls, preserved registers and observed return bytes block that
proof. A full replacement in the same block also proves an earlier return
register definition cannot supply the implicit result; explicit reads of that
earlier value remain observable. LowIR and analysis-only MedIR retain the
original unpredictable state.

Discovery keeps the detail-off decode path: a delayed-unit snapshot never reads
Capstone's retained but unpopulated operand allocation. MIPS lifting uses the
physical bytes, so discovery does not need to enable operand detail merely to
avoid a stale operand count. Repeated SDK requests and poisoned detail counts
exercise this boundary separately from instruction semantics.

Single-instruction MIPS decoding uses the static Capstone entry for classic and
compressed profiles. The streaming iterator supplies the operand and text
reference. Historical admission, Release 6 forbidden followers and NeverD ASE
adapters still run at their profile boundaries.

With assembly text disabled and detail enabled, classic MIPS I–V and Release
2/5 can map common scalar encodings without building printer operands. The
fixed-address decoder uses Capstone's regular instruction and implicit-effect
tables. For word loads and stores the DSP predicate selects the same mapping
as the generated decoder, including its instruction groups. Unaligned loads
and stores use the generated decoder. The public iterator is the comparison
for IDs, groups, register effects, physical bytes and alias state.

The baseline for decoder measurements is
bcef8d07e1, with matched Release compiler and dependency inputs except for
the intentional Capstone revision change. The paired driver defaults to the four
classic Release 2 profiles from its `.def` catalog. Optional profiles are selected
explicitly. MSA64, legacy DSP64, scalar FPU validation and nine-pair compressed
decode/lift results are recorded in
[the MSA64 and scalar FP qualification receipt](evidence/mips-wide-fp-2026-11-12.json).
