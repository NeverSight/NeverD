# x86 instruction support audit

The original decoder census starts from `f17f944a7` (the merge of
virtualization support in
`367df5693`) and the pinned Capstone revision
`1d29fa3c00c916e62e23c3da7bc0cc35d2cf4c44`. Its targets were NeverD’s
i386 and x86-64 lifters. The mixed-mode execution profile below also runs
original real-address and virtual-8086 instructions.

The `dev` integration also adopts the decoder update in `cb6678521`, using
Capstone `b9048c860493ce8511f4d535526495ff273c7641`. The original audit baseline
above and the integration verification below are recorded separately.
The floating-point follow-up also integrates `39d727a54`, with Capstone
`ed51c6cbeb198c2a2d72412c8571f160ec37c30a`. The integration includes
the Windows type/ABI update merged in `5a3354cad`.
Before publication, `c17776c92` also advances the decoder to
`9d458aa76ce3b294d6ffea9f16a5b5d0cd2a6eae`.
The November 22 integration at `d45fe8b1fb` uses Capstone
`aa095ef5688bfc49b8ba0c5e5a7648faa7ed6877`. Its
[four-platform decoder contract](https://github.com/NeverSight/NeverD/actions/runs/45107341681)
passed 131/131 checks on Linux x64 and 130/131 on each of macOS arm64,
Windows MSVC and Windows clang-cl; the one explicitly unavailable check on
those platforms requires a POSIX x64 host to observe x87 hardware behavior.
The following `dev` pin, `372fbd2d967c5023371a12e0e406f8be2ec84ae5`,
corrects the dedicated i386 writer for base-only SIB operands. Its
[four-platform contract](https://github.com/NeverSight/NeverD/actions/runs/45114911896)
again passed 131/131 on Linux and 130/131 on each other platform, with the
same explicit POSIX x64 hardware skip. The change is in Capstone's output
writer; NeverD's mixed-mode execution qualification is recorded separately.
At the integrated `074c7618f6` source, NeverD's local instruction-coverage,
decode-detail and no-index SIB suites passed 7/7, 6/6 and 9/9 respectively
against this pin.
The next `dev` pin, `3a67e7f8ff2fc6265dc86c115c7989e47c8a7ee2`, passed
the [four-platform contract](https://github.com/NeverSight/NeverD/actions/runs/45324143563):
131/131 on Linux x64 and 130/131 on macOS arm64, Windows MSVC and Windows
clang-cl, with the same explicit POSIX x64 x87-hardware skip. At integrated
`d7c5338cf5`, NeverD's three local decoder suites passed 7/7, 6/6 and 9/9
against this pin.
The later `dev` pin `17d578259c044cad6ade810870f2aa1e7d33724a` adds
standalone x86 batch formatting. Its
[four-platform contract](https://github.com/NeverSight/NeverD/actions/runs/45339485141)
passed 131/131 on Linux x64 and 130/131 on macOS arm64, Windows MSVC and
Windows clang-cl; each non-Linux job explicitly skipped the POSIX x64 x87
hardware case. At integrated `106f1921bf`, NeverD's same three local decoder
suites passed 7/7, 6/6 and 9/9, and its VMRUN C export retained both hosted
source hashes.
The `a02363b36b` integration adopts Capstone `75dded738b11353eb9aa5fa07b249f4acabfc33f`,
which corrects masked scalar vector-move access metadata. Its
[four-platform contract](https://github.com/NeverSight/NeverD/actions/runs/45342565427)
passed 132/132 on Linux and 131/132 on macOS arm64 and both Windows compilers;
the one explicit skip on each of those platforms requires POSIX x64 x87
hardware. Both local SDKs passed the three NeverD x86 decoder suites
(7/7, 6/6, 9/9) at this exact pin.
The following `dev` pin `d3dcfa80afcb4d0786308a2938659998c54a1453`
changes only Capstone's MIPS scanning and printing. The
[four-platform contract](https://github.com/NeverSight/NeverD/actions/runs/45346520785)
again passed 132/132 on Linux and 131/132 on the other platforms with their
single POSIX-x64 x87 skip. At `1bfbe32497`, both local SDKs repeated the
22 x86 decoder checks and exported the same two VMRUN C sources.
The next pin, `8347e89a4e9a9e1618009fb8a496e335e857d00f`, corrects
mask-register memory-store access metadata. At integrated `9a1252f88b`,
both SDKs passed 25/25 local x86 decoder checks, including the three APX
KMOV cases, and retained the hosted VMRUN source hashes. The
[merged-source qualification](evidence/x86-mode-smm-sgx-events-2026-11-21.json)
also records 243 complete mode-execution and 27 selected SMM/SGX/event
software passes per SDK. NeverC supports x86-64 and AArch64 sources, both
64-bit, and rejects i386, i686 and x32. NeverD uses the x64 NeverC compiler
for these generated host bodies.

The [four-platform contract](https://github.com/NeverSight/NeverD/actions/runs/45348733110)
passed 132/132 on Linux and 131/132 on macOS arm64 and both Windows
compilers. Each non-Linux job skipped only the declared POSIX-x64 x87
hardware case; the decoder and ARM-detail artifacts retain their hashes in
the merged-source qualification.

## Mixed-mode execution, SMM, SGX and asynchronous events

The original-byte protected and compatibility executor accepts fully encoded
`0F B9 /r` UD1 forms without LOCK/REP prefixes, including address-size
overrides. It authenticates the shared ModR/M, SIB and displacement grammar,
then delivers `#UD` at the original instruction PC without reading the encoded
memory operand. Truncated and trailing forms fail clearly. Independent Intel
KVM comparisons cover code16/code32 and CPL0/CPL3 under both legacy and PAE
paging. Generated protected C dispatch is exercised with x64 Clang and x64
NeverC at O0/O2. The
[Intel instruction reference](https://cdrdv2-public.intel.com/835757/325383-sdm-vol-2abcd.pdf)
specifies the unconditional exception and absence of memory effects. The
processor-specific UD0 fetch boundary remains a separate profile; this change
does not claim byte-identical generated UD1 machine code.

UD0 now has an explicit original-byte fetch profile. On the qualified Intel
i9-13900H, the P core fetches the encoded ModR/M address and reports a page
fault when it crosses an absent page; the E core reports `#UD` after the opcode
without fetching that address. The executor accepts either bound behavior,
retains the original instruction PC and never reads the encoded data operand.
An unbound profile or incomplete ModR/M binding for the complete-fetch profile
fails clearly. KVM comparisons cover code16/code32, CPL0/CPL3 and legacy/PAE
paging on each core type. The protected C dispatcher exercises both profiles
through x64 Clang and x64 NeverC at O0/O2. The
[Intel instruction reference](https://cdrdv2-public.intel.com/774492/325383-sdm-vol-2abcd.pdf)
also documents that some processors decode UD0 without ModR/M; callers must
bind the target processor rather than infer this choice from the host.

The [UD0 and integration qualification](evidence/x86-ud0-fetch-and-integration-2026-11-24.json)
binds the P/E-core KVM comparisons, both SDKs' full paging and mode suites,
and the latest `e6e6ac13df` generated-C and selected software regressions to
their exact source commits and report hashes. The hosted
[`test_mac_intel` run](https://github.com/gmh5225/test_mac_intel/actions/runs/45371725990)
passed 37 of 38 selected cases at `eff781e8b3`; the remaining original-mode
KVM case skipped because that runner could not open `/dev/kvm`. All three
hosted SGX probes found zero EPC sections, so native enclave execution and
the final LLVM release remain unqualified.
At `c3663bdafa`, both SDKs' complete generated-C suites pass 265/265 after
adding a cross-page UD0 source case. Each Clang/NeverC O0/O2 lane checks twelve
code16/code32, profile and address-form combinations, including SIB and disp32,
for the original fault PC, vector and CR2. The report digests are in the
same qualification record.
The [current code64 UD0 qualification](evidence/x86-code64-ud0-fetch-2026-11-24.json)
records the NeverD dev commit, LLVM r8 and NeverC revisions, P/E-core original
comparisons, full r8 paging result and separate REP watchpoint runs with their
required group boundaries. The merged dev revision passed all 247 P-core
paged tests with its bound group profile. LLVM r8 was released and pinned
independently for MIPS before this code64 change; it does not qualify a final
x86 release.
The code64 paged continuation also admits the measured `67 UD0` address-size
form. Both hybrid CPU classes retain their existing #UD versus instruction-fetch
#PF choice, and generated HighC/LLVM-to-C uses the original fault PC.
The [address-size override qualification](evidence/x86-code64-ud0-addr32-2026-11-24.json)
records the P/E original-CPU matrices, full paging run and exact dependency and
report digests.
The earlier [prefix qualification](evidence/x86-code64-ud0-prefixes-2026-11-24.json)
covered all 703 zero-to-two-prefix forms decoded by Capstone, excluding LOCK.
The [November 25 length qualification](evidence/x86-code64-ud0-length-2026-11-25.json)
measured the P core's ModR/M fetch and the E core's opcode-only behavior for
longer prefix sequences. The code64 paged continuation now also accepts LOCK
within the thirteen prefixes before `0F FF`. A separate CPU binding covers
fifteen prefixes and fourteen followed by `0F`. On both measured cores an
inaccessible byte within the first fifteen causes #PF. Once those bytes are
accessible, #GP(0) occurs at the original RIP. A matching enabled execution
breakpoint takes precedence over fetch when RF and SS inhibition permit it.
Software enclave execution preserves the interrupted RIP in the SSA across
AEX and ERESUME. A CPL3 virtual-interrupt conflict also precedes breakpoints
and fetch for ENCLU, RSM and HLT in the mixed-mode executor.
[Original CPU and generated-code qualification](evidence/x86-code64-prefix-faults-2026-11-28.json)

| Execution domain | Verified behavior |
| --- | --- |
| Real, virtual-8086, protected, compatibility and 64-bit code | Control-register and far transfers, task gates and nested IRET, Intel SYSENTER and SYSEXIT, and original-IDT fault frames. An incoming task or a backing pause preserves the completed stores and the original restart point. |
| Software SMM | SMI enters private RAM and RSM restores firmware edits. The processor’s long-mode capability selects the 32-bit or 64-bit KVM save map. Both 512-byte images were compared with original KVM execution. |
| Software SGX | Initialized x64 TCS, EPCM, SSA, EENTER, EEXIT, ERESUME, AEX, debug opt-in, EXINFO and AEX notification. A nested handler repairs a saved divisor and retries the original instruction through both C emitters. Software EGETKEY and EREPORT validate EPC operands and retire against a bound key platform. SGX2 EACCEPT, EMODPE and EACCEPTCOPY update the imported EPCM and page contents. A processor with SGX256 can execute EGETKEY256 and EREPORT2 against a bound platform. EVERIFYREPORT2 authenticates the complete MAC prefix on a processor that enumerates leaf 8. |
| Asynchronous events | Fixed APIC interrupts, NMI, SMI, machine checks, threshold-triggered CMCI, and INIT/SIPI retain their priority, inhibition and acceptance across CPU transitions. A guest-programmed local TSC deadline can expire at HLT and remain pending through SMI and RSM. |

NeverD emits host C for x64 Clang or x64 NeverC. Other x86 compilation targets
use Clang. NeverC checks its native 64-bit ABI in the driver, translation
profiles and embedded frontend. Its six x86-64/AArch64 target controls passed
and nine 32-bit or ILP32 targets were rejected across all four translation
profiles. [Compiler and x86 guest receipts](evidence/x86-code64-prefix-faults-2026-11-28.json)

At `5646cd6173`, each of the LLVM r12 and r17 builds passed all 62 selected
mode, SMM, SGX and event tests locally. The complete execution suite passed
274/274 on each of the Intel P and E cores for both SDKs. Each SDK also passed
265/265 generated-C tests, 133/133 export tests and 859/861 paging tests. The
two remaining paging cases require a KVM CPU exposing LA57.

At `eb9ed90195`, each SDK passed the same 62 selected tests with Capstone
`8e33b3ed6e` and the x64 NeverC binary used on the hosted AMD systems. Six
ptrace branch checks passed. The two VMRUN C exports matched the inputs
executed on those AMD systems byte for byte.

The three designated Actions runners
reported zero EPC sections and executed zero native enclave cases. The Linux
software job passed 60 of 62 tests. Its two original-CPU comparisons received
`EACCES` opening `/dev/kvm` in the test executables, including isolated repeats.
The local KVM runs completed five mode-transition comparisons and eight deadline
comparisons. Intel’s signed simulation enclave independently exercised key and
report operations and resumed two divide faults at the original instruction.
[Qualification record](evidence/x86-code64-prefix-faults-2026-11-28.json) · [Runner discovery](https://github.com/gmh5225/test_mac_intel/actions/runs/46144355081) · [Independent KVM repeats](https://github.com/gmh5225/test_mac_intel/actions/runs/46145102623) · [Signed enclave simulation](https://github.com/gmh5225/test_mac_intel/actions/runs/46139290670)

At `2e999385dc`, the r12 and r17 builds each passed all 70 selected tests locally.
Each build read the upper eight bytes of the generated 256-bit key through HighC
and LLVM-to-C with Clang and x64 NeverC at O0 and O2. The two original KVM
SMM save maps also matched all 512 bytes apiece. The RSM retirement tests
covered nine combinations of save-area and branch-step state.
[Software results and hardware observations](evidence/x86-sgx-256bit-2026-11-28.json)

At `d3f236e236`, both SDK builds passed all 76 selected tests locally with
x64 NeverC `6d63a76bd6`. Each passed all 286 mode tests on each of the P and E
cores, all 265 generated-C tests and all 133 export tests. Each passed 859 of
861 paging tests. The two skips require a CPU that exposes LA57. On the hosted
Linux runner, 73 of 76 selected cases passed and three KVM comparisons skipped.
[Hosted software run](https://github.com/gmh5225/test_mac_intel/actions/runs/46164278006) · [Per-test counts and software authenticator vectors](evidence/x86-sgx-256bit-2026-11-28.json)

The merged dev revision `764a88f8d6` passed the same 76 cases locally with r17
and reproduced both VMRUN C exports. The hosted run passed 73 of 76. Immediately
before the first isolated comparison, the launching process read KVM API
version 12. That test received `EACCES` opening `/dev/kvm`, as did subsequent
probes and isolated tests. Local KVM completed five mode-transition comparisons,
eight timer comparisons and both SMM save maps.
[Merged-source workflow](https://github.com/gmh5225/test_mac_intel/actions/runs/46165445785)

The production submodule and SDK tag select LLVM r12. The r17 candidate produced
the eight VMRUN objects and images used in the hosted AMD runs. Release
qualification still requires native enclave execution on a machine with usable
EPC. Processor-specific SMM state needs a hardware comparison. The SGX software
executor starts with initialized EPC pages. Supervisor construction and paging,
CET and XSTATE beyond AVX still need execution support. The interrupt model
binds one logical CPU. Cross-CPU machine-check banks and external error sources
need platform state.
[Software enclave profile](x86-sgx-transfer.md#everifyreport2) · [Machine-check routing](x86-mode-execution.md#conventional-machine-checks) · [VMRUN comparison](x86-vmrun-context.md#hosted-amd-svm-execution) · [Candidate SDK release](https://github.com/NeverSight/llvm-project/releases/tag/neverd-llvm-v23.0.0-r17)

After the `0d5a4ee1df` merge, each SDK again passed 243 complete mode-execution
cases, 853 paging cases with two LA57-only skips, 48 alternate-core execution
cases, four alternate-core paging cases, 253 generated-C source cases and four
Python integrations. The shared return, pipeline and x64 continuation suites
also passed 73, 81 and 122 cases per SDK after the temporary relink race was
removed. The current HighC and LLVM-to-C VMRUN source bytes match the hosted
KVM fixtures, and [the AMD repeat](https://github.com/gmh5225/test_mac_intel/actions/runs/45334702918)
passed all twelve original/generated O0/O2 guest images on its SVM runner.

At integrated `a02363b36b`, each SDK repeated the same complete execution,
paging, alternate-core, generated-C and SDK matrix with exactly the same two
LA57 hardware skips. Return-contract, pipeline-outcome and x64 continuation
suites passed 73/73, 81/81 and 122/122 per SDK. The local 27-case
mode/SMM/SGX/event subset passed on both SDKs; the
[hosted software run](https://github.com/gmh5225/test_mac_intel/actions/runs/45334574616)
passed 27/27 at its declared `0d5a4ee1df` source with a freshly built x64
NeverC compiler. The current compiler emitted native VMREAD, VMWRITE, VMRUN,
ENCLU, XRSTOR64 and RSM instructions, rejected i386/i686/x32 source targets,
and completed 200 QEMU TCG returning VMRUN contexts. The current HighC and
LLVM-to-C C sources and all four tagged-input object/guest-image hashes match
the [hosted AMD KVM comparison](evidence/x86-vmrun-hosted-kvm-2026-11-21.json).
Native SGX remains unavailable on all three designated runners, so these
results do not authorize a new LLVM release or production pin.
The later `1bfbe32497` shared-analysis merge again passed 243/243 complete
mode execution, 253/253 generated-C source, 4/4 Python SDK, 27/27 selected
mode/SMM/SGX/event software, 73/73 return-contract, 81/81 pipeline-outcome
and 122/122 x64 continuation cases per SDK. Its new returning-call and
interpreter specialization checks passed 13/13 and 669/669 per SDK. The
[qualification record](evidence/x86-mode-smm-sgx-events-2026-11-21.json)
keeps this focused merge result separate from the earlier full paging matrix.
The subsequent `9a1252f88b` merge repeated those same 243 mode, 253
generated-C, four Python SDK, 27 software, 73 return, 81 pipeline and
122 continuation checks on both SDKs. Its new Capstone pin also passed
25 x86 decoder checks per SDK. Native SGX still has zero EPC on the designated
runners; final LLVM release and production pin remain gated.

## Support is a pipeline property

Decoder recognition, strict LowIR lifting, executable LLVM/C output and
software emulation are separate capabilities. A switch label does not prove
any of them. Valid instruction forms can also differ in operand width,
encoding, mask, rounding, segment or addressing mode.

x86 strict and permissive lifting both reject unsupported forms, missing
decoded detail, unmapped registers and empty semantic results. Refusal rolls
back the current
instruction's partial LowIR and clears its semantic evidence; it cannot append
a synthetic NOP. The caller's earlier LowIR remains intact. Disabling strict
mode still disables complete semantic-audit certification for supported forms.
Standalone DATA16/LOCK/REP/REPNE/REX64 pseudo-instruction IDs are refused;
prefix bytes have semantics only as part of a complete instruction. Truncated
prefix sequences cannot become successful NOPs. Genuine operand/address-size
prefixed NOPs retain their existing support.

The audit baseline has 1,652 instruction IDs; the MSRLIST decoder follow-up
appended two; the bounded-system follow-up added eight more. UIRET and the
two FRED returns brought that census to 1,665. Nine SNP/VMGEXIT IDs now
extend it to 1,674. Twenty IDs without literal
mentions in the lifter are generated by the floating-point family macros in
`X86FPArithState.h` and `X86FPPackedConvertState.h`; they are not missing
implementations. The previous source-text coverage script cannot establish
complete instruction support or semantic test coverage.

## Completed in this change

| Instructions | Implementation and verification |
| --- | --- |
| AMX tile/configuration, compute and row operations | Versioned architectural bank ownership across strict LowIR, concrete execution, LLVM, HighC and LLVM-to-C; native restart and encoding distinctions are retained. See the AMX qualification below. |
| ENCLS, ENCLV | Native supervisor/VMM completion on x86/x64, preserving rAX/rBX results, rCX/rDX inputs and leaf-dependent arithmetic flags. Enclave memory and fault ordering remain instruction-owned. |
| RDPID | Explicit natural-width query result; ordered hardware effect. |
| XTEST | Retains the native transaction query, its actual ZF and the required clearing of CF/PF/AF/SF/OF; no GPR or DF modification. |
| XABORT | Exact constant imm8 through validated native LLVM, HighC and LLVM-to-C. Missing or inconsistent decoded operands and nonconstant IR fail; enclosing RTM checkpoint recovery remains separate. |
| BLCFILL, BLCI, BLCIC, BLCMSK, BLCS, BLSFILL, BLSIC, T1MSKC, TZMSK | Validated XOP forms with source-dependent CF, result-dependent ZF/SF, cleared OF and explicit undefined AF/PF. LLVM, HighC and LLVM-to-C consume the same arithmetic semantics; see the TBM qualification below. |
| BOUND | Strict word/dword i386 source projection and native full-LLVM/Clang APIs; protected code16/code32 execution preserves conditional field access, signed comparisons, restart and MPX #BR status ownership. See [the BOUND contract](x86-legacy-segments.md#protected-bound-and-native-source-projection). |
| BNDCL, BNDCU, BNDCN, BNDMK, BNDMOV, BNDLDX, BNDSTX | Shared bounds/enable/table semantics and native LLVM/NeverC APIs; explicit [long-mode V11 source](x86-mpx-source.md) and [protected code16/code32 and VM86 execution](x86-legacy-segments.md#protected-mpx-instructions-and-branch-effects). The protected RAM profile retains original faults, IDT delivery, backing continuation and branch bounds effects through its C dispatcher. |
| BEXTR | Validated XOP immediate, VEX register-control and APX forms, including NF. Bounded shifts avoid out-of-range LLVM shifts; ordinary forms define CF/OF/ZF and record SF/AF/PF as undefined. See the BEXTR qualification below. |
| TZCNT, LZCNT, POPCNT | Validated legacy, REX2 and APX/NF forms; aliased inputs, zero operands, destination width and defined/undefined flags retain their architectural meanings. See the count qualification below. |
| ANDN, BLSI, BLSMSK, BLSR, BZHI | Validated VEX and APX/NF forms; independent value/flag semantics, source-before-destination carry and explicit undefined AF/PF. Shared address validators retain memory-tail ownership. |
| MULX, PDEP, PEXT, RORX, SARX, SHLX, SHRX | Validated VEX/APX forms, exact operand and immediate admission, alias-safe full products, masked shifts and a complete empty undefined-output sidecar. All arithmetic flags are preserved. |
| RDFSBASE, RDGSBASE, WRFSBASE, WRGSBASE | 32/64-bit operands in long mode; explicit read/write direction. |
| CLTS | Ordered processor-state effect with no fabricated register output. |
| Operand-free WRMSRNS | Distinct nonserializing instruction with explicit ECX/EAX/EDX inputs on x86 and x64. |
| RDMSRLIST, WRMSRLIST | Long-mode native instructions with two linear table addresses, real RCX completion and instruction-owned memory/fault ordering. |
| CLUI, STUI, TESTUI, SENDUIPI | Long-mode UIF effects, actual CF with the other arithmetic flags cleared, and a full-width UITT index. Native instructions own user-interrupt delivery and implicit supervisor memory. |
| LKGS | Long-mode 16-bit register/memory selector; native GS selector and IA32_KERNEL_GS_BASE effects. Descriptor and explicit memory accesses stay inside the instruction. |
| HRESET | Explicit EAX control on x86/x64 with native LLVM, Clang/NeverC builtins and both C writers; the ignored imm8 is canonically emitted as zero. Privilege, feature and control validation remain native. |
| INVLPGB, TLBSYNC | Address-width-specific rAX plus EDX/ECX inputs, real broadcast invalidation and synchronization. The control/address value is not an ordinary memory operand. |
| UMONITOR | Address-size wrapping and FS/GS offset ownership; no ordinary preload. |
| UMWAIT, TPAUSE | Explicit control operand and EDX:EAX deadline; actual CF completion; other arithmetic flags cleared. |
| LAR, LSL | One query returns the value and actual ZF; failure preserves the entire destination, including the upper half of a 32-bit destination in long mode. Memory selectors remain instruction-owned. |
| ARPL | x86 lifting, Clang native builtins and full-LLVM code16/code32 APIs; explicit legacy address/segment control, actual ZF and adjusted selector. Conditional memory writes remain instruction-owned. |
| VSHA512MSG1, VSHA512MSG2, VSHA512RNDS2 | Integer LowIR, independent scalar oracle, source aliasing, upper-lane clearing and executable LLVM/HighC/LLVMC tests without SHA512 hardware. |
| VMASKMOVPS/PD and VPMASKMOVD/Q stores | A void output replaces an invalid zero-width RAX result. Tests cover both vector widths, both architectures and inactive lanes over unmapped memory. |
| VPCOMPRESSB/W/D/Q, VCOMPRESSPS/PD, VPEXPANDB/W/D/Q and VEXPANDPS/PD memory forms | Native contiguous masked accesses across LLVM, HighC and LLVM-to-C. Integer/FP opcode identity, merging/zeroing, segment offsets and zero-mask effects are retained; the compact-memory section below records the address boundary and qualification. |
| V4FMADDPS/SS, V4FNMADDPS/SS, VP4DPWSSD and VP4DPWSSDS | Four explicit source values and the accumulator survive native LLVM, HighC and LLVM-to-C. Native instructions retain the four arithmetic steps, masks, memory transaction and floating-point status. See the four-source qualification below for addressing and hardware limits. |
| AADD, AAND, AOR, AXOR and CMPccXADD | Legacy/EVEX RAO and VEX/EVEX CMPccXADD keep their encoding through strict lifting, native LLVM and both C routes. Legacy RAO includes i386. The atomic sections below record the remaining address/fault boundary and qualification. |
| Shared 32-bit VEX3/EVEX register and address validators | Mode-aware register-bank selection for their callers, including F16C, FMA4, SHA512 and EVEX integer/vector families. Ignored extension fields select the low bank; reserved fields still fail clearly. |
| REX2 and 32-bit VEX floating-point forms | Shared prefix validation replaces eight local parsers. The 13 previously failing REX2 and nine 32-bit VEX examples now strictly lift, retaining distinct GPR/vector/address extension rules. Concrete and executable source/native-route regressions cover the new behavior. |
| WRSSD/Q, WRUSSD/Q, ENQCMD and ENQCMDS native output | The shared system contract emits the real instruction in LLVM, HighC and LLVM-to-C. Memory stays inside the instruction, enqueue returns its actual ZF, and FS/GS qualifies only the explicit memory operand. |
| MOVDIRI and long-mode MOVDIR64B native output | The shared system contract retains real direct stores, their widths, memory effects and source/destination address roles. Native output no longer substitutes ordinary or masked stores. |
| MFENCE, LFENCE and SFENCE native output | LLVM emits the hardware barrier and a compiler memory effect. Generic LLVM acquire/release fences can disappear on x86 and cannot order direct/non-temporal stores. |
| Native control-return compiler interfaces | LLVM and NeverC expose 18 native SYSRET/SYSEXIT, SYSENTER, IRET/RETF, RSM and FRED/UIRET APIs. Explicit operands, terminal control and compiler-frame ownership are qualified below. These interfaces do not establish an original-image full register/vector continuation. |
| UIRET and explicit UIF state | V8 owns successful canonical UIRET plus CLUI/STUI/TESTUI, with explicit UIF feature selection, monitor invalidation and complete represented state through both C routes. Physical UINTR, CET, faults and delivery retain separate boundaries. |
| RSM and explicit native SMM state | V12 imports explicit SSE/AVX/MXCSR and transports x87, CR2, CR8 and KernelGSBase through the terminal native LLVM/NeverC context. Hardware restores its SMI save image. Both C routes are qualified against original XRSTOR/RSM bytes in KVM-mediated SMM; SMI entry, other software-managed banks and event/fault routing retain separate ownership. |
| ERETS/ERETU and explicit FRED state | V9 owns canonical FRED returns, including ERETU compatibility targets with conditional GPR choices, shared descriptor/cache updates, GS-base exchange, stack level and pending-event outputs. It stops before target or event execution; CET and physical qualification remain separate. |

`X86SystemState.def` and `X86SystemState.h` own the system-instruction inventory
and operand/completion shapes. LowIR, Low-to-Med conversion, Med verification,
LLVM and both C routes consume that contract. `X86SystemStateAsm.h` owns the
assembly constraints shared by the emitters. No new intrinsic renumbers an
existing intrinsic.

The bounded system instructions emit real native instructions with their
memory and flag constraints. They require the architectural CPU features,
privilege and machine state at execution time. The scalar emulator explicitly
refuses these environment-dependent effects before mutating state. This change
does not introduce a virtual CPU or synthesize successful hardware responses.

The system-memory follow-up also brings the existing CET writes and enqueue
intrinsics under this contract without changing their serialized IDs.
WRSSD/WRUSSD retain their 32-bit-target forms; the qword forms require x64.
ENQCMD/ENQCMDS retain an implicit ES destination, independent of the source
segment. The i386 forms use the segmented block contract described below.
Their native implementations own all permission checks and memory accesses; no compiler
preload or ordinary store is substituted. The existing scalar enqueue executor
continues to require explicit CPL/PASID state and returns retry for ordinary
memory. It does not acquire a real device portal from this change.
Windows HighC keeps MSVC intrinsics for unsegmented CET writes, including the
required header, after the common operand validation. Other source spellings
use the owned assembly contract.

LLVM-to-C now lowers masked memory operations to guarded lane accesses in its
private module clone before scalarization. Inactive lanes neither access memory
nor consume poison values. Constant expressions left by vector packing are
simplified before printing, including with pipeline optimization disabled, so
unneeded i128 expressions do not break i386 C compilation. LLVM-to-C also
supplies signed/unsigned `_BitInt(128)` aliases on i386 compilers without native
128-bit aliases, retaining 65..128-bit value operations and packed FP/MXCSR
results. General wide-integer runtime and ABI support remains unqualified.

The VEX/EVEX failures were latent mode-selection defects. The canonical prefix
structures now own register and address extension selection; all 133 callers
of the former mode-independent EVEX register helpers use that authority.
Tests retain the 32-bit BOUND/LES disambiguation and reserved-field checks.

`X86FPEncoding` now owns the floating-point prefix decision too. REX2 R4/B4
extend GPRs but are ignored for XMM operands; address registers use all applicable
extension bits. Used VEX vvvv selects the low eight registers in 32-bit mode,
while an unused vvvv field must still be all ones. Arithmetic, COMI, mask
comparison, scalar/packed conversion, approximation and ROUND retain their
family-specific rules. REX2 cannot encode ROUND's map 3.

## Native secure-loader launch

SKINIT now has an explicit terminating contract on x86 and x64. It consumes
the original low 32 bits of EAX as a physical Secure Loader Block address and
has no ordinary continuation in the calling machine context. The processor
owns privilege/feature checks, address rounding, reset, SLB accesses,
attestation and entry transfer. No eager compiler read, pre-alignment or
synthetic success replaces those effects. This follows [AMD APM Volume 3,
revision 3.38, pages 472–473](https://docs.amd.com/v/u/en-US/24594_3.38_APM_Vol3_PUB).

One appended intrinsic identity and the shared system-state inventory own the
operand shape. The common architectural termination helper ends LowIR and
MedIR flow; HighIR retains termination with a dynamic physical input. Native
emission uses `llvm.x86.skinit(i32)` when the SDK provides it, and the owned
real-instruction assembly contract otherwise. NeverC exposes
`__builtin_ia32_skinit(unsigned)` and the Microsoft `__svm_skinit(int)` spelling
as native nonreturning builtins. The LLVM declaration is convergent and
noduplicate, retains unknown memory effects, and makes no willreturn, nosync,
nofree or nocallback promise. Both C routes reject malformed native or owned
assembly signatures and incomplete effect/termination contracts.

Physical inputs remain integer bits even beside ordinary process-memory uses.
The MedIR value-dependency owner follows register slices, scalar operations and
PHIs back to entry parameters; MedIR and both HighIR inference stages consume
that fact. Process-address printing also retains the original zero/sign
extension and truncation before pointer conversion. Thus an EDI input with bit
31 set cannot become a full-width pointer or a sign-extended DS address.
The concrete emulator refuses the operation before reading an SLB or changing
registers: no CPU reset or TPM environment is invented.

The retained qualification and exact source snapshots are recorded in
[evidence/x86-skinit-2026-10-27.json](evidence/x86-skinit-2026-10-27.json).
Instruction checks cover 240 decode/lift/termination combinations and 112
contradictory-metadata refusals. Each SDK covers 36 pipeline profiles and 180
objects across x86/x64 ELF, COFF and Mach-O, plus eight sanitized caller-input
observations and eight UBSan source executions with a high-bit address. The
privileged operation is removed before those source executions. NeverC also
compiles both actual C routes into 72 native x64 objects and passes sixteen
unsanitized input-recorder executions per SDK; its emitted IR uses the native
intrinsic instead of selecting the assembly fallback. Independent
binary-boundary checks cover 1,080 raw-EAX observations in twelve LLVM objects
and another 1,080 in six NeverC objects. They stop before the independently
verified `0f 01 de` instruction; they do not execute SKINIT or qualify reset,
attestation, successful launch or architectural faults. Global completion and
the later LLVM release/SDK/gitlink update remain separate work.

## Native segment selector MOV interfaces

The LLVM fork provides `llvm.x86.readseg`, `llvm.x86.readseg.mem`,
`llvm.x86.writeseg` and `llvm.x86.writeseg.mem`. NeverC provides the corresponding
header-free `__builtin_ia32_readseg`, `__builtin_ia32_readseg_mem`,
`__builtin_ia32_writeseg` and `__builtin_ia32_writeseg_mem` builtins. Constant
register numbers use ES=0, CS=1, SS=2, DS=3, FS=4, GS=5; writing CS is rejected.
Register reads return exactly 16 bits; memory forms keep the two-byte operand
inside the actual MOV. Writes also retain descriptor accesses and hidden-cache
updates. Repeated/dead calls, unknown memory effects, physical segment definitions
and machine scheduling boundaries survive optimization without an EFLAGS clobber.

NeverD's ordinary `ReadSegment`/`WriteSegment` emit the native LLVM interfaces
when available. HighC and LLVMC share builtin selection and the exact assembly
fallback required by the pinned r6 SDK and stock Clang. The LLVMC boundary also
supports the two direct native memory interfaces and validates registers,
widths, pointer address spaces and the legacy assembly signature. The existing
ordinary lifter still represents memory selector moves through scalar operands;
this compiler bridge does not certify fault/restart equivalence for that split.
The separate [paged V6 binding](x86-paged-execution.md#faultable-selector-mov-and-pop)
authenticates the original MOV/PUSH/POP bytes and owns long-mode descriptor/cache,
operand-fault, stack-retry and MOV-SS interruptibility semantics as one instruction.

The full LLVM fork accepts protected code16, i386/x64 code and ELF/COFF/Mach-O;
code16 keeps the 32-bit stack/pointer ABI. NeverC targets x64. Ambient
segment/TLS/stack invariants remain the caller's responsibility. MOV SS's
following machine instruction is compiler-chosen;
separate C calls do not establish an atomic stack switch or preserve original
instruction-boundary interruptibility.

The [November 2 qualification](evidence/x86-segment-moves-native-2026-11-02.json)
compares 22 native forms on the local P and E cores through LLVM, NeverC and
NeverC-to-LLVM at O0/O2: 27,648 state pairs, 264 boundary observations and 1,488
fault observations (744 original/generated pairs). Invalid selectors, LDT
permissions, exact two-byte boundaries, missing pages and read-only stores are
included. i386 execution, other CPUs, CPL0..2 descriptor faults, #AC, asynchronous
events and complete original GPR/flags restart state are not certified by this
native compiler qualification. The separate continuation profiles retain their
own admission and evidence.

The [November 3 protected qualification](evidence/x86-native-code16-segment-moves-2026-11-03.json)
adds 19,296 complete state pairs in code16 and another 19,296 in code32 across
O0/O2 and both core types. The CPL0/CPL3 matrix includes null selectors 0..3,
descriptor types/privileges/limits, accessed writes, read-only/missing descriptor
pages, exact two-byte operands, competing alignment/page faults and original
#NP/#SS/#GP/#PF/#AC frames. Return checks are subsets of these pairs. Each MOV
is immediately followed by LFENCE on both sides, so comparison occurs after
MOV-SS inhibition ends. Corrupt pointer/selector transport is rejected. The
same 12 x64 LLVM/NeverC/combined profiles pass after integrating current NeverC
dev. This does not qualify events inside MOV-SS inhibition, real/VM86 execution,
arbitrary segmented C ABIs or a NeverC i386 frontend.

## Native far-pointer compiler interfaces

The LLVM fork provides `llvm.x86.lds16/32`, `llvm.x86.les16/32` and
`llvm.x86.lfs16/32/64`, `llvm.x86.lgs16/32/64`, `llvm.x86.lss16/32/64`.
Each takes a packed pointer image and returns its integer offset only after the
native instruction completes. One instruction owns the 4/6/10-byte image read,
selector validation, hidden segment installation and descriptor accessed-bit
effects. Unknown descriptor reads/writes remain separate from the exact image
read. Segment definitions and scheduling boundaries retain the state change;
unused integer results do not remove it. The fork's Clang exposes all thirteen
corresponding builtins; NeverC exposes the nine long-mode LFS/LGS/LSS forms.
NeverC has no LDS/LES source interface.
The full fork also supports word/dword results in protected code16 with the
32-bit stack/pointer ABI. This does not add a NeverC code16 frontend.

The selected segment remains ambient CPU state. Callers must maintain compiler
ABI invariants, including TLS and the stack. The interface does not carry an
original instruction's source segment, address-size/default-stack provenance,
or an owned continuation. LSS does not establish MOV SS / POP SS interrupt/debug
inhibition; the earlier claim that it did was incorrect. NeverD's ordinary lifting policies still refuse
far-pointer loads. The separate explicit V6 continuation below supplies a
bounded descriptor-state owner for LSS/LFS/LGS loads.

Compiler checks cover both code modes, ELF/COFF/Mach-O, O0/O2, exact memory
extents, segment effects, malformed signatures and invalid mode diagnostics.
Six Linux x64 execution profiles compare LLVM, NeverC and NeverC IR through LLVM
against original bytes. Each checks 4,320 paired state observations, 18 exact
page boundaries and 186 faults. Faults retain the destination and all other
GPRs, arithmetic flags/DF, selectors and FS/GS bases; page faults also check CR2.
The 1,440 null-selector observations use the immediate debugger stop because a
retained host reproduction shows Linux SIGTRAP return clearing selectors 1..3.
They qualify the instruction result before return to userspace, without
claiming post-interrupt continuation. No failing sample is retried or counted
as passed. That original x64 qualification excluded i386 execution, privileged
descriptor-page faults, alignment checks and asynchronous interrupts. See its exact tools,
sources, host diagnosis and results in
[the qualification record](evidence/x86-far-pointer-native-2026-10-29.json).

The [protected code16 far-pointer qualification](evidence/x86-native-code16-far-pointer-2026-11-03.json)
adds 63,840 state pairs on P/E cores and 31,920 code32 pairs, including
#GP/#NP/#SS/#PF frames, CR2, segment caches and descriptor accesses. Only
ABI-compatible successful cases continue through the compiler return. Six
x64/NeverC profiles, seven LLVM code-generation tests, nine NeverC frontend
tests and 82,944 protected division regression pairs also pass. Wrong-pointer
controls fail as intended. The record retains the KVM I/O-completion and
inactive-event-payload diagnostics; these checks do not establish real/VM86,
CPL3 alignment, descriptor-write-fault or asynchronous-event support.

The x64 far-pointer interfaces remain available in NeverC. Its source
qualification covers packed pointers, native effects and complete returned
state. Legacy LDS/LES are not NeverC source interfaces.

## Explicit LSS/LFS/LGS continuation

The [V6 continuation interface](x64-continuation-source.md) owns LSS/LFS/LGS
under Intel's 16/32/64-bit operand rules. One x64 descriptor owner
validates GDT/LDT bounds, type, presence and privilege; captures both source
fields before the descriptor accessed-bit write; installs the selector,
expanded limit, attributes and 32-bit descriptor base; and writes the GPR with
the proper partial-register behavior. Descriptor decoding is shared with the
existing return/event paths. Flags and NMI blocking are preserved, and execution
continues at the exact native fallthrough.

An exact byte parser retains ModRM/SIB, signed displacement, RIP/EIP-relative
addressing, operand/address-size and original FS/GS base provenance. Offset and
selector effective addresses wrap independently before segment addition,
including addr32 pointer images crossing the 4 GiB boundary. It is used
only by the explicit state provider. The provider does not invent ordinary
LowIR or promote the missing undefined-output certificate. Both C routes
consume the same state transition; ordinary source recovery and native proofs
retain their refusal.

Null-selector FS/GS base changes differ across processors. V6 now accepts an
explicit `null_segment_base_policy` of `clear` or `preserve`; neither is inferred
from a vendor name. Null loads without that binding still reject before
descriptor access or state/RAM writes. The successful-RAM binding owns writable
CPL0 data descriptors and null SS selector 0, with coupled partial/full GPR
writes. It refuses null SS 1..3 and invalid descriptors before state/RAM
publication. The paged binding separately owns all CPLs and architectural faults
as described below. Null loads read no descriptor.
[Intel SDM section 7.8.3](https://cdrdv2-public.intel.com/835754/253668-sdm-vol-3a.pdf)
explicitly distinguishes LSS from MOV/POP SS: it does not inhibit the next
instruction's events. This corrects the earlier shadow-state blocker; the
historical evidence records retain that earlier limitation wording.
i386/compatibility forms and AMD REX.W qualification remain open. The
[paged binding](x86-paged-execution.md#faultable-lss-lfs-and-lgs) now owns fault
delivery and retry for long-mode forms. The LLVM/NeverC native interfaces above
are unchanged; this completion does not publish an SDK release or change pins.

The [qualification record](evidence/x86-lfs-lgs-continuation-2026-10-29.json)
binds the source snapshot and Release toolchain to 132,544 native state/RAM
comparisons, 408 invalid-state refusals, 24 exact-width/read-only page checks,
SDK driver execution and 387 passing regressions without skips. The independent
CPU oracle exposed the addr32 selector-field wrap; a dedicated mapped 4 GiB
boundary regression now checks it in all three operand widths and both segments.

The [subsequent completion record](evidence/x86-far-load-continuation-2026-10-29.json)
records 175,040 native state/RAM pairs including LSS and null FS/GS with the
clearing policy. Every original far load stops at its immediate fallthrough and
reports zero interrupt shadow. It includes all GPRs and widths, GDT/LDT and
descriptor bits, accessed-bit aliasing into either pointer field, and independent
addr32 wrapping. Both null policies execute in both C routes under sanitizers,
including inaccessible descriptors, exact-width guard pages and old-base/new-base
sequencing. SDK/CLI requests retain the policy in the manifest; an SDK driver
test resumes through a coupled SS/RSP switch and uses the new stack.

## Native protected code16 transfers

The full LLVM fork accepts `llvm.x86.sysexit32` and the 16/32-bit IRET/RETF
intrinsics, including far-return immediate cleanup, from protected code16.
The compiler keeps its 32-bit stack ABI; terminal frame carriers assign the
full ESP immediately before IRET/RETF. Code16 emits the operand-size override
for dword returns and omits it for word returns. SYSRET and long-mode-only
returns still reject this target. This does not add a NeverC i386 frontend.

[The November 3 qualification](evidence/x86-native-code16-transfers-2026-11-03.json)
records 87,040 code16 SYSEXIT state pairs and 21,504 code16 frame-transfer pairs
across the local P/E cores, plus separate code32/x64 compiler regressions.
Independent original-byte vCPUs check full represented state and RAM; deliberately
corrupted ECX/ESP carriers must fail. Machine-verified assembly/object tests
check prefixes, dynamic frames and invalid modes. Native instruction ownership
and software CPU execution remain separate contracts. The production SDK and
LLVM gitlink remain unchanged pending global completion.

## Known remaining gaps

The [owned paged-RAM and faultable IA-32e IDT path](x86-paged-memory.md) now
implements architectural page walks, faulting operands and recursive delivery
through #DF/shutdown. The [generated paged dispatcher](x86-paged-execution.md)
connects selected instruction bodies and REP memory-string progress to this
C++ runtime. Ordinary no-fault dispatchers retain their successful-RAM contract.
The distinction applies to the memory/fault gaps listed below.

The opt-in [paged x64 instruction-debug binding](x86-paged-execution.md#instruction-step-debug-events)
now owns nontransactional TF/ICEBP causes, optional canonical DR0–DR3 execution
breakpoints, DR6, MOV-SS inhibition, POPFQ/PUSHFQ,
REP single stepping and debug delivery after IRET/RETF. Its accepted-event
continuation retains secondary faults and already consumed memory inputs over
physical backing stops. MOV-DR/GD now has the explicit [register-access binding](x86-paged-execution.md#debug-register-transfers-and-general-detect).
The [watchpoint profile](x86-paged-execution.md#data-and-io-watchpoints) now owns
data/I/O comparison, delayed SS causes and event-access traps for the admitted
instruction sets; physical I/O qualification remains unavailable through the
local KVM port emulator. The explicit
[V2 paged function/call views](x64-continuation-source.md#debug-aware-paged-call-views)
retain completed CALL/RET state across post-instruction debug entry and cache
the actual completion stop and pre-event result. The explicit
[BTF profile](x86-paged-execution.md#branch-single-stepping) now preserves actual
taken decisions in both executors, with original user-mode branch comparisons
and separate software debug-state checks. The explicit
[protected source dispatcher](x86-legacy-segments.md#protected-source-dispatch)
now selects the admitted 16/32-bit original instructions through the shared
runtime and retains event/backing pauses. Its
[November 7 qualification](evidence/x86-legacy-source-2026-11-07.json) records
the compiled Clang/NeverC dispatch, SDK/CLI/Python ownership checks and the
unchanged paging regression binaries after final integration. Full-machine BTF
qualification, ordinary i386 function projection, compatibility source dispatch
and the other state families below remain open. This does not satisfy the global
LLVM release gate; the production SDK and LLVM gitlink remain unchanged.

The [protected legacy scalar binding](x86-legacy-segments.md#protected-scalar-execution)
now runs byte/word/dword moves, extensions, LEA, scalar arithmetic/logical
operations, stack operations and near branches/calls/returns through the
original-byte i386 executor. Its original handler can repair a missing PTE,
remove the error code, IRET and retry. This is an explicit ordinary-RAM
execution contract with an explicit CALL stack-publication choice for the
observed P/E-core difference; ordinary i386 function projection and unlisted instruction/state
families remain separate work.

| Instructions or family | Missing contract |
| --- | --- |
| UD0 in ordinary x64 executable output | The ordinary x64 lifter retains the opcode, prefixes and available ModR/M, SIB and displacement bytes. LLVM and both C routes emit the encoded instruction and leave RAX untouched. The lift also retains the fault bytes of LOCK-prefixed UD0 while strict disassembly continues to reject that prefix. Its fetch priority depends on the executing CPU, page placement and the instruction stream leading into the fault. For a 15-byte UD0 at a leaf entry, directly or after single-byte NOPs, the three output routes preserve that entry stream, including at O0. The [executable comparison](../scripts/isa/x86/verify_ud0_output.py) runs the original and generated functions at matching page offsets. The [P-core and E-core results](evidence/x86-ordinary-ud0-2026-11-30.json) list the exception vectors and error codes for the tested entry layouts. The paged code64 continuation accepts up to thirteen legacy or REX prefixes, including LOCK. Its CPU binding selects an opcode-only fetch or a complete fetch of the live ModR/M, SIB and displacement. The native projection rejects unresolved relocations in its retained bytes. The paged projection checks the opcode and reads the addressing tail from live instruction memory. Memory reads for UD0 are confined to instruction fetch. Both C emitters deliver the original #UD or an earlier fetch #PF/#GP. A separate length-fault binding covers fifteen prefixes and fourteen prefixes followed by `0F`. Other overlong encodings and length-fault priority on additional CPUs remain open. |
| REP beyond the explicit paged memory-string binding | Long-mode MOVS/STOS/LODS and REPE/REPNE CMPS/SCAS own element progress, page/alignment faults, handler repair/IRET/retry and producer-selected IRQ/NMI boundaries through both C routes. The local processor profile binds addr32 entry normalization and destination-first CMPS reads. The [protected legacy memory-string executor](x86-legacy-segments.md#protected-memory-strings) adds segmented 16/32-bit progress, exact operand faults, original handler repair and IRQ/NMI restart through the internal C++ state interface. Long-mode INS/OUTS use the explicit paged device binding. The [protected legacy port binding](x86-legacy-segments.md#protected-port-devices) adds IN/OUT/INS/OUTS with segmented progress, TSS permission checks and retained input effects across fault delivery. The explicit protected source dispatcher now retains these pauses. Ordinary function projection, physical device read-ahead, fast-string event timing and other processor profiles remain separate. Native LLVM/NeverC completion interfaces continue to own all seven families in their executing environment. |
| SNP/RMP and VMGEXIT outside explicit native bindings | Nine appended decoder IDs and native LLVM/NeverC APIs now retain exact register/flag completion and memory effects. The [explicit SNP/SEV-ES source bindings](x86-snp-state.md) connect canonical x64 bytes to both C routes, including PVALIDATE address32 and both VMGEXIT prefixes. Linked x64 Linux ELFs also retain native PVALIDATE, RMPADJUST and VMGEXIT effects. Unbound ordinary ABI lifting, other source prefixes/modes, faults/restart and physical RMP/SEV-ES service execution remain unqualified. The [dated census](evidence/x86-snp-census-2026-10-31.json) records the earlier missing implementation. |
| LDS, LES, LSS, LFS, LGS | LLVM provides thirteen native interfaces; NeverC provides the nine long-mode forms. Explicit V6 owns both destinations and declared clear/preserve null FS/GS policies. The paged binding adds all CPLs, null SS at CPL0..2, ordered descriptor/page/alignment faults, handler repair/retry and event scheduling, qualified on both local hybrid core types. The [protected legacy transition](x86-legacy-segments.md#explicit-selector-instructions) now owns all five i386 LxS forms with staged cache/GPR publication over paged RAM. The [protected legacy executor](x86-legacy-segments.md#protected-instruction-and-event-execution) now connects these instructions to original-byte fetch, IDT fault delivery and IRET/RETF. The explicit protected source dispatcher connects this owner; ordinary legacy function projection, compatibility source dispatch and other processor qualification remain open. Ordinary strict/permissive lifting still refuses the scalar load/COPY approximation. |
| Unowned and i386 3DNow! operations | All 24 operations now retain their original instruction inside the owned x64 MMX/x87 context, qualified below. Typed/unowned and i386 paths still require a state contract. Strict and portable concrete execution refuse processor-dependent values. Physical execution and pending-#MF/stack-#SS behavior remain unqualified. LLVM and NeverC provide the native packed-value interfaces. |
| Unowned FNOP/EMMS/FEMMS | Waiting behavior and tag/payload transitions require an owned x87 context. Owned x64 native and explicit portable paths retain all three instructions, including FEMMS payload invalidation; the linked Linux kernel path can retain native EMMS on the physical bank. Other unowned paths refuse rather than emit NOP. Portable MMX data operations remain outside the admitted profile. |
| VMRUN outside explicit native SVM | LLVM/NeverC provide the returning fourteen-GPR/user-xstate context. The `amd-svm-v10` source profile connects canonical raw addr64/addr32 VMRUN to that API through both C routes, with explicit GPR/SIMD/MXCSR/CR2 publication and a VMEXIT stop. Ordinary function-ABI lifting and arbitrary guest supervisor/memory environments remain outside that declared domain. See [the contract and IDA counterexample](x86-vmrun-context.md). |
| GETSEC transferring or unproved leaves | Measured-environment entry/exit and a complete-machine-state continuation. Leaves 0 and 6..8 now use the bounded contract below when natural-width AX is proven constant. |
| ENCLU outside explicit native bindings | The [native SGX V13 profile](x86-sgx-transfer.md) imports GPR/flags/x87/SSE/AVX and transfers leaves 2/3/4 to the immutable original executable ENCLU, preserving its PC-dependent result and native enclave/AEP continuation. Native enclave execution requires exposed SGX and EPC. The [software enclave executor](x86-sgx-transfer.md#software-sgx1-enclave-execution) owns EPC, SSA and AEX for an initialized x64 thread. Transport faults and ordinary relocated ABI require their own state. Leaves 0, 1 and 5..11 use the bounded contract below when natural-width AX is proven constant. |
| ERETS, ERETU beyond explicit V9 | Native compiler interfaces and exact object encodings are available. Decoding now owns both IDs, and the explicit V9 continuation owns successful canonical returns, including ERETU compatibility targets, descriptor/caches, GS-base exchange, stack level and event outputs through both C routes. Conditional compatibility choices are profile-owned; ordinary source, CET, fault/event delivery and physical CPU transitions remain unqualified. |
| UIRET faulting/native execution | Decoding and the explicit V8 continuation now own the successful canonical return, UIF feature selection, monitor invalidation and complete represented state through both C routes. Ordinary source, CET, fault delivery, RTM aborts and physical UINTR execution remain unqualified. |
| RETF/RETFQ, IRET/IRETD/IRETQ | Ordinary source still lacks complete frame, privilege, segment and flag restoration. The separate [explicit x64 continuation](x64-continuation-source.md) V6 profile owns canonical 16/32/64-bit IRET and RETF (with or without imm16) from 64-bit entry to long-mode or compatibility CPL0..3, including hidden caches, descriptor accesses and outer-return segment invalidation. Compatibility returns own eight conditional GPR high-half choices and SS.B-dependent stack restoration/cleanup. All IRET widths pop five fields; word IRET retains AC/ID/VIF/VIP and clears RF. The no-fault returns accept RF, all IOPL values and VIF/VIP on entry while excluding TF; the optional paged-debug binding separately owns entry-TF traps. Raw frame RIP must be canonical before truncation. These instructions have no unconditional empty undefined-output audit. RETFQ preserves NMI blocking; IRETQ unblocks NMIs. The [paged binding](x86-paged-execution.md#faultable-iret-iretd-and-iretq) separately owns long-mode entry faults, retained descriptor effects, handler repair/retry and event composition, with explicit local processor profiles. The separate [legacy return owner](x86-legacy-segments.md#protected-iret-and-far-returns) now executes same/outer-CPL IRET/RETF in 16/32-bit protected entry, with word-sized CS/SS reads, descriptor effects and restartable IDT faults. The explicit protected source dispatcher retains these returns and event stops. The additional [protected task binding](x86-legacy-segments.md#protected-task-transfers) owns NT IRET, TSS CALL/JMP and task gates, including incoming-task faults and retained backing progress. The additional [Intel VM86 binding](x86-legacy-segments.md#explicit-vm86-execution) connects CPL0 IRETD/task entry, word-default execution, VME redirection and protected event/task exit through the same owners and host-x64 source dispatcher. CET/FRED, real/IA-32e transitions, ordinary legacy function projection and compatibility source contexts remain outside these bindings. |
| SYSENTER, SYSEXIT/SYSEXITQ, SYSRET/SYSRETQ, RSM | Ordinary source still lacks complete register, privilege, segment and SMM continuation state. The separate explicit x64 continuation V5/V6 profiles own canonical SYSRET/SYSRETQ with live STAR and CS/SS caches, flags and compatibility/64-bit target state. SYSRET explicitly consumes eight arbitrary values for the legacy GPR high halves; all defined bits are preserved or assigned as specified. The Intel V7 profile additionally owns canonical SYSENTER from CPL0–3 and SYSEXIT/SYSEXITQ from CPL0, with live CS/ESP/EIP MSRs, complete target caches, state and explicit stops. Unprefixed SYSENTER/SYSEXIT also accept flat compatibility entry with either CS.D and a complete in-limit instruction. RF, all IOPL values and VIF/VIP are admitted on entry; TF still requires debug-trap delivery. Nonflat compatibility entry and faulting IA-32e transfers remain unqualified; SYSRET is architecturally invalid in compatibility mode. The [protected Intel SEP executor](x86-legacy-segments.md#protected-sysenter-and-sysexit) now owns i386 SYSENTER/SYSEXIT from nonflat 16/32-bit entry, with explicit MSRs, fixed caches, ignored prefixes, LOCK #UD, privilege/null-MSR #GP and restartable original-fetch faults. The explicit protected source dispatcher now connects that owner; ordinary function projection remains separate. The [native SMM V12 profile](x86-smm-return.md) owns software-state transport before hardware RSM. The [mixed-mode processor](x86-mode-execution.md) owns software SMI entry, both KVM save maps, restored firmware state and fault/event delivery. It also carries the full SYSENTER MSRs across compatibility and code64 transitions. |
| MPX outside explicit state profiles | The [V11 source profile](x86-mpx-source.md) owns all seven qualified long-mode families, bounds, enable state, tables, BNDSTATUS, original branch initialization and a pending-#BR stop through both C routes. The [protected code16/code32 and VM86 RAM profile](x86-legacy-segments.md#protected-mpx-instructions-and-branch-effects) adds original instructions, memory faults, IDT delivery, retained backing continuation and branch effects through the protected C dispatcher. Enabled address16 memory forms deliver #UD after authenticated fetch and before operand access; disabled forms complete without an operand access. Ordinary function ABI, compatibility source entry, non-flat-DS tables, other memory/fault profiles, transactions and physical MPX remain unqualified. |
| XACQUIRE/XRELEASE outside explicit native steps | The [HLE source binding](x86-hle-state.md) retains 19 memory-operation families through native LLVM/NeverC contexts and both C routes. PAUSE forces a native abort/retry before publishing state; original registers, widths, bit indexes and addr32/FS/GS addressing remain explicit. Ordinary ABI lifting, external active transactions, full RTM checkpoints, native fault continuation and physical HLE commit/rollback remain unqualified. |
| RTM outside selected native regions | The [native RTM region provider](x86-rtm-regions.md) owns selected x64 transactions through a live outer checkpoint, including memory/state rollback, nesting, selected CALL/RET, loops and actual abort status. Standalone XABORT/XTEST are bound separately within that provider. Unsupported paths and attempt-budget exhaustion roll back and decline. The shared prefix reader now owns valid prefixed forms and rejects forbidden NP XEND/XTEST encodings. Other state effects, i386 state providers, faults/events and physical RTM qualification remain open. |
| Remaining compact-memory descriptor/fault execution | Native LLVM and both C routes retain long-mode stack references and i386 CS/ES/SS offsets, including implicit SS for SP/BP bases, alongside DS/FS/GS. The [explicit cached-segment operand binding](x86-legacy-segments.md) now executes concrete i386 CS/ES/SS accesses with whole packed bounds; unbound accesses still refuse and zero masks suppress access. Physical AVX-512 and descriptor-fault execution remain unqualified. |
| Remaining four-source descriptor/fault execution | Native lowering retains explicit SSA sources, long-mode stack references and i386 CS/ES/SS offsets, including implicit SS. The [explicit cached-segment operand binding](x86-legacy-segments.md) now checks the whole m128 and executes active CS/ES/SS accesses; unbound accesses still refuse. Physical AVX512_4FMAPS/AVX512_4VNNIW execution and faults remain unqualified. Legacy implicit-bank IDs remain guarded at native output. |
| Remaining RAO-INT/CMPccXADD descriptor/fault execution | Legacy and EVEX AADD/AAND/AOR/AXOR, and VEX/EVEX CMPccXADD, have distinct native encoding contracts. Legacy RAO includes i386 CS/ES/SS and implicit SS offsets; long-mode default-stack memory retains its independent provenance control. The [explicit cached-segment operand binding](x86-legacy-segments.md) now checks write permissions and bounds for concrete i386 CS/ES/SS RAO; unbound accesses still refuse. Physical atomicity, memory-type behavior and CPU faults remain unqualified. |
| AMX physical execution and restart qualification | All five tile-memory forms now retain addr64 SP/BP provenance through an isolated native leaf, with independent full-width stride and both C routes. Current local hardware has no AMX. Controlled address/completion and instrumented signal-unwind tests do not qualify physical AMX arithmetic, tile faults or restart. |
| VMCALL/VMMCALL outside an explicit ABI | Ordinary raw lifting refuses to infer a hypervisor ABI. Linked Linux ELFs retain a native register exchange without assuming service semantics. The [explicit KVM binding](x86-kvm-hypercalls.md) supplies all five natural-width inputs, the rAX result and unknown memory effects through native LLVM/NeverC interfaces and both x64 C routes. Arbitrary hypervisor state, service-specific extra outputs, transferring services and fault/event delivery remain outside that contract. |

The [explicit Hyper-V page binding](x86-hyperv-hypercalls.md) now carries
ordinary, rep and fast register outputs through both C routes and a native
LLVM/NeverC page-call intrinsic. Caller-state replacement and services with
additional environment dependencies remain outside this contract.

ADCX/ADOX now have complete form-specific undefined-output audits for legacy
x86/x64 and APX/NDD x64, alongside BMI2 values, BEXTR, bit counts, BMI logic and
TBM. ADOX uses OF as an **unsigned carry**, and each instruction preserves the
other chain and all unrelated flags. Their LLVM/HighC/LLVMC arithmetic
projections passed 864 source profiles and 517,536 value/flag comparisons per
SDK; original legacy instructions passed 637,824 comparisons on an ADX CPU,
including ignored 66 on ADOX, cancelled REX and the last adjacent REX's width.
APX execution is qualified through the lifted
semantics, not physical APX hardware. This does not certify a complete opaque
machine-state bank or close the remaining context/continuation rows above.

This list includes backend guards as well as strict-lifter refusals. A decoded
instruction and passing LowIR/concrete tests do not establish native LLVM or C
support. The additional vector/atomic rows were found by inspecting explicit
refusals in `lib/backend/llvm/emit/MedLLVMIntrinsic.cpp`; they were absent from
the earlier strict-lifter census.

The direct-store execution checks cover ordinary memory. Native instructions
retain WC protocol, concurrent write completion and device transactions, but
these tests do not independently measure those properties. The concrete
emulator models only the single-threaded ordinary-memory projection.

VMRUN outside the explicit `amd-svm-v10` continuation still fails ordinary
strict lifting; its [native context API and original-byte source profile](x86-vmrun-context.md)
do not infer a complete environment or ordinary ABI for arbitrary original bytes.
SKINIT uses the native
nonreturning launch contract above. ENCLU and GETSEC decode
to pending state, which cannot enter MedIR or either emitter until the CFG
proves a supported leaf. Dynamic, transferring and unknown leaves remain
explicitly unsupported. Legacy
AMX value-form intrinsics retain their LLVM guard: an arbitrary 64-byte config
and 1024-byte tile SSA value cannot be treated as the ambient CPU bank. Decoded
AMX instructions now use the separate architectural-bank contract below. An
opaque helper declaration, assembly that loses state, or a NOP does not close
a missing semantic contract.

The HLE admission check reads raw prefix bytes: Capstone can report LOCK in
its normalized prefix slot without retaining F2/F3 there. An earlier lift of
`XACQUIRE LOCK XADD` silently emitted a plain LLVM `atomicrmw`. Both strict
and permissive lifting now reject the affected memory operations without
appending effects. The regression covers both prefix orders, all eighteen
LOCK instruction families, implicit-lock byte/dword XCHG and four XRELEASE
MOV store encodings on x86/x64 through all three decode routes. Unrelated
mandatory/repeat prefixes retain their existing behavior. This is explicit
unsupported-state admission, not completed HLE execution support. The native
contract must retain transactional checkpoint/abort/restart state and ordinary
memory ordering across the critical section, as specified by the
[Intel XACQUIRE/XRELEASE reference](https://cdrdv2-public.intel.com/782156/325383-sdm-vol-2abcd.pdf).
Whole-module lift/patch reports the rejected entry and instruction address when
no attempted body survives. An empty LLVM module is no longer reported as a
successful lift of an unsupported HLE-only input; read-only analysis retains
the rejection audit.

XTEST keeps its native transaction-state query and defines all six arithmetic
flags: ZF reflects the query and CF/PF/AF/SF/OF are cleared. The concrete suite
checks both completions against all 64 incoming arithmetic-flag states on
x86/x64, without fabricating an unknown transaction state. Native LLVM, HighC
and LLVM-to-C compile across ELF/COFF/Mach-O at O0/O2; the x64 C routes also
compile with NeverC's standard transaction headers. LLVM IR carries `+rtm`
and both C routes use `_xtest`. This qualification does not execute physical
RTM regions. The later `38e833bf89` integration restores XBEGIN rel32
admission with an explicit abort branch and preserves the successful path's
EAX value. The subsequent rel16 completion is documented below. Full checkpoint, nesting, fallback faults
and native rollback still require qualification. These instruction contracts follow the
[Intel XBEGIN/XTEST reference](https://cdrdv2-public.intel.com/874247/334569-090-sdm-vol-2d.pdf).

XABORT now retains its exact constant byte through the shared system-state
contract, using native `llvm.x86.xabort` on both the pinned SDK and current
fork. Missing, variable, mistyped or contradictory operands fail before
effects. LLVM-to-C also rejects narrowed memory effects and speculative or
nonreturning annotations; its legacy assembly input retains the required
`rtm` function attribute. Store/abort/reload fixtures preserve ordinary memory
order. The decoder qualification covers all 256 bytes in 14,592 combinations;
48 source fixtures cover x86/x64, ELF/COFF/Mach-O and both pipeline settings,
including 24 x64 fixtures compiled with NeverC. Native and C outputs are
compiled at O0/O2. NeverC's bare Microsoft `_xabort` also now rejects a
nonconstant argument before publishing an object. The independent compiler
oracle checks all 256 codes over 40 profiles (10,240 functions), including
NeverC, the full LLVM backend and the NeverC-to-LLVM bridge. This is byte,
operand and ordering qualification, not physical transactional rollback.

An additional audit reproduced two previously hidden false positives:
`48 0f b4 07` (LFS) became an ordinary eight-byte load, and `0f 0f c1 94`
(PFMIN) became a COPY of MM1 to MM0. The former loses the segment selector and
descriptor transition; the latter loses both minimum comparisons. The
related far-pointer loads and the unowned forms of all 24 affected 3DNow!
operations refuse before appending LowIR effects. `NeverDX86LegacyAdmissionTests` covers 76
far-pointer forms and 384 3DNow! forms, each through three decoder routes in
strict and permissive mode (2,760 admission checks), plus ordinary-load/MMX
positive controls. Owned x64 3DNow! support is qualified below; typed/unowned
and i386 forms remain implementation gaps. Their completion must follow the
packed-operation and state rules in
[AMD APM volume 5](https://www.amd.com/content/dam/amd/en/documents/processor-tech-docs/programmer-references/26569.pdf),
including its defined and undefined input domains.

The same audit found a TBM counterexample:
`mov rdi, -1; clc; blcfill rax, rdi; setc al; movzx eax, al; ret` previously
exported a constant zero. BLCFILL's carry comes from incrementing its source
and must be one for that input, as specified in
[AMD APM volume 3](https://docs.amd.com/api/khub/documents/j44LvPXzuuXgM0WyHKQfeQ/content).
`X86LiftTBM` now owns the nine operations' byte/detail admission, values and
flags. It computes CF before an aliased destination write, derives ZF/SF from
the result, clears OF and preserves DF. AF/PF remain explicitly undefined;
the concrete representative does not establish architectural zero. Memory
loads precede all architectural writes. Malformed forms fail before effects,
including permissive lifting. The shared XOP prefix parser retains ignored
32-bit W/vvvv/B fields without selecting long-mode registers.

`NeverDX86TBMTests` covers 25,920 value/flag cases, 432 ignored-field cases,
1,296 memory-encoding cases and 1,782 malformed-instruction refusals, plus
faulting-read checks. Its reference scans for the first set/clear bit rather
than repeating the lifter's adjacent-value formulas. The prefix, APX BMI and
undefined-effect suites cover the shared boundary.
`NeverDX86TBMPipeline` exercises both pipeline optimization settings, O0/O2
compilation and LLVM/HighC/LLVM-to-C for 32/64-bit operands: 216 profiles and
31,104 executed value/flag cases. It disables TBM and inspects the assembly
before linking, so it never executes the original TBM instruction on the host.
The old CLI fails this regression at BLCFILL(0), where ZF was lost.

The BEXTR follow-up found that the previous lifter admitted inconsistent
instruction bytes and could not report complete undefined-output coverage.
`X86LiftBEXTR` now owns XOP immediate-control, VEX register-control and APX
admission and semantics. Ordinary forms clear CF/OF, derive ZF from the result
and record SF/AF/PF as undefined; APX NF preserves all flags. The concrete
zero representative for an undefined flag does not establish architectural
zero. Pinned decoder metadata incorrectly reports additional control-flag
resets for legacy BEXTR; the lifter checks that metadata without applying
those resets. Architectural behavior follows
[AMD APM volume 3](https://www.amd.com/content/dam/amd/en/documents/processor-tech-docs/programmer-references/24594.pdf).

`NeverDX86BEXTRTests` covers 27,456 value/flag cases, 393,216 start/length
combinations, 36 ignored i386 field cases, 540 memory-tail forms and 792
malformed/reserved-field refusals, plus source-fault ordering in LowIR.
The arithmetic oracle scans individual source bits. The source pipeline
test exercises LLVM, HighC and LLVM-to-C with both pipeline optimization
settings and O0/O2 compilation: 192 profiles and 18,960 value/flag cases,
without executing BEXTR on the host.
Memory-tail admission does not qualify every address at runtime. Hardware
exception delivery and faulting loads removed by source optimization remain
unqualified, as does a complete opaque machine-state audit.

`X86LiftBitCount` authenticates TZCNT/LZCNT/POPCNT legacy, REX2 and APX/NF
forms before emitting any effects. The independent F3/66 prefixes, effective
REX, register banks and memory addresses must agree with decoder detail.
TZCNT/LZCNT define source-zero CF and result-zero ZF; OF/SF/AF/PF are explicitly
undefined. POPCNT clears the other status flags, and NF preserves incoming
flags. A concrete zero chosen for an undefined bit cannot become a proof that
the architecture defines it. This follows the
[Intel SDM instruction definitions](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html).

Count tests include independent bit loops, all 16-bit inputs, complete register
bank combinations, all decode routes, memory tails, fault-before-write ordering
and malformed/reserved-field refusals. The undefined-independence tests observe
the arbitrary flags and their preservation through NF. Source projection checks
cover LLVM and both C routes, pipeline optimization on/off and O0/O2 compilation.
The 432 compiled source profiles pass 17,856 value/flag comparisons per SDK.
Their source contains no inline assembly, and compiled output contains no
count instructions, so execution does not depend on BMI1/LZCNT/POPCNT hardware.
These contracts assume the input CPU enables the named count instruction;
runtime selection of BSF/BSR behavior on processors lacking those features remains
separate, as do physical APX execution and native memory exceptions.

NeverC exposes LZCNT/POPCNT headers for function-level target attributes in
Microsoft mode. Its regression covers eight public count interfaces across
ELF/COFF/Mach-O at O0/O2 with translation-unit features explicitly disabled.
LLVM `ctlz`, `cttz` and `ctpop` already provide native selection, with a defined
zero operand for the count-zero APIs; no new intrinsic ID or inline assembly
is needed. Native NeverC output passes 1,048,624 value comparisons, and the
independent raw-instruction reference passes 627,033 legacy count/flag cases.

`X86LiftBMILogic` authenticates ANDN, BLSI/BLSMSK/BLSR and BZHI VEX and APX/NF
forms before any effects. The VEX i386 W/B/high-vvvv fields retain their actual
ignored-field behavior, APX register banks and reserved fields are checked,
and memory uses the shared address-tail validators. Ordinary forms define
CF/OF/SF/ZF and explicitly record AF/PF as undefined; NF retains the incoming
flags. BZHI uses only the index's low byte and bounds shifts before LLVM lowering.
Pinned decoder VEX BLSR metadata says RESET_ZF, but the architectural ZF still
tests the result. Independent bit-loop tests and 485,464 raw VEX execution
comparisons qualify values and defined flags, following the
[Intel SDM definitions](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)
and [Intel APX specification](https://www.intel.com/content/www/us/en/content-details/836198/intel-advanced-performance-extensions-intel-apx-architecture-specification.html).
Each SDK also passes 360 LLVM/HighC/LLVM-to-C source profiles and 992,160
value/defined-flag comparisons after compiling with BMI/BMI2 disabled. The
original VEX/APX bytes are not executed by these source-projection checks.
NeverC's ten public 32/64-bit interfaces pass 970,928 native value comparisons
and six ELF/COFF/Mach-O O0/O2 profiles, including the LLVM fork bridge. Existing
LLVM arithmetic selection and BZHI intrinsics provide native O2 output for all
five families without inline assembly; no new compiler intrinsic is required.
Complete undefined-output coverage is not a complete machine-state or native
fault-delivery contract. Physical APX execution remains unqualified.

NeverC now installs the native `tbmintrin.h` interfaces through `x86intrin.h`:
20 value interfaces across ten operations and two widths, including BEXTR's
constant control. Function-level `target("tbm")` works without a translation-
unit feature flag. The LLVM fork already selects all these instructions from
its standard intrinsics/arithmetic patterns; no new LLVM intrinsic ID or
inline assembly is needed. ELF/COFF/Mach-O O0/O2 compilation, native O2
selection, the NeverC-to-LLVM bridge and nonconstant BEXTR refusals are covered.
These C interfaces return values; they do not expose the architectural flags.
Physical TBM hardware execution and CPU exception delivery remain unqualified.

NeverC's BMI/BMI2 headers also admit function-level target attributes in
Microsoft mode. The former translation-unit macro checks hid these interfaces
even inside appropriately attributed functions. Its frontend regression covers
22 interfaces across ELF/COFF/Mach-O at O0/O2, including BEXTR's three public
spellings and dynamic controls. Native LLVM intrinsics remain available for
BEXTR/BZHI/PDEP/PEXT; callers without the required feature still fail clearly.

The broader integration run retains a separate source-frame proof gap:
`NativePointerRelocationBoundary.MinGWProgramWholeModuleLLVMCCompiles` rejects
`_pei386_runtime_relocator` because a dynamic-stack CALL may overwrite an
observed physical return-address slot. The safe-output guard remains enabled;
whole-program source qualification for this fixture is still incomplete.

MPX memory forms retain their decoded identity in both full and lightweight
decoding. The decoder no longer assumes MPX is disabled for BNDLDX/BNDSTX.
The register forms of unprefixed `0F 1A/1B` and `F3 0F 1B` are architectural
NOPs, as specified by the SDM's BNDLDX/BNDSTX/BNDMK descriptions. Their
qualified segment/address/REX prefixes retain the complete instruction extent.
Strict lifting rejects the seven stateful MPX operations without appending
partial effects. Existing
serialized MPX, standalone HLE and generic SHA placeholder IDs remain readable,
but both LLVM and HighC output fail explicitly instead of silently dropping
them. Specific SHA and bounded RTM instruction contracts are separate.
Qualification covers 192 strict MPX form/register/mode/decode-route cases,
60 legacy emitter refusals, the pinned decoder corpus, and all 86 instruction
boundary tests. The related source and system-sideeffect suites pass too.

The LLVM fork now provides 26 native MPX APIs, and NeverC exposes 14 portable
builtins for the same architectural bounds bank. `llvm.x86.bnd.branch` retains
an original near transfer's conditional BNDINIT effect independently of CFG
folding; compiler-created transfers preserve the bank. Its initializing form
uses unprefixed E9 with forced disp32, including assembly roundtrips. These
compiler surfaces operate on the native bank. The separate
[V11 source profile](x86-mpx-source.md) carries NeverD's explicit bank and
original branch effects; ordinary strict function-ABI lifting remains closed.
The compiler qualification is recorded in LLVM's `X86MPXIntrinsics.rst` and
NeverC's `development.md`. QEMU 10.2.2's explicit limitation mode skips 180/520
instruction cases and one of six branch-state cases; skipped behavior and
physical MPX hardware execution are not qualified as passing.

Native compiler MPX operands now use allocated legacy registers rather than
fixed BX/SI copies, preserving realigned dynamic-stack and PIC bases. The three
BNDMOV memory APIs additionally accept stack-default provenance in both
long-mode encoding widths; MPX still consumes full 64-bit addresses with 67H.
The frontend and backend share the control validator. MIB table operations
and effective-address APIs retain their separate contracts. The
[frame/address evidence](evidence/x86-mpx-native-frames-2026-10-30.json) records
26,256 controlled encoding/operand/ABI checks, native processor-model tests
with explicit skips, and the original stack corruption reproduction. This
closes compiler transport gaps; the strict NeverD lifting boundary above
remains unchanged.

The shared `X86MpxContext` foundation now models enable evidence, all four
bounds registers with known-bit masks, lower/complemented-upper/raw-upper
checks, completed loads, store values, BDE/BTE addresses, pointer-match
initialization and BNDSTATUS. It also applies original branch completion with
the active BNDPRESERVE setting. Nonzero directory bases and every MAWA/CPL indexing bit
have independent tests. The model follows
[SDM Volume 1 Appendix E](https://cdrdv2.intel.com/v1/dl/getContent/671436)
and the [Volume 2A BND instruction contracts](https://cdrdv2.intel.com/v1/dl/getContent/671199).
The portable model does not assert high-half values after 32-bit bounds
updates: Volume 1 E.5.1 contains both clearing and undefined-high-half wording.
A BNDLDX table-read fault forgets the affected bound because partial update
order is implementation-dependent. An invalid BDE instead preserves the bank
and reports its address in BNDSTATUS. Active or unknown transaction contexts
are refused before state publication; RTM/HLE checkpoint/abort integration is
still required. V11 connects the long-mode, nonfaulting RAM projection to
both C routes, sharing bounds comparisons and table arithmetic with this owner.
Ordinary function-ABI lifting retains its explicit unsupported boundary.

The context now sequences whole-access memory providers for BNDMOV and the
BDE/BTE transactions. BNDMOV loads publish after both fields complete. Memory
stores retain width, LOCK and provider-owned partial effects. Table reads
distinguish BDE access faults, invalid entries and partial BTE loads; no access
is made to the MIB pointer itself, and stores leave the fourth BTE field alone.
Unavailable provider semantics are an explicit refusal rather than a fabricated
memory fault or successful no-op.

The byte-owned MPX decoder now normalizes long-mode `67H` address operands to
full-width GPRs and RIP, retaining the prefix separately. Register-only forms
ignore `67H` in either supported mode. It decodes the SDM's `LOCK BNDMOV`
memory-store form, keeps BNDMOV's 8-byte i386 versus 16-byte long-mode memory
footprint, and preserves MIB index/scale/absent-base distinctions. Checks and
BNDMK still describe address calculations, while table instructions describe
translation inputs; their displayed memory expression is not a direct access.
The qualified encoding reader refuses invalid bounds registers, i386 16-bit
memory addressing, RIP-relative BNDMK/table operations and competing mandatory
prefixes. Classification of other decoder forms does not imply qualification.
Its tests cover 504 memory decode combinations, 1,152 register combinations,
9,216 architectural NOP cases and 6,912 SIB comparisons against independently
decoded native-width MOV addresses.

`executeX86MpxInstruction` now binds the same raw-byte admission to explicit
GPR/segment inputs, the bounds context and a memory provider. It preserves
default SS and explicit segments for BNDMOV; table-pointer translation uses
the selected segment base without probing that pointer. An absent MIB base
discards displacement, while an absent index supplies zero and scale is
ignored. Tests execute both modes, all banks, aliasing moves, address-only
checks, refused contexts and provider faults. A byte-memory instruction
sequence also verifies spill/reload and table roundtrips. This is portable
single-instruction execution. Separate V11 tests exercise whole source regions,
original transfers and explicit state transport; neither suite qualifies
physical MPX or transactional rollback.

BNDMOV requests retain the original SP/BP default-stack property independently
of the selected segment. R12/R13 are data-default bases. In long mode,
CS/DS/ES/SS overrides alone cannot reconstruct the noncanonical-address fault
class; FS/GS remain separate overrides. A 42-case original-MOV probe on an
Intel host checked these base/prefix distinctions. That probe validates the
ordinary addressing rule, not enabled MPX hardware execution.

Completion therefore still requires extending the shared machine-state/runtime
contract for transitions, completing the ENCLU leaf/state contracts, and
testing the remaining instruction forms. The bounded system contract added
here is deliberately not a replacement for a complete machine-state boundary.
This audit does **not** certify every encoding of the other decoder IDs.
The newer MSRLIST extension is enumerated in Intel's
[June 2026 ISA reference](https://cdrdv2.intel.com/v1/dl/getContent/671368);
[SDM 093 Volume 2B](https://cdrdv2.intel.com/v1/dl/getContent/671241)
defines RDMSRLIST's memory tables, RCX mask and partial-completion behavior.
Both list instructions now have public IDs and a bounded native contract
described below. Extending this census still does not establish complete
architectural coverage.

## Work needed for complete coverage

The requested completion also includes native LLVM intrinsic support and
NeverC's builtin frontend. Architectural native assembly is a validated
intermediate implementation, not completion of that requirement. Audit
`NeverSight/llvm-project` and NeverC's embedded LLVM separately: reusable
intrinsics must preserve every result, memory effect, encoding requirement and
control continuation. Add missing IR definitions and instruction selection to
the LLVM fork, synchronize NeverC's definitions/generated tables and builtins,
and replace NeverD's assembly paths where the equivalent intrinsic is ready.
After the complete instruction work is validated, publish a new immutable LLVM
release, pin the exact commit plus every platform artifact digest, and update
NeverD's LLVM submodule and consumers together. Do not publish a release for an
incomplete intermediate batch.

1. Extend the shared instruction encoding audit beyond the current MC corpus,
   with separate expectations for decoding, strict lifting and each emitter.
   Include positive and negative forms for widths, register banks, masks,
   address sizes, segments and privilege-sensitive operations.
2. Extend instruction coverage without weakening the bounded ENCLU/GETSEC
   proof or inventing successful hardware execution. The native state
   integration below is implemented; selectors with unknown natural-register
   high bits and transferring leaves still require additional contracts.
3. Extend the versioned machine-state boundaries to transferring GETSEC/ENCLU
   leaves and VMRUN environments outside the native `amd-svm-v10` profile.
   It must carry the affected integer, flag, segment, x87/SIMD and control
   state, distinguish native return, VM exit and nonlocal transfer, and reject
   states the selected runtime cannot transport. A compiler calling convention
   alone does not preserve the unsaved guest registers exposed by VMRUN.
4. Qualify native AMX successful execution and fault restart on suitable
   hardware using the checked-in signal-context oracle. The shared bank
   contract and concrete partial-progress tests are implemented. A concrete
   i386 segmented executor still requires a supplied descriptor environment;
   native block transactions now retain that state.
5. Validate transition and privilege behavior in an authenticated execution
   environment. Compile-only checks establish operand transport and generated
   code validity; they do not establish VM-exit, enclave or fault semantics.

## Native LLVM intrinsic migration checkpoints

The LLVM fork's
[`46df4a78335d`](https://github.com/NeverSight/llvm-project/commit/46df4a78335d)
adds native instruction selection for the following APIs. NeverC's
[`d6b197cf5`](https://github.com/NeverSight/NeverC/commit/d6b197cf5)
includes the corresponding x86-64 frontend/backend fixes and interoperability
tests. These are development checkpoints, not a released or pinned SDK.

| Native LLVM API | Code modes | Completion and memory contract |
| --- | --- | --- |
| `llvm.x86.vmread`, `llvm.x86.vmwrite` | x86-64 | i8 status: 0 = success, 1 = ZF/VMfailValid, 2 = CF/VMfailInvalid. VMREAD writes its memory destination only on success. |
| `llvm.x86.vmread32`, `llvm.x86.vmwrite32` | i386 | Same completion contract, with 32-bit field/value operands. Calling the wrong mode's API fails explicitly. |
| `llvm.x86.vmread.reg`, `llvm.x86.vmread.reg32` | x86-64 and i386 respectively | Register VMREAD returns `{word, i8 status}`; the word is the field value on success or the supplied prior value on either VMfail. |
| `llvm.x86.vmwrite.mem`, `llvm.x86.vmwrite.mem32` | x86-64 and i386 respectively | Native VMWRITE reads its word-sized source memory itself; no eager compiler load changes its fault ordering. |
| `llvm.x86.vmclear`, `llvm.x86.vmptrld`, `llvm.x86.vmxon` | i386 and x86-64 | Status plus an instruction-owned m64 physical-address operand. |
| `llvm.x86.vmptrst`, `llvm.x86.vmxoff` | i386 and x86-64 | Void APIs with real memory/state effects and EFLAGS definitions. VMPTRST writes m64 in either mode. |
| `llvm.x86.vmxoff.status` | i386 and x86-64 | Returns the native i8 VMX status, including VMfail under [SMM dual-monitor treatment](https://cdrdv2-public.intel.com/825750/326019-sdm-vol-3c.pdf). The existing void API remains available when the caller discards completion. |
| `llvm.x86.vmlaunch`, `llvm.x86.vmresume` | i386 and x86-64 | Return status on falling-through VMfail only; VMCS-controlled transfers remain separate. |
| `llvm.x86.invept`, `llvm.x86.invvpid` | x86-64 | Full i64 type selector, instruction-owned m128 descriptor and the same VMX completion status. |
| `llvm.x86.invept32`, `llvm.x86.invvpid32` | i386 | Full i32 type selector and the same m128 descriptor/status contract. Wrong-mode APIs fail explicitly. |
| `llvm.x86.{vmread,vmwrite.mem,invept,invvpid,vmclear,vmptrld,vmptrst,vmxon}.address` and `.address32` | x86-64 and i386 respectively | Integer offset, constant address width and architectural segment-prefix byte; native access and VMX completion remain instruction-owned. VMPTRST is void; the other seven return i8 status. |
| `llvm.x86.rdmsr`, `llvm.x86.wrmsr` | i386 and x86-64 | i32 MSR index and full i64 value, transported through ECX and EDX:EAX. Unused reads retain their side effects. |
| `llvm.x86.wrmsrns`, `llvm.x86.clts` | i386 and x86-64 | Operand-free WRMSRNS uses ECX and EDX:EAX; CLTS retains its ordered processor-state effect. |
| `llvm.x86.rdmsrlist`, `llvm.x86.wrmsrlist` | x86-64 | Two table pointers and a full i64 mask, with actual RCX completion; table memory and fault ordering stay inside the instruction. |
| `llvm.x86.inbyte/inword/indword`, `llvm.x86.outbyte/outword/outdword` | i386 and x86-64 | Native port I/O through DX and AL/AX/EAX; unused reads remain observable. |
| `llvm.x86.cli`, `llvm.x86.sti`, `llvm.x86.invlpg` | i386 and x86-64 | Ordered state effects; CLI/STI preserve arithmetic flags, and INVLPG does not preload its address. |
| `llvm.x86.int` | i386 and x86-64 | Immediate interrupt vector; native instruction with ordered memory effects and a resumable continuation under the handler ABI. NeverC exposes the raw `__builtin_ia32_int` and retains the separate Microsoft `__int2c` non-returning assertion contract. |
| `llvm.x86.sgdt/sidt/lgdt/lidt` | i386 and x86-64 | Instruction-owned six-byte or ten-byte descriptor accesses, selected by code mode. |
| `llvm.x86.{lar,lsl}.{reg,mem}{16,32,64}` | i386 and x86-64; 64-bit results require x86-64 | Returns `{value, i8 ZF}`. Success retains the native result; failure returns the supplied prior value. Memory forms own their m16 selector read. |
| `llvm.x86.{lar,lsl}.mem{16,32,64}.address`, plus `.address32` for 16/32-bit results | x86-64 and i386 respectively | Integer offset, constant address width and segment-prefix byte, followed by the prior destination. The native m16 read and value/ZF completion stay together. |
| `llvm.x86.lkgs.address` | x86-64 | Integer offset plus constant address width and segment prefix; the actual instruction owns the selector read and privileged descriptor effects. |
| `llvm.x86.lsl` | i386 and x86-64 | Compatibility with NeverC's Microsoft `__segmentlimit`; ordered query with a 32-bit result, unspecified on failure. |
| `llvm.x86.arpl.reg`, `llvm.x86.arpl.mem`, `llvm.x86.arpl.mem.address32` | i386 | Register form returns adjusted i16 destination and i8 ZF; memory forms own m16 conditional access. Explicit address width/prefix select legacy addressing; ordinary pointers retain DS independently of register allocation. Native flags other than ZF are preserved. |
| `llvm.x86.hreset` | i386 and x86-64 | Full i32 EAX control input, canonical ignored imm8 zero and native privilege/feature validation. |
| `llvm.x86.invlpgb`, `llvm.x86.invlpgb32` | x86-64 and i386 respectively | Integer rAX control/address, i32 EDX identifiers and i32 ECX count/page-size inputs. No compiler memory dereference; wrong-mode APIs fail explicitly. |
| `llvm.x86.invlpgb.addr32` | x86-64 | Explicit `67` address-size override, complete EAX address/control and i32 EDX/ECX inputs, without compiler dereferencing. |
| `llvm.x86.tlbsync` | i386 and x86-64 | Actual ordered translation synchronization; no invented completion or replacement compiler fence. |
| `llvm.x86.lkgs.reg`, `llvm.x86.lkgs.mem` | x86-64 | i16 register selector or instruction-owned m16 read; native GS descriptor/selector and IA32_KERNEL_GS_BASE effects. |
| `llvm.x86.{verr,verw}.{reg,mem}` | i386 and x86-64 | i16 register selector or instruction-owned m16 read, returning actual i8 ZF; implicit descriptor reads stay native. |
| `llvm.x86.{sldt,str,smsw}.reg{16,32,64}`, `llvm.x86.{sldt,str,smsw}.mem` | i386 and x86-64; reg64 requires x86-64 | Raw native register result or an exact m16 store; wider SMSW results retain their architectural upper bits. |
| `llvm.x86.{lldt,ltr,lmsw}.{reg,mem}`, `llvm.x86.invd` | i386 and x86-64 | Native selector/control input and processor-state effects, including LTR's descriptor busy-bit write. |
| `llvm.x86.encls`, `llvm.x86.enclv` and their `32` variants | x86-64 and i386 respectively | Four natural-width register inputs/results plus `CF | (ZF << 1)`; leaf selection uses EAX and all memory/state validation stays native. Flag-preserving leaves have no defined scalar status. |
| `llvm.x86.enclu.bounded`, `llvm.x86.enclu.bounded32` | x86-64 and i386 respectively | Constant natural-width rAX selects one of nine fallthrough leaves through low EAX; four register results and CF/ZF retain native completion. Entry/exit/resume, dynamic and unknown leaves are rejected. |
| `llvm.x86.getsec.bounded`, `llvm.x86.getsec.bounded32` | x86-64 and i386 respectively | Constant low EAX selects CAPABILITIES (0), PARAMETERS (6), SMCTRL (7) or WAKEUP (8); four natural-width register inputs/results retain unchanged bits on leaf-dependent paths. Transferring, reserved and dynamic leaves are rejected. |
| `llvm.x86.vmload`, `llvm.x86.vmsave`, `llvm.x86.invlpga` and their `32` variants | x86-64 and i386 respectively | Integer rAX VMCB physical address or linear invalidation address; INVLPGA also reads the complete ECX ASID. No compiler dereference; default address width only. |
| `llvm.x86.{vmload,vmsave,invlpga}.addr32` and `.addr16` | x86-64 and i386 respectively | Explicit address-size override with i32 or i16 address input; the native `67` prefix, full i32 INVLPGA ASID and instruction-owned memory effects survive lowering. |
| `llvm.x86.stgi/clgi/clac/stac/hlt`, `llvm.x86.swapgs` | i386 and x86-64; SWAPGS requires x86-64 | Ordered native GIF, AC, halt/resume and GS-base effects, preserving arithmetic flags. HLT is resumable, with neither `noreturn` nor `willreturn`. |
| `llvm.x86.sysret32`, `llvm.x86.sysret64` | x86-64 | Explicit operand-width PC/flags and an i64 destination stack. A terminal carrier expands to adjacent MOV-to-RSP and SYSRET at final MC emission. No compiler-frame access or ABI epilogue may follow the stack switch. |
| `llvm.x86.sysexit32`, `llvm.x86.sysexit64` | protected code16, i386 and x86-64; the 64-bit form requires x86-64 | Explicit operand-width PC/stack, nonreturning control and ambient instruction-boundary flags. The native instruction installs the destination stack and MSR-selected segments. |
| `llvm.x86.vmfunc.eptp.switch` | i386 and x86-64 | VMFUNC leaf 0, EAX=0 and complete i32 ECX EPTP index; native validation and VM exit behavior, without a fabricated VMfail status. |
| `llvm.x86.cpuidex` | i386 and x86-64 | Leaf/subleaf inputs and four i32 output slots for EAX/EBX/ECX/EDX, retaining the caller's nonvolatile registers. |
| `llvm.x86.readcr/readdr`, `llvm.x86.writecr/writedr` | x86-64 | Immediate register selector, full i64 values and ordered, potentially trapping accesses. CR0/2/3/4/8 and DR0..7 retain their native encodings and undefined arithmetic flags. |
| `llvm.x86.readcr32/readdr32`, `llvm.x86.writecr32/writedr32` | i386 | Same contract with i32 values; CR8, invalid selectors and wrong-mode APIs fail explicitly. |
| `llvm.x86.movsb/movsw/movsd.rep/movsq`, `llvm.x86.stosb/stosw/stosd/stosq` | x86-64 | One native REP operation with a full i64 element count, ambient DF, pointer/count clobbers and instruction-owned memory accesses. |
| `llvm.x86.movsb32/movsw32/movsd.rep32`, `llvm.x86.stosb32/stosw32/stosd32` | i386 | Same contract with i32 element counts; wrong-mode APIs fail explicitly. |
| `llvm.x86.inbytestring/inwordstring/indwordstring`, `llvm.x86.outbytestring/outwordstring/outdwordstring` | i386 and x86-64 | DX port, byte/word/dword elements and an i32 count zero-extended to RCX in 64-bit mode. Native REP retains I/O, memory and DF effects. |

The fork generates the instruction effects from TableGen. NeverC's pruned table
has a checked generator for the same VMX effects. The old NeverC VMREAD register
instruction followed by an unconditional store was shown to overwrite the
destination on VMfail; the fixed lowering uses the actual memory instruction.

Qualification includes LLVM machine verification, O0/O2 and IR-optimized output,
ELF/COFF/Mach-O generation, and the existing VMX encoding tests. Controlled
completion tests cover 268 LLVM cases across both word sizes, 134 NeverC cases,
and 134 cases compiling NeverC's actual IR through the full LLVM fork. They
check real instruction operands, full values, status results, dead-result
retention, unchanged failed-read destinations, and absence of premature memory
accesses, including unchanged and unmapped invalidation descriptors. NeverC's
25 ordinary intrinsic tests and 81 binary checks also pass.
The new builtin spellings are `__builtin_ia32_invept` and
`__builtin_ia32_invvpid`, taking a full-width selector and descriptor pointer.

Adding intrinsic IDs also uncovered two defects in NeverC's metadata sorter:
the overload bitmap did not move with the other signature tables, and only
chained DAGISel matchers were remapped. The latter had already left PCLMUL and
CRC32 patterns stale in the old compiler. The repaired generator covers both
chained and chainless patterns, keeps its baseline tables at the same revision,
and rejects ID changes that alter matcher byte lengths. Seven generator tests,
a zero-mismatch audit of all overload flags, and 12 SSE/SSSE3/SSE4/AES/PCLMUL/CRC
compilation probes qualify the metadata repair.

MSR qualification, including WRMSRNS, adds 64 LLVM cases across both word sizes,
32 NeverC cases, and 32 NeverC-to-fork cases. The i386 WRMSR tests exposed and now cover the
required custom legalization of its i64 input into EDX:EAX. The related counter
and XCR intrinsic code-generation regressions also pass.

MSRLIST adds 224 cases on each compiler route, covering full pointer/mask
transport, actual RCX results, operand liveness, memory ordering and nonvolatile
register restoration. Injected nonzero RCX completion is a compiler transport
probe, not a claim about normal architectural return or fault restart.
The fourteen port, descriptor and processor-state APIs add 264 LLVM cases,
132 NeverC cases and 132 NeverC-to-fork cases. These check access widths,
unmapped operands, unchanged sentinels, CPUID output slots and saved registers.
All four controlled-completion runners enable LLVM machine verification on
the NeverC route too. This exposed an incorrect CLI/STI dependency on arithmetic
EFLAGS; both backends now retain the processor-state effect without inventing
an arithmetic-flags input or clobber. NeverC's descriptor load/store effects
are also generated from a checked schema.

CR/DR qualification adds 1,650 LLVM cases across both word sizes, 858 NeverC
cases for each of the generic and Microsoft builtin spellings, and 858
NeverC-to-fork cases. The old NeverC lowering deleted unused register reads
and merged repeated ones at O2. The fixed lowering emits chained native reads
and expands writes to real MOVs before machine optimization; both describe
the undefined arithmetic flags. Tests cover every valid register index,
full values, dead/repeated reads, repeated writes, write/read sequences,
ordinary memory ordering, flag clobbers and nonvolatile registers. Machine
verification, O0/O2 and optimized IR, ELF/COFF/Mach-O generation, invalid mode
and selector diagnostics, 27 intrinsic tests and the 81 binary checks pass.
The new generic builtins are `__builtin_ia32_readcr`,
`__builtin_ia32_writecr`, `__builtin_ia32_readdr` and
`__builtin_ia32_writedr`. Five generator tests additionally protect the new
write pseudo's stable opcode and synchronized metadata tables.
NeverD uses the eight native CR/DR LLVM APIs when the linked SDK provides them;
the `32` suffix selects i386 rather than truncating a long-mode access. Older
SDKs retain the owned assembly contract with flags and memory clobbers. Both
C projections select the four generic NeverC builtins through `__has_builtin`
on every x64 object format. Stock C compilers use the same assembly effects;
COFF can also use real MSVC's implemented Microsoft intrinsics. A declaration
of a Microsoft intrinsic alone does not authorize an external function call.

`X86SystemRegisterAsm.h` owns the native-width plan, including the exact bank,
index, LLVM API and C builtin. LLVM-to-C validates both native calls and legacy
assembly: exact operands/types, legal register/mode, unknown memory effects,
and, for assembly, ATT text and flags clobbers. Missing write operands cannot
become a write of zero; wrong modes, dynamic indices, restricted effects and
missing result identities are rejected. DR4/5 retain their CR4.DE-dependent
behavior; DR8..15 are rejected by strict lifting because REX.R does not extend
the debug-register bank.
Regressions cover every legal CR/DR read/write, dead reads, all three object
formats, both C routes, O0/O2 compilation, and original-byte CPL3 fault
comparisons. The malformed-call matrix also covers missing effects, wrong
widths, extra/missing operands, memory attributes, bundles and dialect changes.
Both the native SDK and pinned r6 SDK pass 225 source fixtures checking the
native opcode in every generated object, including dead reads in all formats.
Each SDK also passes 936 compilations of both C projections through NeverC,
checking native IR with no assembly at O0/O2 on ELF, COFF and Mach-O. The native
SDK passes all four source-contract tests and 117 LLVM-to-C value regressions;
the old SDK skips only the new native-call contract test. NeverC's i386 cells
are explicitly skipped because its frontend targets x64.

NeverD also maps scalar RDMSR/WRMSR and all six IN/OUT widths to the fork's
eight native LLVM APIs. `X86ScalarSystemNative.h` owns their names and operand
widths. Both C projections select the portable NeverC builtins without relying
on Microsoft declarations on ELF or Mach-O; other C compilers retain the owned
assembly or real MSVC implementation. LLVM-to-C admits only complete calls
with exact widths, ordered unknown memory effects and valid result identities.
Dead reads remain observable. A propagated 16-bit DX constant above 255 stays
16-bit; the older SDK assembly path no longer silently truncates it to imm8.

The scalar-source matrix covers 126 machine-code fixtures across x86/x64 and
ELF/COFF/Mach-O, both pipeline modes, both C routes and O0/O2 compilation.
Long-mode ELF probes compare CPL3 faults with the original bytes. Both the
native SDK and pinned r6 SDK pass this matrix and 504 NeverC compilations each,
requiring native IR with no assembly and the exact constant port argument
after optimization. The native SDK passes 117 LLVM-to-C value regressions;
both SDKs pass six system-side-effect tests. NeverC's i386 cells are explicit
skips, as is r6's unavailable native-call contract test. These checks qualify encoding, operand
transport and native fault retention, not successful privileged hardware I/O.

The raw software-interrupt API requires a constant vector in 0..255 and
preserves the continuation after an interrupt handler returns. NeverC's
Microsoft `__int2c` spelling deliberately retains its existing `noreturn`
assertion convention; it now also uses the shared `llvm.x86.int` IR instead of
an unresolved private call in the full LLVM fork. The distinction is covered
at O0/O2, including negative immediate-range checks.

Interrupt qualification passes 72 full-LLVM and 36 cases per C route across
both code modes and all three object formats. Controlled completions check
input liveness, repeated operations, ordered memory, preserved nonvolatile
registers and stack restoration. Each route also passes 524 Linux x64 native
sigreturn comparisons and four unhandled-fault checks against independent
INT 2C bytes. Both C routes retain two Microsoft assertion contracts through
object emission. All 54 focused intrinsic/header tests and 81 binary
regressions pass. Those raw compiler-interface checks do not qualify privileged
interrupt gates or an arbitrary handler's machine-state ABI.

The separate [explicit x64 continuation](x64-continuation-source.md) V6 profile
now owns canonical `INT3` and all 256 `INT imm8` vectors at CPL0. It reads the
selected IDT gate, applies descriptor accessed-bit effects, writes the complete
five-word stack frame and returns the handler state before executing it. The
source uses explicit architectural state instead of an inferred service ABI,
including vectors 0x29/0x2c/0x2d. Both C routes at O0/O2 compare 65,536 INT imm8
state/RAM outcomes against original bytes on an independent KVM vCPU. The
[qualification record](evidence/x86-software-interrupts-2026-10-29.json)
binds these checks and 363 passing continuation, audit, export and proof
regressions to the tested sources and dependency snapshots. This
does not cover prefixed encodings, INT1, CPL3 entry, hardware exception error
codes, fault delivery, CET/FRED or execution of an arbitrary handler.

REP qualification adds 1,000 LLVM cases across both code modes and 544 cases
on each NeverC builtin spelling and the NeverC-to-fork route. MOVS/STOS execute
in Unicorn against a sequential byte oracle covering all widths, both DF
directions, zero/one/seven elements, unaligned overlap, zero-count unmapped
pointers, input liveness and ordinary memory ordering. Controlled completions
cover port I/O and full-width pointer/count transport. DF is changed only at
the instruction boundary and restored before C resumes; the ABI requirements
remain unchanged. This does not qualify hardware port I/O or fault restart.
The new generic builtins use the `__builtin_ia32_` prefix, including
`__builtin_ia32_movsd_rep` for the dword move. MOVS's Microsoft builtin source
type is now correctly const-qualified. All 28 intrinsic tests and 81 binary
checks pass, together with LLVM's native-string and ordinary memcpy/memset
regressions. ELF/COFF/Mach-O generation and AT&T/Intel assembly round trips
also cover a repaired `movsdi` typo in the existing REP MOVSD Intel printer.

The register-result VMREAD and memory-source VMWRITE forms add 520 full-fork
cases and 260 cases each on NeverC and the NeverC-to-fork route. Tests cover
full-width values, each result independently, discarded results, repeated
accesses with independent statuses, ordinary memory barriers, saved registers
and unmapped memory-source boundaries. The corresponding generic builtins are
`__builtin_ia32_vmread_reg(field, prior, status_pointer)` and
`__builtin_ia32_vmwrite_mem(field, source_pointer)`. The former returns the
word and performs an ordinary C store of the status byte; that pointer is not
an architectural VMREAD memory destination. Machine verification, O0/O2,
optimized IR, wrong-mode diagnostics, all three native object formats, the
29 intrinsic tests and 81 binary checks pass. The existing VMX completion
matrix remains green. Four new generator tests protect the multi-result IIT
encoding without changing older long-signature offsets; the complete overload
audit reports zero mismatches after inserting the two NeverC intrinsic IDs.

NeverC now has native `tdpbf8ps`, `tdpbhf8ps`, `tdphbf8ps`, `tdphf8ps`,
`tileloaddrs64`, `tileloaddrst164` and historical `tmmultf32ps` builtins, including
their features, immediate checks, intrinsic types, opcode tables and both
assembler dialects. Full-fork, NeverC and NeverC-to-fork qualification each pass
10,794 checks: all 336 distinct tile triples per compute operation, all load
destinations, O0/O2, ELF/COFF/Mach-O, assembly round trips, forced EVEX assembly
with high GPRs, and controlled completions with full pointers/strides, repeated
operations, tile bank inputs/outputs, ordinary memory effects and saved C
registers. These completions inject results; they do not qualify hardware AMX
arithmetic, configuration validity, cache hints, faults or restart behavior.

Both compilers reject a function that mixes physical tile interfaces with
compiler-managed `x86_amx` values. Previously, NeverC could synthesize a tile
configuration for a managed value while a physical FP8 operation used other,
unconfigured tiles; LLVM's incremental model check also missed compute/row
forms. Whole-function classification closes that gap, and invalid physical
tile indices fail in release builds too. LLVM's 38 AMX regressions, NeverC's
32 intrinsic tests, 81 existing binary checks and the complete intrinsic
overload audit pass. The table generator preserves existing opcode/feature IDs.

The twelve AMX row forms now have native NeverC builtins and matching LLVM
signatures: `tcvtrowd2ps/d2psi`, `tcvtrowps2bf16h/hi/l/li`,
`tcvtrowps2phh/hi/l/li` and `tilemovrow/i`. Results retain all 512 bits, using
float, bfloat16, float16 or integer vectors. Tile indices are constant in
`[0, 7]`; NeverC rejects nonconstant and out-of-range immediate rows, preserves
all encoded imm8 values, and retains every bit of dynamic 32-bit row operands.
Both `amx-avx512` and `avx10.2` are required through target attributes or their
`-m` switches. Dead/repeated reads remain observable, and row calls participate
in the physical/managed tile ownership check.

Full LLVM, NeverC and NeverC-to-fork routes each pass 20,570 row checks:
O0/O2, ELF/COFF/Mach-O, both assembly dialects, all tiles, every imm8, all 32
row GPR and ZMM numbers, repeated reads, four vector element types and injected
512-bit completions. A 32-result pressure case checks spill/reload flow and
Win64 nonvolatile XMM preservation. Scalar instructions execute in Unicorn;
vector moves and native AMX completions are handled by the harness, so this
does not qualify AMX arithmetic, faults, restart or hardware availability.
The new row coverage also passes 36 NeverC regression tests, the 81 existing
binary checks, all 20 generated-table checks and an overload audit with zero
mismatches. LLVM's 39 selected tests cover the existing AMX suite and the
legacy `avx10.1-256` feature spelling used by NeverC IR.

NeverC's `<immintrin.h>` also exposes standard physical `_tile_*` wrappers
for configuration, loads/stores, compute and all row forms. They call native
builtins and are installed with the x86 resource headers. Public-header
compilation passes O0/O2 for all three object formats; all 37 related tests
pass. This exposed and fixed three C23-incompatible bit casts in the existing
FP16 headers using representation-preserving copies. An isolated installed
header probe emits native AMX IR. The plugin target schema is regenerated for
the new instructions/features and earlier register-effect fixes; both target
schemas pass their generator check. Its lockstep digest changes, so plugins
must negotiate the updated schema instead of retaining old feature IDs.

The explicit AMX batch adds thirteen matching LLVM/NeverC APIs: seven memory
forms preserve offset, stride, 32/64-bit address width, segment override and
forced VEX/EVEX; six register-row forms preserve the legacy/extended GPR class
and all row-selector bits. Existing immediate-row interfaces remain native.
`X86AmxNative.h` maps NeverD's bank descriptor to these APIs and the exact
function feature requirements. HighC and LLVM-to-C select NeverC builtins via
the compiler capability marker, with the existing exact assembly fallback for
other compilers and old SDKs. LLVM-to-C validates the native declaration,
operand controls and unknown-memory effects before admitting row vectors.
The LLVM release pin and submodule remain unchanged pending the remaining
instruction work and final release qualification.

Each compiler route passes 11,136 explicit-control checks, including both
assembly dialects and 512-bit result flow under register pressure. These
controlled completions are not physical AMX arithmetic/fault/restart results.
NeverD's generated HighC and LLVM-to-C complete 1,512 native IR compilations
and 1,512 target-object compilations per SDK across ELF/COFF/MachO and O0/O2.
This includes constant-zero extended row selectors and uses the machine
verifier; native IR generation alone did not expose NeverC's old R16D zeroing
pseudo restriction. The NeverC backend now follows the full fork's REX2 XOR
expansion for that case.

LAR/LSL now have twelve native result/status interfaces, covering 16/32/64-bit
results and register/memory selectors. NeverC's spellings are
`__builtin_ia32_{lar,lsl}_{reg,mem}{16,32,64}(selector, prior, zf_pointer)`.
The memory selector is a `const void *`; the m16 access remains inside the
instruction. The ZF pointer receives an ordinary C store after completion.
These result widths name the operand size, independently of code mode. A
lifted 32-bit destination in long mode must still merge its full old register
on failure; an i32 intrinsic alone cannot retain those upper bits.

The full LLVM route passes 1,972 encoding/completion checks, and NeverC plus
NeverC-to-fork each pass 1,174. They cover independent result/ZF uses, failure
preservation, dead/repeated reads, live inputs, memory ordering, saved registers,
unmapped selector boundaries, O0/O2, ELF/COFF/Mach-O and both assembly dialects.
The two C routes additionally pass 25 real Linux x64 user-mode cases each,
comparing null and current-CS selectors with an independent assembly oracle.
LAR's undefined result bits are masked only in the comparison, not invented by
the intrinsic. The legacy `__segmentlimit` is now chained in NeverC and accepted
by the full fork. Ten LLVM regressions, optimized-IR retention, all 39 NeverC
intrinsic tests, 81 existing binary checks and 20 generator tests pass. The
complete overload audit reports zero mismatches. VMCS completion regressions
remain green after sharing the frontend's value/status extraction helper.

The [protected code16 query qualification](evidence/x86-native-code16-descriptor-queries-2026-11-03.json)
extends the full fork's explicit-address LAR/LSL `.address32` APIs to code16
with the 32-bit stack/pointer ABI. Result width and address width remain
independent. The native original-byte oracle passes 573,440 complete state
pairs in code16 and 573,440 code32 regression pairs across O0/O2 and local
P/E cores. It covers every segment prefix, live/dead value/ZF uses, rejected
selectors, nonflat CS/FS/GS, operand/descriptor paging faults and alignment
faults. Compiled returns check the supplied prior, value, ZF and saved registers;
corrupted input transport and returned ZF are independent negative controls.

The shared KVM fixture now separates CS-relative RIP from linear debug
addresses, retaining flat callers and their ARPL, far-pointer/segment-load,
frame-return and system-return regressions. Nine LLVM tests, six NeverC
frontend/native-address tests and ten backend tests pass. The existing three
format completion matrices retain 4,704 full-LLVM and 2,928 checks on each C
route, including 96 native queries and 112 LKGS CPL3 faults per C route.
This does not enable NeverC's i386 frontend, a general NeverD i386 dispatcher,
real/VM86, asynchronous events or arbitrary source-segment caches. The final
LLVM release, SDK pin and submodule update remain gated on global completion.

Native HRESET, INVLPGB, TLBSYNC and both LKGS forms now have matching NeverC
builtins. INVLPGB's original machine descriptions omitted ECX; both forks now
retain its count/page-size input alongside rAX and EDX. The five NeverC builtin
names are `__builtin_ia32_hreset`, `__builtin_ia32_invlpgb`,
`__builtin_ia32_tlbsync`, `__builtin_ia32_lkgs_reg` and
`__builtin_ia32_lkgs_mem`. The full fork also exposes the i386 INVLPGB API.
NeverC's standard `_hreset` wrapper in `<x86gprintrin.h>` emits native IR and is
qualified through an isolated resource-header installation.

These additions pass 424 full-LLVM checks and 340 checks each on NeverC and
NeverC-to-fork. The matrices retain all input bits, repeated operations,
surrounding memory and conditions, nonvolatile registers and unmapped LKGS
boundaries. Both assembly dialects and all three object formats cover every
one of the 16 LKGS register operands and memory-base registers. Eleven LLVM
regressions, 41 NeverC intrinsic tests, 81 binary checks, 23 generator tests,
12 plugin tests and a zero-mismatch overload audit pass. The plugin schema adds
only the two LKGS opcodes and INVLPGB's missing implicit ECX; all prior opcode,
register and feature identities stay unchanged. These are compiler-transport
checks with controlled native boundaries, not hardware qualification of TLB
broadcasts, descriptor loading or processor-history reset.

The next native batch supplies 23 matching LLVM/NeverC interfaces for
VERR/VERW, SLDT/STR, SMSW, LLDT/LTR/LMSW and INVD. Verification returns the
actual ZF byte. Read APIs select 16/32/64-bit register results; memory forms
retain an instruction-owned m16 access. In particular, SMSW's wider register
results are not replaced by a zero-extended 16-bit read. LTR now declares its
implicit descriptor read and busy-bit write; LLDT, LKGS and VERR/VERW retain
their implicit descriptor reads in both forks. Privilege, UMIP and descriptor
validation remain native, following Intel's
[instruction reference](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html).

This batch passes 1,958 full-LLVM encoding/completion checks and 1,030 checks
each for NeverC and NeverC-to-fork. Both C routes also pass 28 isolated real
Linux x64 user-mode comparisons with independent assembly oracles. Disposable
QEMU TCG guests pass 174 CPL0 checks through full LLVM (i386/x64, O0/O2), plus
92 each through NeverC and the bridge. These execute actual generated
instructions against guest GDT/LDT/TSS and CR0 state, checking both loading
forms, LTR's busy bits, exact m16 stores and LMSW's inability to clear PE.
TCG's INVD fallthrough does not qualify physical cache discard. Thirteen LLVM
regressions, 42 NeverC intrinsic tests, 81 existing binary checks, 23 generator
tests, 340 earlier bounded-system checks and 12 plugin tests pass; the
intrinsic overload audit has zero mismatches. No opcode, register, feature or
plugin-schema identity changes in this batch.

The CPL0 bridge consumes NeverC's native bitcode output, allowing the full
LLVM reader to upgrade legacy pointer/shift constant expressions that its text
parser no longer accepts. The optimized descriptor construction remains
unchanged; no fixture-specific runtime boundary is needed. This qualifies the
tested bitcode migration and native APIs, not every cross-version IR feature.

The SGX batch adds native ENCLS/ENCLV APIs, capturing all four natural-width
registers and CF/ZF before flag arithmetic. NeverC provides matching builtins
and installed `_encls_u32`/`_enclv_u32` wrappers through `<immintrin.h>` and
`<x86intrin.h>`. Wrong code modes and missing `sgx` target features fail
explicitly. For leaves that preserve arithmetic flags, callers must preserve
their explicit incoming flag state; the returned flag byte is not a status.
ENCLU's entry/exit/resume continuations remain outside these APIs.

The subsequent bounded ENCLU batch adds EREPORT, EGETKEY, EACCEPT, EMODPE,
EACCEPTCOPY, EVERIFYREPORT2, EDECCSSA, EREPORT2 and EGETKEY256 (leaves 0, 1,
5..11). The first argument is `immarg`; the backend materializes its complete
value in rAX instead of copying an unselected target constant to a register.
The shared leaf predicate rejects EENTER, ERESUME, EEXIT and unknown leaves.
NeverC provides `__builtin_ia32_enclu_bounded` and the installed
`_enclu_bounded_u32` macro, which evaluates its data-array expression once.
Code-mode and feature checks include rejecting code16.

The bounded ENCLU matrix passes 6,048 full-LLVM checks and 3,528 on each C
route, plus 36 real CPL3 fault boundaries per C route. It covers every allowed
leaf, upper RAX bits, independent and combined outputs, dead/repeated calls,
ordering, unmapped implicit memory, callee-saved registers, O0/O2, ELF/COFF/
Mach-O and assembly round trips. The original ENCLS/ENCLV matrices also pass
again. Twenty-five LLVM regression files, 51 NeverC intrinsic/header tests,
81 binary checks, 26 generator tests, 12 plugin tests and six isolated
installed-header probes pass; the overload audit has zero mismatches. Only
ENCLU's implicit register uses/defs change in the plugin schema, retaining all
18,495 opcode identities. This does not qualify successful enclave execution,
incoming flag preservation, AEX or nonlocal continuations. NeverD's strict
lifter rejected ENCLU at that stage. The later bounded state integration
below now admits proven returning leaves.

SGX qualification passes 1,344 full-LLVM checks and 784 each for NeverC and
the bridge, covering every register/status output, dead/repeated operations,
unmapped integer inputs, ordering, nonvolatile-register restoration, O0/O2,
three object formats and both assembly dialects. Each C route also passes
eight real Linux x64 CPL3 fault comparisons with independent byte oracles.
Sixteen LLVM regressions, 44 NeverC intrinsic tests, 81 existing binary checks,
23 generator tests and 12 plugin tests pass; the overload audit has zero
mismatches. Isolated installed-header probes emit native IR on ELF, COFF and
Mach-O targets. The plugin schema updates only ENCLS/ENCLV implicit register
effects, retaining all opcode/register/feature identities. These checks
qualify compiler transport and CPL3 faults, not successful privileged SGX
operations, EPC updates or enclave/VMX transitions.

The bounded virtualization batch adds thirteen full-LLVM interfaces and ten
matching NeverC builtins for VMLOAD/VMSAVE/INVLPGA, STGI/CLGI, SWAPGS,
CLAC/STAC, HLT and VMFUNC EPTP switching. NeverC's Microsoft `__svm_*`
interfaces for those five SVM operations and `__halt` share the native
lowering. The machine descriptions now retain VMCB reads/writes and VMFUNC's
EAX/ECX inputs, remove incorrect arithmetic EFLAGS definitions from CLAC/STAC,
and allow code after HLT. SWAPGS and mode-sized SVM calls reject wrong modes.

This batch passes 532 full-LLVM transport checks and 280 each for NeverC and
the bridge, plus 40 real Linux x64 CPL3 fault comparisons on each C route.
Disposable QEMU TCG guests pass 52 CPL0 checks through full LLVM (i386/x64,
O0/O2) and 28 each through NeverC and the bitcode bridge. These exercise
VMSAVE/VMLOAD restoration of three MSRs, AC changes, both GS-base exchanges,
GIF masking of a pending PIC interrupt and HLT resumption after a timer
interrupt. INVLPGA fallthrough does not qualify physical TLB invalidation;
successful VMFUNC in VMX non-root operation remains unqualified. Seventeen
LLVM regressions, 45 NeverC intrinsic tests, 81 binary checks, 23 generator
tests, 12 plugin tests and the zero-mismatch overload audit pass. The shared
guest-runner change also passes 174 prior descriptor-state CPL0 checks.
Installed Microsoft header probes emit native IR at O0/O2. Plugin schema
changes are limited to CLAC/STAC flag definitions, HLT's terminator property
and VMFUNC register inputs; opcode/register/feature identities are unchanged.

SVM address-size interfaces now cover explicit addr32 in long mode and addr16
in i386 mode. The full fork adds six APIs and NeverC adds the three long-mode
builtins. Machine pseudos retain exact AX/EAX/ECX dependencies and VMCB memory
effects; final MC lowering emits the real opcode with `67`, retaining both
binary encoding and assembly round trips. Wrong code modes, including a
code16 target, fail explicitly. NeverC appends three internal opcodes while
retaining every earlier opcode, register and feature record unchanged.

The expanded default/override matrix passes 700 full-LLVM checks and 364 each
for NeverC and the bridge, with 52 CPL3 fault comparisons on each C route.
QEMU TCG passes 104 full-LLVM CPL0 checks and 56 each for NeverC and the bitcode
bridge, using a VMCB below 64 KiB for the addr16 case. Eighteen LLVM regressions,
46 NeverC intrinsic tests, 81 binary checks, 26 generator tests and 12 plugin
tests pass; the overload audit has zero mismatches. Installed Microsoft
interfaces retain their intended default-width native calls. These results
include the earlier default-width operations; physical TLB behavior and
successful VMFUNC retain the qualification limits above.

The next bounded batch adds native i386 ARPL register/memory APIs and a
long-mode INVLPGB addr32 API. ARPL's machine description now ties the prior
destination to its result and declares EFLAGS plus native memory read/write
effects. No ordinary preload or unconditional store replaces the instruction.
The initial full-LLVM qualification passed 960 compiler/ISA cases across three
formats and O0/O2, plus 16,480 real Linux IA32 result/fault comparisons. Its independent
raw-instruction oracle includes read-only and inaccessible pages. That initial
qualification covered the full LLVM i386 backend; the later native source
integration adds Clang builtins.

The [protected code16 qualification](evidence/x86-native-code16-arpl-2026-11-03.json)
extends those native APIs to 16-bit code with the 32-bit pointer/stack ABI.
It records 30,720 complete state pairs in code16 and 30,720 code32 regression
pairs, across O0/O2 and the local P/E cores. The native matrix includes all RPL
pairs, aliased inputs, used/unused results, CPL0/CPL3, read-only/missing and
cross-page operands, explicit DS cache states and original #GP/#PF/#AC frames.
Input transport and returned ZF have independent corrupt-output controls.
The three-format/IA32 oracle still passes; the shared fault-observation helper
also passes 127,680 protected far-pointer regression pairs. NeverC has no legacy source target or ARPL builtin. General original-machine
source dispatch remains a separate boundary. Real/VM86, asynchronous events and device memory remain separate
contracts, and the final LLVM release/pin gate remains open.

NeverC exposes `__builtin_ia32_invlpgb_addr32` with three unsigned i32 operands.
The INVLPGB matrix passes 452 full-LLVM checks and 368 each for NeverC and the
bridge, retaining the explicit address prefix, full EDX/ECX and live wide
source values. Twenty LLVM regressions, 46 NeverC intrinsic tests, 81 binary
checks, 26 generator tests and 12 plugin tests pass; overload metadata has zero
mismatches. The plugin schema appends only `INVLPGB64_ADDR32` at opcode 18494;
every earlier instruction, register and feature record remains unchanged.
This transport evidence does not independently qualify hardware TLB broadcasts.

NeverC's public `_mm_extract_ps` now reinterprets the vector before its
integer-lane extraction instead of requiring an unsupported C23
`__builtin_bit_cast`. Three header regressions and all 46 intrinsic regressions
pass. They include 8,288 native lane/bit-pattern checks, single evaluation,
immediate diagnostics, and all three formats at O0/O2; six isolated installed-
header compilation checks pass too.

Bounded GETSEC now transports all four natural-width registers, including the
unchanged EBX/ECX paths of PARAMETERS. The allowed leaves preserve arithmetic
flags; the API neither consumes compiler flags nor returns a scalar status.
Frontend and backend validation share `X86SmxIntrinsics.h`, reject code16 and
wrong word sizes, and do not require the unrelated SGX feature. Native
processor, CR4.SMXE, privilege, chipset and measured-environment checks remain
inside GETSEC. This follows [SDM 093 Volume 2D](https://cdrdv2.intel.com/v1/dl/getContent/671143),
chapter 7. NeverD rejected GETSEC at that stage; the later bounded state
integration below supplies its explicit state and CFG leaf proof.

GETSEC qualification passes 608 full-LLVM checks and 304 checks on each NeverC
route, plus 16 real CPL3 boundaries per C route. It covers all four leaves,
full-width inputs, every register output, dead/repeated calls, ordered memory,
unmapped scalar inputs and all three native formats. The independent-byte
oracle compares both faults and query results when the host permits execution.
The shared harness now runs full LLVM's default O2 IR pipeline too; its SGX
and bounded ENCLU matrices still pass (1,344/784/784 and 6,048/3,528/3,528).
All 56 focused compiler tests, 81 binary checks, 26 generator tests and 12
plugin checks pass, with no overload-bitmap mismatch. Only GETSEC opcode 1355's
implicit RDX definition changes in the plugin schema; all 18,495 opcode IDs
remain stable. These are compiler-transport and CPL3-boundary checks, not
successful measured-environment qualification.

VMX explicit-address APIs accept the natural-width selector (when present),
natural-width offset, constant address bits and constant segment-prefix byte.
Widths are 32/64 in long mode and 16/32 in i386; code16 and mismatched API modes
fail explicitly. Prefix zero selects native DS, and `26/2e/36/3e/64/65` select
ES/CS/SS/DS/FS/GS. These are prefix bytes, not LLVM address-space IDs. The
offset is truncated before native segment-base addition. The compiler follow-up
uses a constrained AX/CX/DX/BX carrier for 32/64-bit data addresses and SI/DI for
i386 16-bit addresses. The carrier remains constrained through final MC lowering;
register allocation respects reserved realignment and PIC bases. Dedicated
machine nodes retain memory effects and EFLAGS definitions.
The APIs do not introduce ordinary loads or stores around the VMX operation.
NeverC exposes all eight matching `__builtin_ia32_*_address` builtins.

The compiler follow-up at LLVM `854ff50fb` and NeverC `aac4862c5` adds the
`0x100` stack-reference bit to supported memory controls. With a 64-bit offset,
it retains an original stack-default operand's noncanonical `#SS` provenance
using `[RBP + (offset - RBP)]`, without replacing RBP or probing memory. An SS
prefix alone still describes a data-default reference. FS/GS and address32
cannot use the bit. Descriptor/VMX, compact/four-source, RAO/CMPccXADD and AMX
configuration APIs support it. AMX row-memory subsequently gained the isolated
leaf contract described below; MPX still needs its state contract. NeverD's AMX
configuration path now carries it through descriptor version 2 and both source
routes; the other decoded native-memory families remain guarded until their IR
and all output routes transport the same provenance.

The compiler change passes 82 LLVM regression files, 84 NeverC native/frontend
tests, 91 plugin checks, 53 generator tests and 89 binary tests. Independent LAR
oracles pass 462,840 result, stack-canary and noncanonical-fault comparisons at
O0/O2/O3. Descriptor, descriptor-state, VMX, AMX and atomic completion checks
pass on full LLVM, NeverC and NeverC-to-fork routes. These checks do not qualify
physical AMX, APX or four-source execution, and the production SDK pin is unchanged.

Qualification passes 8,416 full-LLVM checks and 4,208 checks on each C route,
plus 896 real CPL3 fault boundaries per C route against independent raw bytes.
It covers every width/prefix choice, three formats, both assembly dialects,
all VMX status values, conditional VMREAD stores, repeated/dead results,
live values, callee-saved registers, memory ordering and unmapped addresses.
All 27 LLVM regression files, 58 focused compiler tests, 81 binary checks,
29 generator tests and 12 plugin checks pass, with no overload-bitmap mismatch.
Existing VMCS register/memory and management completion matrices still pass on
all three routes. NeverC appends eight machine opcode records (18,503 total),
leaving all prior records, register IDs and features unchanged. Its new schema
digest is `65dca7dac754d4d908794896a9b9619c64eb112604cd2da8acd79ac230f7ec1e`.

These tests qualify compiler transport and CPL3 faults, not successful
privileged VM entry or segment descriptor validation. Other memory instruction
families still need explicit segment/address-width APIs; forced EVEX/APX
selection is separate. NeverD's existing assembly paths still need migration
for the remaining instruction families. The final LLVM release and pin remain
gated on the complete work described above.

NeverC commit `c15e522eb` adds header-free VMX builtins for VMREAD, VMWRITE,
VMCLEAR, VMPTRLD, VMPTRST, VMXON, VMXOFF, VMLAUNCH and VMRESUME. The
`__builtin_ia32_*` names work on ELF, COFF and Mach-O without Microsoft headers
or language extensions. They share the existing native IR and instruction-owned
memory effects; the Microsoft names remain available. All 59 focused compiler
tests and 81 binary checks pass, as do 134 completion/fault-boundary cases for
the portable builtins on each backend and the legacy Microsoft route.

NeverD now selects native LLVM calls for the 13 owned VMX operand forms and
five SVM operations when the SDK supplies the qualified explicit-address APIs.
The shared mapping also covers long-mode SVM address-size overrides. VMFUNC
now selects the native EPTP-switch API when the typed EAX operand is proven
zero. Unknown/nonzero leaves retain the original two-register assembly
contract; the named leaf-zero API cannot represent arbitrary future leaves.
Old SDKs retain their validated assembly lowering until the final release pin
changes; no unknown `llvm.*` declaration is fabricated.

The native boundary converts VMX status 0/1/2 into the existing CF/ZF bytes.
Register VMREAD uses an explicit zero prior, and the lifter still selects the
original architectural destination on failure. Memory VMREAD remains a native
conditional write. Default memory operands retain pointer escapes; FS/GS use
integer offsets after the lifter's address-size arithmetic, with segment-base
addition owned by the native instruction. This preserves effective-address
semantics without promising the original physical register allocation or prefix
spelling. VMPTRST and VMXOFF produce cleared lifted flags only after their
native void operation returns.

HighC and LLVM-to-C share compiler selection and completion conversion. NeverC
uses the portable builtins; compilers without the qualified interfaces use the
exact native assembly fallback. Both the old assembly IR and new native IR
feed this C projection. A VMX offset alone no longer causes HighC to require
Clang address-space pointers. Raw LLVM calls outside the admitted mode, result,
memory-effect or normalized-address contract are rejected.

The source matrix compiles 426 native modules across both code modes, three
object formats, default/NoOpt, FS/GS and long-mode narrow SVM addresses. Both C
routes pass 888 NeverC IR compilations across the same x64 address choices,
formats and pipeline modes at O0/O2, with native intrinsic calls and no inline
assembly. Controlled C completion checks cover all three VMX statuses, one
evaluation per operation, high-bit operands and VMREAD's failed-read prior.
They do not claim successful privileged VM entry, VM exit or VMCB-state
qualification. The production SDK tag, checksums and submodule are unchanged.

The next native mapping covers CLTS, implicit-register WRMSRNS, RDMSRLIST,
WRMSRLIST, register/default-memory LKGS, INVLPGB and TLBSYNC. LLVM and both C
routes share that inventory. WRMSRNS combines the lifted EDX:EAX halves into
the native i64 value; projecting a raw native call back to assembly evaluates
that value once before splitting it. MSRLIST retains both instruction-owned
table pointers and its actual full-width RCX completion, including dead-result
effects. INVLPGB retains the code-mode distinction and long-mode address-size
override. Native API calls with an incompatible mode, result or memory effect
are rejected by the C projection.

FS/GS selector accesses now use the explicit-address native APIs for LKGS,
LAR and LSL. The lifted address arithmetic wraps before the native segment-base
addition; no ordinary selector load or linear-pointer conversion replaces it.
Other system families retain their existing contracts. The production SDK
continues to use assembly IR, while the same generated C can select NeverC's
header-free builtins.

Qualification passes 84 native modules and 240 NeverC C-to-IR compilations
across both source routes, three formats and O0/O2, with explicit RSI/RDI
fixture inputs on Win64. The C matrix also passes using the old pinned SDK's
assembly IR. Both SDK profiles pass the system-state, implicit-MSR and system
extension regressions; native-only checks explicitly skip on the old SDK.
NeverC-compiled C passes the controlled MSR fault/completion/restart oracle,
including dead outputs and empty masks. The 115 LLVM-to-C value tests pass on
the native SDK. These checks do not establish successful privileged execution.

The descriptor-query mapping adds all twelve register/default-memory LAR/LSL
interfaces to LLVM and both C routes. LSL no longer performs separate value and
validity queries or an eager selector load. Its two new serialized IDs are
appended without renumbering older families, and share the existing descriptor
result/ZF contract with LAR. A failed 32-bit query in long mode preserves all
64 destination bits; only a successful query clears the upper half. The other
arithmetic flags remain unchanged. Both C routes use the same native mapping
for FS/GS selectors without requiring Clang-specific C address-space pointers.

Raw native LLVM descriptor calls also retain their supplied prior when
projected to C. The prior is evaluated once before either the builtin or
assembly operation, and both the value and ZF remain tied to that operation.
Malformed mode, output and memory-effect contracts fail explicitly.
The eleven raw descriptor-address APIs also retain their explicit address
width and segment controls when projected to C. Width and prefix must be
constant i32 values valid for the target mode. The assembly fallback uses a
fixed AX base for 32/64-bit addresses and DI for i386 16-bit addresses, keeps
the actual narrow-address prefix and defaults to DS. It avoids reserved
realignment/PIC bases; its selector access remains inside the native instruction.

Descriptor-query qualification passes 204 native modules and 528 NeverC
C-to-IR compilations across both C routes, three object formats and O0/O2.
The same C matrix passes with the old pinned SDK. Both SDK profiles execute
48 result/flag fixtures against original instructions with stock Clang and
NeverC, including null selectors, current-CS selectors and full prior values.
LAR's architecturally undefined result bits are excluded only from successful
comparisons. The native profile also passes all 116 LLVM-to-C value tests,
including raw native calls with explicit failed-query priors. The focused
lifter, effect, malformed-contract and coverage checks pass on both profiles.

The native SDK passes 252 FS/GS-inclusive modules. Both SDK profiles pass 672
NeverC C-to-IR compilations each. Raw address-call projection adds 462 functions
across both code modes and three object formats, 12 stock-Clang C-object
compilations and six NeverC C-to-IR compilations. Its Linux x64 oracle checks
96 real queries per compiler at O0/O2 with a nonzero GS base, narrow offsets
whose high bits differ, and null/current-CS selectors. All 117 LLVM-to-C value
tests pass. Invalid mode, dynamic controls, unsupported prefixes and malformed
effects fail explicitly. These checks do not qualify successful CPL0 LKGS.

Descriptor state now uses native APIs for LGDT/LIDT/SGDT/SIDT, INVLPG,
LLDT/LTR/LMSW, SLDT/STR/SMSW and VERR/VERW across LLVM and both C routes.
Register reads retain their real operand width, including native upper SMSW
bits; verification returns actual ZF and retains dead-result effects. Memory
selectors and descriptor images stay inside the instruction. FS/GS uses
explicit native offsets and controls, while default addresses retain pointer
transport. Both C routes select NeverC's header-free address/register builtins.
Old SDKs keep the shared exact assembly fallback.

Four appended IDs retain i386's `66 LGDT/LIDT/SGDT/SIDT` operand-size attribute.
It is independent of effective-address size; the previous path lost that
attribute. The full fork also exposes raw `.address32` APIs with 16/32-bit
addresses and explicit segment controls. Invalid shapes, code modes, dynamic
controls and weakened memory effects fail explicitly. This adds neither a
software descriptor-table model nor successful privileged execution on the
host. MPX integration and the other full-machine-state gaps remain open;
the production SDK pin and LLVM submodule have not changed.

The full fork also accepts all 17 explicit descriptor-state `.address32`
interfaces in protected code16 with its 32-bit stack/pointer ABI. Address
width, table operand width and CS.D remain independent. The
[November 3 native qualification](evidence/x86-native-code16-descriptor-state-2026-11-03.json)
records 397,824 complete represented state/RAM pairs in code16 and another
397,824 in code32 across O0/O2 and both local core types. It checks CPL0/CPL3,
UMIP, segment overrides, descriptor busy writes, original #NP/#GP/#PF/#AC
frames, successful compiler returns and corrupted-input/status rejection.
INVLPG encoding, operand transport and exceptions are covered; stale physical
TLB contents are not observed. Nine LLVM tests and all three compiler routes
pass. The subsequent NeverC integration adds 19 x86 tests and reruns both
affected 1,404-check routes; the stage-2 Android runtime test is unavailable
in this stage-1 build, with its failed diagnostic retained separately.
This adds neither a NeverC i386 frontend nor a general legacy dispatcher.

Qualification with the current `dev` decoder (`f5e47ac44c1c`) passes 438
source fixtures and 1,680 NeverC native-builtin compilations per SDK, using
both the pinned fallback SDK and the new fork. The new SDK additionally
compiles 1,260 explicit descriptor-address functions across x86/x64 and all
three formats; the existing 462 descriptor-query functions still pass.
Sixteen Linux x64 VERR/VERW fixtures compare actual register/memory success
and failure results with original bytes, LLVM output and both C routes at
O0/O2, including NeverC (128 rebuilt C executions per SDK). This caught and
fixed a HighC name collision with libc's unrelated, non-returning `verr()`.
Shared shape, instruction-boundary, return/no-return, decoder-corpus and
LLVM-to-C regressions total 275 tests per SDK with no failures; the pinned
SDK explicitly skips three unavailable native-API tests. The source matrix
separately skips NeverC's unsupported i386 targets and, on the pinned SDK,
three native-address API tests. Privileged descriptor/table completion is
qualified by the compiler fork's CPL0 QEMU fixtures, not physical hardware.

## Reproducible checks

Build these targets in a configured test build (see [testing.md](testing.md)):

```sh
python3 scripts/build.py build-x86 --target \
  NeverDX86InstructionCoverageTests NeverDX86SystemStateTests \
  NeverDX86SHA512Tests NeverDX86VectorEncodingModeTests NeverDX86FPEncodingTests \
  NeverDX86VirtualizationTests NeverDX86VirtualizationSourceTests \
  NeverDX86SystemSideeffectTests NeverDX86F16CStateTests \
  NeverDX86EncodingAccuracyTests NeverDLLVMCVectorTests --parallel 4
ctest --test-dir build-x86 --output-on-failure \
  -L '^(NeverDX86(InstructionCoverage|SystemState|SHA512|VectorEncodingMode|FPEncoding|Virtualization|VirtualizationSource|SystemSideeffect|F16CState|EncodingAccuracy)Tests|NeverDLLVMCVectorTests)$'
```

The real-encoding corpus test reads the pinned Capstone `suite/MC/X86` fixtures:
2,745 encodings spanning 468 instruction IDs. Before this change eight valid
VMASKMOVPS/PD store samples failed; after it all 2,745 strictly lift. The test
records sample and ID counts in its GTest XML properties. Its denominator is
the fixture corpus, not all 1,652 IDs or all x86 forms.

The original diagnostic scan of the decoder's C unit-test byte arrays found 298
fully consumed x86/x64 candidates. Five VEX/EVEX form failures were fixed in the
first batch; ten candidates then failed in the REX2 and 32-bit ES families.
The FP regressions address the REX2 forms; the segmented block contract below
now covers the i386 ES forms. These arrays also contain negative decoder
fixtures: this diagnostic count is not an architectural validity or
instruction-coverage denominator.

Source tests exercise the system instructions on ELF, COFF and Mach-O with and
without pipeline optimization. LLVM IR and both generated C routes compile
for freestanding Linux i386/x86-64 targets at `-O0` and `-O2`. COFF and
Mach-O checks cover source generation and anchors, not platform SDK compilation.
Native object checks use the repository-matched LLVM fork as well as compiling
the emitted LLVM IR with the configured Clang. Privileged instructions are not
executed on the host. SHA512 arithmetic, unprivileged failing LAR and a 32-bit
EVEX integer fixture have executable regressions in all three routes. The last
uses a freestanding i386 executable and requires Linux x86-64 with i386 execution
support; it does not require host AVX-512 instructions.

The original batch's local verification profile is Release, with the
repository-pinned LLVM 23.0.0-r6 and shared library enabled; GUI, worker and
CPU/driver emulation are disabled. The expanded `NeverDLiftTests` x86/x64/x87,
Med, Low-to-Med and LLVMC selection passes 1,825 tests. Seventeen tests are
skipped: four require native
Mach-O patch execution and thirteen require unavailable Windows EH corpus
fixtures. A further 417 EVEX/APX, undefined-effect, memory/boundary and AMX guard
tests pass. The 124 focused system, SHA512, vector-mode, source-route, F16C and
LLVM-to-C checks pass 123 tests and skip the Windows-only F16C GS-base native
oracle.

On this Linux host, Apport made the existing F16C assembly-authentication death
test take 143 seconds, exceeding CTest's 120-second limit. It also passes in
0.09 seconds with dumpability disabled in the test process. No product behavior
or global crash-reporting setting was changed to obtain that result.

After merging `dev` through `cb6678521` and updating the isolated Capstone
checkout to `b9048c86`, the same Release profile rebuilds successfully. The
broad selection passes 1,827 of 1,844 tests; the same 17 platform/corpus checks
are skipped. The focused selection above, now including encoding-accuracy
tests, passes 130 of 131 tests with the same Windows-only F16C skip. Neither
run has a failure. The 417-test EVEX/APX result above belongs to the original
batch and was not rerun for this integration. The 13 REX2 and nine 32-bit VEX
floating-point diagnostic failures were also reproduced with the new decoder.

The FP follow-up adds nine encoding-contract tests. Concrete execution checks
REX2 GPR banks, ignored vector bits, SIB/address-size/segment behavior, complete
vector state, flags and MXCSR. All four legacy ROUND opcodes additionally check
the raw map escape: generated Capstone detail omits that escape, so validating
only a presumed three-byte opcode representation incorrectly rejected them.
Wrong maps still fail before emission.

`X86FPEncodingSource.*` exercises both modes and ELF/COFF/Mach-O source routes,
then executes ELF output through HighC, LLVMC, compiled IR and the repository
LLVM fork with and without pipeline optimization. The C and external IR builds
use O0/O2. The 32-bit VEX fixture also executes original machine bytes on an
AVX-capable Linux host. The REX2 fixture does not require host APX, and no native
APX hardware oracle is claimed. External i386 builds use the same SSE2 baseline
as Codegen. The i386 65/96/128-bit carrier test separately checks wrapping,
signed comparison and arithmetic shifts against APInt at O0/O2 with
undefined-behavior traps.

Final per-test outcomes for the expanded FP/LLVM-C selection are 1,110 passed
and 20 Windows-only native checks skipped across 1,130 distinct checks. These
include the 22 scalar-state/min-max sibling checks and targeted reruns after
the ROUND map correction. Of the 57 affected checks rerun, two large ROUND
matrices exceeded CTest's 120-second limit under concurrent load; both completed
successfully in isolation in 64.70 and 54.76 seconds. There are no unresolved
semantic failures, and the test timeout and assertions were not weakened.

After integrating `5a3354cad`, the final broad selection again passes 1,827 of
1,844 tests with the same 17 platform/corpus skips. A further 289 type, LLVM-C
value, encoding, corpus and source-route integration checks pass 287 and skip
two optional kernel-type corpus checks. The Windows type generator's five
Python tests pass. All these builds use the Release profile above. Native APX,
privileged transitions, AMX completion and platform-specific skipped behavior
remain outside this qualification.

On the final `9d458aa7` decoder, the broad selection again passes 1,827 tests
and retains the same 17 skips, with no failures. All 99 selected FP contract,
encoding, corpus and source-route integration checks pass. This validates the
new decoder's table lookup and instruction-byte copy changes; the full numerical
FP matrices above were not repeated for that dependency-only merge.

After the system-memory follow-up and integration through `76dffec6e`, the
expanded broad selection passes 1,885 of 1,902 checks, with the same 17
platform/corpus skips and no failures. All 62 focused system, APX, encoding
corpus and source-route tests pass; a further 97 binary-comparison and SDK
discovery integration tests pass. The source checks cover 30 system-memory
encodings, both pipeline settings and both native word sizes. Generated ELF C
and IR compile at O0/O2, and the repository LLVM backend produces objects.
The six unsegmented CET word-size forms also compile as actual Windows-target
C using Clang's MSVC intrinsic headers. A freestanding memory declaration shim
replaces the unavailable target CRT header without altering generated bodies.
Fault probes compare signal and fault code with original machine bytes in
isolated Linux x64 subprocesses. Successful shadow-stack writes and real
device enqueue acceptance remain outside this host qualification.

After integrating the Windows type-import changes through `62ab9af81`, the
broad selection again passes 1,885 checks with the same 17 skips. The combined
x86, type and SDK selection passes 430 of 436 checks; six require unavailable
Windows kernel corpus inputs. All 97 binary-comparison and discovery checks
and six Windows type-generator Python tests pass. The signatures fixture uses
the repository-pinned revision without changing its gitlink.

The final integration through `404e39369` adds symbolic MBA changes. All 62
x86 focused checks pass again. The affected residue suites pass 36 checks and
skip six independent SMT proofs because this build does not enable Z3; all
seven symbolic-mask Python oracle tests pass. The broad results above belong
to `62ab9af81`; the final symbolic merge received these incremental checks.

The direct-store follow-up, built on `e3b53b598`, again passes 1,885 of 1,902
broad checks with the same 17 platform/corpus skips. Its 300 focused system,
instruction-boundary, APX, LLVM-to-C and source-route checks pass 299 and skip
one Windows x64 CPUID single-step observer. This matrix includes 24 additional
direct-store encodings, bringing the system-memory source matrix to 54 forms.
Both pipeline settings execute scalar and block direct stores through generated
HighC, LLVM-to-C, externally compiled LLVM IR and repository LLVM objects.
Original bytes independently pass the same byte-array and flag oracle. Scalar
cases cover unaligned and cache-line-crossing writes; block cases cover aliasing
and unaligned sources. The fence checks retain real machine opcodes after LLVM
optimization and compile both C routes. The new executable checks exposed and
fixed a missing x86 intrinsic header in LLVM-to-C; the freestanding i386 driver
also supplies its required standard `memcpy` implementation.

After integrating loader cancellation through `f34344003`, all 30 incremental
checks pass: 23 system-state, encoding-corpus and native-buffer checks, three
SDK cancellation/state-preservation checks, and four executable direct-store
and fence source checks. The added stack-alias fixture verifies that scalar
direct stores invalidate an earlier stack value before a subsequent load in
every generated route, both word sizes and both pipeline settings. The broad
and 300-check results above precede this loader-only integration; GUI and worker
builds remain disabled in this qualification profile.

The architectural references are Intel's
[Software Developer's Manual](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)
and the SHA512 entries in the
[March 2024 ISA extensions reference](https://cdrdv2-public.intel.com/819680/architecture-instruction-set-extensions-programming-reference.pdf).
The 32-bit VEX/EVEX mode rules are described in sections 2.3.5 and 2.7.2 of Intel's
[SDM updates](https://cdrdv2-public.intel.com/835748/252046-sdm-change-document.pdf).
REX2 map selection and the different GPR/vector extension rules are specified
in section 3.1.2.1 of Intel's
[APX architecture specification](https://cdrdv2-public.intel.com/861610/355828-007-intel-apx-spec.pdf).
The explicit MSR encoding audit initially used the
[September 2025 ISA extensions reference](https://cdrdv2-public.intel.com/865891/319433-059-architecture-instruction-set-extensions-programming-reference_2025-0930.pdf).
The decoder completion pins published Capstone revision
`aa609adf2a4a36e6a899ab878bf5d414512a9330`.
Native output is checked against Intel SDM revision 093
[Volume 2B](https://cdrdv2.intel.com/v1/dl/getContent/671241) and
[APX revision 9](https://cdrdv2.intel.com/v1/dl/getContent/784266).

## Explicit-operand MSR completion

`X86MsrAccess` now retains all 12 encoding families through LLVM, HighC and
LLVM-to-C. The decoder and lifter admit the missing VEX immediate RDMSR and
WRMSRNS forms without giving them an APX requirement. Existing serialized
EVEX kind values remain unchanged. Immediate selectors must be constants;
register selectors and data remain full-width scalar values, including
recovered function arguments.

The shared native contract binds RAX as data and RCX as a register selector,
uses exact bytes for each family, and retains side effects and compiler memory
ordering without changing arithmetic flags. This avoids an observed LLVM 23
assembler discrepancy: `urdmsr %rcx, %rax` encodes ModRM `c1`, whereas the
Intel-defined RAX destination and RCX selector require `c8`. The EVEX register
form has the same discrepancy. Tests inspect generated machine bytes rather
than accepting successful assembly as proof of operand identity.

Both C routes use GNU extended assembly, including COFF sources; this does
not qualify MSVC `cl` compilation.

The CPU owns feature/CPL checks, USER_MSR_CTL and bitmap accesses, interception,
MSR-specific checks, and faults. The software emulator still refuses execution
without that environment. The native probes use CPL3 and out-of-range USER_MSR
selectors; they establish fault equivalence, not successful privileged reads,
writes, bitmap accesses or virtual-machine interception. A second controlled
signal observer supplies a known full-width read result and checks write data
and register selectors before resuming. This qualifies generated register
transport and live/dead results without claiming successful MSR access.
Operand-free WRMSRNS and MSRLIST have a separate contract described below.

On the `fe6321642` integration base, the new four-test source matrix and all
28 APX existing-GPR checks pass. The decoder regression fails before the fix;
all 76 x86 Capstone unit executables pass after it. The source matrix covers
144 source/object combinations and 48 executable fixtures, each across both C
routes, LLVM IR at O0/O2 and the repository LLVM object. Its malformed-assembly
matrix contains 134 valid/rejected contract cases. Recovered register arguments
add 24 source fixtures, with ELF compilation through every route.

After merging `dev` through `b6313798a` (integration `702c3464b`), all 450
focused system/source, type, ABI and SDK checks finish with 447 passes and
three skips: the Windows x64 CPUID single-step observer and two kernel-PDB
fixtures. This includes all 29 source-route tests and all four new MSR tests.
The broader x86/IR/LLVM-to-C/SourceABI selection runs 1,963 checks: 1,941 pass,
21 skip, and one old declaration-text expectation fails after the upstream
stdcall placement correction. The test now recognizes the correct placement
and adds real i686 Windows compiler assertions for pointer, signed integer and
void-return function types. Its affected 63-check rerun passes 59 and skips
four native Darwin Swift execution cases; no unresolved failure remains.
The broad skips are four native Mach-O patch executions, thirteen Windows EH
corpus cases and those four Darwin Swift cases. The test correction changes
no product code. The binary-diff CLI integration and six Windows type-generator
Python checks also pass. GUI and worker targets remain disabled in this build.

## Implicit MSR completion and expanded inventory

The follow-up on `ec17f0dee` pins published Capstone revision
`3303df7460573087138be1e367bec0a78075bc51`. Operand-free WRMSRNS now decodes
and lifts on both x86 targets. It keeps the low 32 bits of ECX, EAX and EDX as
distinct inputs and emits the nonserializing instruction in LLVM and both C
routes. It does not substitute WRMSR or change GPRs or arithmetic flags.

RDMSRLIST and WRMSRLIST now have appended decoder IDs and long-mode native
contracts. RSI and RDI carry full-width linear table addresses, independent of
segment/address-size prefixes. RCX is a tied input/output and its actual
completion remains observable. No table is loaded or stored by the compiler
before the instruction. Hardware owns feature/privilege checks, alignment,
MSR-specific validation, permitted load-ahead, ordering, partial completion
and restart at the faulting instruction. The scalar emulator still refuses
without an MSR environment, including an empty mask. The reference is Intel
SDM 093 [Volume 2B](https://cdrdv2.intel.com/v1/dl/getContent/671241) and
[Volume 2D](https://cdrdv2-public.intel.com/929356/334569-093-sdm-vol-2d.pdf).

The live-mask execution test exposed a return-inference bug: an effectful
intrinsic's explicit result could be classified as undefined and its C function
made void. Return analysis now uses the validated system/VMX/MSR output shapes.
The existing explicit-MSR tests also check non-void HighIR and LLVM return
types; an incidental RAX value left by a C void function is no longer sufficient
to pass them. Invented outputs on void instructions receive no return evidence.

The new source matrix covers 36 source/object combinations and 16 executable
fixtures. Each executable fixture checks both C routes and emitted LLVM IR at
O0/O2, plus repository LLVM objects. Real CPL3 fault signal/code comparisons
are separate from controlled signal completions that inspect fixed registers,
supply a distinctive result and resume the same instruction with a partially
cleared mask. These establish transport and restart binding, not successful
CPL0 MSR operations, list ordering or hardware partial-progress qualification.
i386 WRMSRNS has compile-only native coverage. Both C routes use GNU assembly;
this does not qualify MSVC `cl`.

The final focused runs have 246 passes and one platform skip across 247 tests:
32 source-route tests, 22 return-contract tests and 193 system/APX/boundary/
LLVM-to-C/corpus checks. The skip is the Windows x64 CPUID single-step observer.
The broader 1,963-check x86/IR/LLVM-to-C/SourceABI selection passes 1,942 and
skips 21 for the same unavailable Mach-O, Windows EH corpus and Darwin Swift
execution environments described above. No test failure remains. All 76 x86
Capstone unit executables pass; both decoder regressions failed before their
fixes. Eleven new MC text cases also pass through the local Python binding.
Regenerated Python/Java/OCaml constants agree with compiled C enum values.
The MC lifting corpus now contains 2,756 encodings spanning 471 IDs; this is
still a subset of the 1,654-ID decoder inventory.

A comparison with Intel XED revision
[`0bcb6237`](https://github.com/intelxed/xed/tree/0bcb6237345c5066726dcc08b3d87928df3b5b26)
finds 1,995 instruction-class names, of which 422 have no literal Capstone ID.
That difference includes aliases and future extensions and is **not** an
unsupported-instruction count. Exact probes of its
[FRED](https://github.com/intelxed/xed/blob/0bcb6237345c5066726dcc08b3d87928df3b5b26/datafiles/fred/fred-isa.xed.txt)
and [UINTR](https://github.com/intelxed/xed/blob/0bcb6237345c5066726dcc08b3d87928df3b5b26/datafiles/uintr/uintr-isa.xed.txt)
encodings exposed four incorrect aliases: ERETS/ERETU became CLAC and CLUI/STUI
became RDPKRU/WRPKRU. At that snapshot all four forms were rejected while the bare legacy forms
remained supported. The bounded-system follow-up below implements CLUI/STUI,
TESTUI/SENDUIPI, LKGS, HRESET and INVLPGB/TLBSYNC. The later V8 continuation
adds successful UIRET frame ownership; the V9 follow-up owns successful
FRED returns, including ERETU compatibility targets, and keeps the remaining
execution boundaries explicit.


## Bounded user interrupts, descriptor loading and TLB control

The follow-up on `96335cd4d` pins published Capstone revision
`21e5d8c06c32dc9c7e5d2d15d6c1e05903fbafb4` and extends the same shared system
inventory and native assembly plans with eight mnemonics. Decoder IDs and intrinsic IDs are appended;
Python, Java and OCaml constants follow the public decoder header. Real native
instructions retain their feature and privilege checks. The scalar emulator
refuses these environment-dependent effects instead of manufacturing results.

CLUI and STUI modify UIF without changing EFLAGS. TESTUI returns the actual CF
and clears PF/AF/ZF/SF/OF; DF is unchanged. SENDUIPI retains its full 64-bit UITT
index, including high bits that can cause a bounds fault, and all implicit
supervisor UITT/UPID accesses remain inside the instruction. These four forms
are restricted to long mode. The separate V8 continuation adds successful
UIRET and shared explicit UIF state, including the ordinary RF clearing of
CLUI/STUI/TESTUI. It does not widen these earlier ambient native contracts.

LKGS takes a 16-bit selector in a register or memory. It updates the GS selector
and IA32_KERNEL_GS_BASE while leaving the active GS base unchanged. Explicit
selector reads, descriptor accesses and privilege/feature faults remain native;
there is no compiler-issued selector preload. FS/GS source addressing and the
long-mode address-size override retain their existing effective-address rules.
The reference is Intel's [FRED specification, section 8](https://cdrdv2-public.intel.com/780121/346446-flexible-return-and-event-delivery.pdf).

HRESET reads EAX on both targets. Intel specifies that imm8 is ignored, so native
output uses an immediate zero while preserving EAX and native validation, even
for EAX zero. INVLPGB reads effective-address-width rAX and 32-bit EDX/ECX;
addr32 in long mode remains an actual address-size override. Its rAX descriptor
contains control bits as well as an address and must not be resolved as a memory
pointer. TLBSYNC remains the actual synchronization instruction. Reference:
AMD APM Volume 3, revision 3.36, INVLPGB/TLBSYNC (a [copy of AMD's manual](https://www.scs.stanford.edu/~zyedidia/docs/x86/amd-manual-v3.pdf));
[Intel SDM Volume 2](https://cdrdv2-public.intel.com/789581/325383-sdm-vol-2abcd.pdf)
defines HRESET and the user-interrupt instructions.

Auditing FRED/UIRET also exposed the older RETF/IRET lifter's ordinary function
return substitution. That qualification stage refused these forms and counted
them separately from supported encodings. The later integrated `af8d5e86a5`
change permits terminal analysis intrinsics with explicit frame-cell operands.
They remain distinct from ABI returns; their named no-return calls do not close
native frame restoration, privilege/segment transitions or execution support.


Validation covers 254 focused checks: 253 pass and the Windows x64 CPUID
single-step observer remains skipped on this host. This includes 35 source
checks, 22 return-contract checks, 15 system-state checks and the existing
APX/boundary/LLVM-to-C/direct-store regressions. The two TESTUI return checks
initially exposed a fixture mismatch: a 32-bit AND was asserted to return a
64-bit value. The corrected fixture uses explicit 64-bit AND/XOR instructions;
both actual return types and runtime values now pass. Thirty-two execution
fixtures compare original bytes with HighC, LLVM-to-C and LLVM IR at O0/O2,
plus repository LLVM objects. Six TESTUI ELF/COFF/Mach-O objects retain the
instruction bytes and real CF-derived return. These checks do not qualify
successful privileged execution or remote TLB/user-interrupt transactions.

The broader 1,963-check selection passes 1,942 and skips 21 for unavailable
platform/corpus execution environments. Three additional registration-SEH
near-control checks pass, including rejection of far/interrupt return bytes.
All 77 Capstone x86 unit executables
and 16 new MC text cases pass against the local updated library. The initial
new decoder regression failed before implementation. The MC corpus now records
2,770 lifted encodings across 478 instruction IDs and two explicitly rejected
far-return encodings; it remains a subset of the 1,662-ID decoder inventory.


## SGX supervisor and VMM completion

The qualified fork now lowers this shared contract through native
`llvm.x86.encls{,32}` and `llvm.x86.enclv{,32}`. The full-register intrinsic
status byte is projected into NeverD's CF/ZF transport without changing the
lifter's leaf-specific preservation rules. HighC and LLVM-to-C use NeverC's
matching builtins on x64; old SDKs and other C compilers retain the validated
assembly path. Native declarations with altered types, code mode, memory
effects or completion behavior are rejected. Function feature requirements
are merged with AMX so mixed functions retain both sets of instructions.

Both SDK profiles pass 192 generated-C native IR compilations and 192 object
compilations for this integration, including mixed SGX/AMX functions, both C
routes, dead results, three object formats and O0/O2. Controlled sigreturn
completions compare generated NeverC code against original bytes for full-width
registers, native CF/ZF and leaf-preserved flags; separate runs retain the
Clang assembly fallback and linked LLVM object checks. These are compiler
transport and CPL3-fault checks, not successful privileged enclave execution.

`X86Sgx.h` owns ENCLS/ENCLV's four natural-width GPR inputs, primary rAX
result and two auxiliary outputs (rBX and a two-byte CF/ZF snapshot).
`X86SgxLeaves.h` defines which implicit registers each leaf consumes. Unused
inputs are conditionally zeroed before the native boundary, and only EDBGRD
publishes rBX completion. EUPDATESVN therefore remains a zero-argument
operation without invented register reads or traps. Call-graph summaries and
MedIR both prune constant selections, retaining the selected value's address
provenance. All
three emitters share `X86SgxAsm.h`. The instruction keeps implicit DS accesses,
privilege checks, enclave state and memory fault ordering; no compiler preload
or ordinary memory store substitutes for an SGX access. Segment, address-size
and long-mode REX overrides are ignored. LOCK, 66H and REP forms fail strict
lifting. Runtime rAX retains its full input, while leaf selection uses EAX.

ENCLS leaves ECREATE, EADD, EEXTEND, EPA and EAUG preserve the incoming
arithmetic flags. Other documented supervisor/VMM leaves return native CF/ZF
and clear PF/AF/SF/OF; DF remains unchanged. This includes current EUPDATESVN
and the historical conflict/virtualization leaves. Native rBX completion
retains EDBGRD's data, without fabricating outputs for rCX or rDX. The assembly
saves rAX before SETC/SETZ write AL/AH, using neither stack scratch nor LAHF.
The primary result participates in the shared return contract, and unused
results cannot remove the ordered instruction. The scalar emulator refuses
SGX without an architectural environment.

The references are Intel's [SDM 093 Volume 3D](https://cdrdv2.intel.com/v1/dl/getContent/671269)
and the [earlier Volume 3D containing ENCLV](https://cdrdv2-public.intel.com/774498/332831-sdm-vol-3d.pdf).
These normal-completion contracts do not implement ENCLU transitions or an
AEX/VM-exit handler. Native execution still needs the CPU and OS SGX state.

C output uses GNU inline assembly; Windows compilation is qualified with
Clang. The focused tests cover ignored/invalid prefixes and both word sizes, all
six arithmetic flags plus DF, dynamic leaf selection, full-width GPR inputs,
rBX output and dead-result effects. The source tests compile HighC, LLVMC and
LLVM at O0/O2 and generate native objects for x86/x64 ELF, COFF and Mach-O.
Linux x64 tests compare the real fault signal/code with original bytes, then
use controlled sigreturn to validate register/flag transport across the three
routes and native objects. That second oracle does not certify successful
CPL0 SGX execution, EPC updates, concurrency or exception priority.


SGX batch qualification on 2026-10-22: 264 focused tests (263 passed, one
existing platform skip) and 3,633 broader x86, call/ABI, constant propagation
and relocation tests (3,590 passed, 43 skips), with no failures. The focused
set includes 39 source-route tests and three registration-SEH control tests.
The pinned decoder corpus remains 2,770 lifted encodings across 478 IDs plus
two refused far returns; it has no ENCLS/ENCLV cases, so the dedicated SGX
fixtures provide that coverage without inflating the corpus count. No decoder
submodule revision changes in this batch.


## i386 segmented block transactions

`ENQCMD`, `ENQCMDS` and `MOVDIR64B` now retain protected/compatibility-mode
segment semantics through `X86SegmentedBlockMemory`. Its constant selector
identifies the instruction, source segment and 16/32-bit address size; the two
32-bit values are segment offsets, never linear image pointers. Source
DS/ES/SS/CS/FS/GS selection is explicit, including default SS for BP/EBP/ESP
addressing. Destination ES cannot be overridden. The native instruction owns
segment descriptors, limits, access rights, source reads, alignment, feature
and privilege checks and the ordered transaction. No compiler preload or
ordinary store substitutes for it. Enqueue returns native ZF and clears the
other arithmetic flags; MOVDIR64B preserves flags.

The shared system shape and assembly plan drive LowIR validation, MedIR,
LLVM, HighC and LLVMC. Native assembly uses the original address width and
fixed SI/DI operands; source segment prefixes are independent of register
allocation. Both native arguments remain integers, so an offset matching an
image VA cannot acquire an unrelated symbol identity. The scalar emulator
refuses these operations before effects because it has no descriptor context.
This is native CPU execution support, not a new software segmentation model.

`X86SegmentedBlock.*` tests decode/detail agreement, segment selection, address
wrapping, output shapes and missing-environment refusal.
`X86SegmentedBlockSource.*` compiles all six source segments and both address
sizes for i386 ELF, COFF and Mach-O through both C routes and LLVM at O0/O2.
Linux i386 executables compare the original bytes and generated objects with
nonflat ES/FS descriptors, ES source/destination overlap, read-only ES, segment
limits and unaligned destinations. MOVDIR64B success has a separate byte and
flag oracle. Enqueue checks cover native faults, not successful CPL0 execution
or device acceptance. Windows C compilation uses Clang GNU inline assembly.
The references are Intel's [SDM Volume 2A](https://cdrdv2.intel.com/v1/dl/getContent/671199)
and [SDM Volume 2B](https://cdrdv2.intel.com/v1/dl/getContent/671241).

## Architectural AMX bank and native output

`X86AmxState.h` owns the version-2 descriptor for 28 operation kinds. The
append-only `X86AMXState` intrinsic carries a base address, a constant descriptor,
and a stride or row selector where required. The descriptor distinguishes tile
register indices, four load hints, address-size wrapping, APX-promoted memory,
register/immediate row selection, extended row GPRs, explicit SS prefixes and
stack-default address provenance. The last two are independent: in long mode,
an SS prefix on a data-default base does not make it a stack reference, and a
DS override does not remove the stack default of RSP/RBP. R12/R13 remain
data-default bases. FS/GS use the existing address-space authority. All
validation layers consume this shape; malformed versions, modes, widths and
effects fail explicitly.

Configuration loads/stores retain stack provenance through the native address
control's `0x100` bit when the compiler advertises that contract. Older SDKs
use owned assembly with RBP plus an offset computed in a scratch register;
the compiler's RBP is never replaced and no extra memory access is introduced.
Data-default memory uses AX as the address carrier and tile memory uses CX for
the stride, preventing allocation to a compiler frame base. This also applies
to generated HighC and LLVM-to-C source. Stack-default addr64 tile-row memory
uses a compiler-owned leaf with BP as the complete base and CX as the complete
stride. Its normal host frame saves BP and supplies RSP-based DWARF/SEH, so it
does not borrow the caller's frame pointer or probe the tile operand. The native
compiler helper also preserves MPX bounds on return. FS/GS and addr32 tile
memory retain their existing direct instruction contracts.

`__NEVERC_X86_AMX_STACK_MEMORY__ == 1` and `LLVM_X86_AMX_STACK_MEMORY == 1`
advertise this addition without changing intrinsic IDs. Older SDKs can emit
the isolated LLVM assembly leaf; its reader checks the exact body and frame
ownership even after IPO removes constant formal arguments. Both C routes
select the native builtin, with an explicit compile error on compilers lacking
the capability. No inline assembly in an ordinary C expression may borrow BP.
The native call and saved-register host frame are additional compiler transport.

The follow-up passes 3,552 source objects and 42,624 controlled completions,
including both C routes and realigned dynamic frames. An additional 120
complete exported LLVM/C modules retain constant operands, function prototypes
and ABI state. This uncovered and repaired NeverC's stale target features when
an earlier use created a function before its attributed definition. The
standalone compiler
matrix checks all five operations, eight tiles, five stack controls and both
encodings in ELF/COFF/MachO at O0/O2. Instrumented UD2 slots additionally check
real signal unwinding and resumption. These tests do not qualify physical AMX
faults or tile restart; the local CPU does not provide AMX. The evidence record
is [x86-amx-stack-memory-2026-10-30.json](evidence/x86-amx-stack-memory-2026-10-30.json).

Version-1 nonmemory operations, addr32 memory and FS/GS memory remain readable,
including their exact historical owned-assembly forms. Version-1 unsegmented
addr64 memory is rejected as ambiguous: it conflated explicit SS with a stack
default and lost that default under DS overrides. A reader cannot safely
reconstruct the missing provenance from the old descriptor.

The earlier SDK qualification passed six address-contract tests, including 420 decode
and admission combinations and 300 strict/permissive early refusals. Their
128 exported HighC/LLVM-to-C wrappers and case manifests are byte-identical.
Clang fallback, NeverC fallback, NeverC native and NeverC IR through the full
LLVM fork pass 3,072 ELF/COFF/Mach-O objects and 36,864 controlled completions
at O0/O2. The independent opcode/address oracle checks VEX/EVEX selection,
stack-default bases, exact address/stride transport, realigned dynamic frames,
canaries and saved registers. These completions do not execute AMX or qualify
physical noncanonical faults, tile arithmetic or restart.

The operation owns the complete architectural TILECFG/TILEDATA bank. Native
LLVM and both C routes emit the real instruction with volatile ordering,
compiler memory effects and all eight TMM clobbers. Hardware retains the bank,
including partial completion and `start_row` when a tile transfer faults. There
is no tile-valued function ABI, synthetic configuration load, speculative row
preload, or implicit software runtime helper. Only the 64-byte result of a row
instruction enters ordinary SSA; an explicit ZMM result and private row storage
transport those bytes. LLVM allocates this storage once in the entry block.

`TILERELEASE` is now a native side effect instead of a series of zero copies.
`TILELOADD`, `TILELOADDT1`, `TILELOADDRS` and `TILELOADDRST1` retain their separate
instructions. APX memory uses EVEX even for low GPRs; extended row selectors
retain an extended GPR. Native memory retains the source segment, address width,
byte stride and instruction-owned feature, permission and fault checks.
Successful execution still requires the relevant CPU features and OS state
permission. Generated source selects NeverC's native builtins where available;
other compilers use GNU-compatible assembly, including Clang for Windows.
This does not add an MSVC C spelling for AMX.

The concrete evaluator owns the same physical bank in its register state and
reuses the existing tile/configuration arithmetic and memory evaluators. It
preserves partial tile data and `start_row` on failed memory accesses, clears
progress only on completion, and refuses missing configuration/tile state.
This is the ordinary-memory projection, not emulation of CPU enablement, XFD,
TSX or hardware cache protocols. Legacy value-form AMX intrinsics remain valid
for their existing concrete use but cannot bypass their LLVM transport guard.

The historical `TMMULTF32PS` opcode remains supported for decoded older input.
Intel withdrew AMX-TF32 in ISE revision 062, and
[LLVM removed its mnemonic in July 2026](https://lists.llvm.org/pipermail/llvm-commits/Week-of-Mon-20260706/1969009.html).
Native output therefore preserves the exact five opcode bytes and tile indices,
including the processor's actual unsupported-feature fault, rather than using
another matrix instruction. Its concrete arithmetic follows the historical
[ISE revision 059](https://cdrdv2-public.intel.com/865891/319433-059-architecture-instruction-set-extensions-programming-reference_2025-0930.pdf).
It is not counted as a currently advertised CPU extension.

The six row operations follow
[ISE revision 062](https://cdrdv2.intel.com/v1/dl/getContent/671368): both immediate
and register selectors use only bits 3:0. A row beyond the configured extent
produces 64 zero bytes and clears `start_row`; ignored selector high bits do not
raise a synthetic fault. The earlier row-chunk interpretation is removed from
the shared concrete evaluator. Out-of-range rows do not require known tile
contents, while rows that are actually read still do. Invalid configuration
and column shapes continue to fail before output publication.

Qualification uses 75 independently assembled/reference encodings, all three
native object formats and both pipeline optimization settings. HighC,
LLVM-to-C and LLVM IR compile at O0/O2, and the repository backend emits native
objects. Fixed-bank operations are checked against exact object bytes. Isolated
Linux subprocesses compare native completion or signal/code with original bytes
for every fixture. The complete configuration/load/store/release sequence and
its signal-context restart oracle compile and link on the baseline host.
The AMX hardware test checks normal row data, saved first-row bytes and
`start_row=1` at a second-row protection fault, then resumes the same instruction.
It is explicitly skipped when AMX-TILE is unavailable; this host cannot qualify
native successful tile computation or fault restart. Concrete tests cover
integer/floating arithmetic, row conversion, shape checks and partial progress.


## Explicit REP completion

The full LLVM fork adds `llvm.x86.rep.{movs,stos,lods,cmps,scas,ins,outs}.state`
and corresponding `.state32` interfaces. NeverC exposes seven x64
`__builtin_ia32_rep_<family>_state` builtins and seven i386 `_state32`
builtins, advertised by `__NEVERC_X86_REP_STATE__=1` and
`__NEVERC_X86_REP_STATE32__=1` respectively. A macro selects an API; it does
not enable a CPU feature. Long-mode comparison completion requires `sahf`;
i386 comparison completion does not.
The older MOVS/STOS and port-string APIs retain their existing contracts.

The separate [paged REP memory-string binding](x86-paged-execution.md#restartable-rep-memory-strings)
now executes MOVS/STOS/LODS/CMPS/SCAS elementwise through owned RAM. It retains
completed register/memory progress across later faults or backing stops,
preserves unfinished comparison flags, and composes guest page repair/IRET
with scheduler event delivery. Its explicit processor profile and element
budgets do not change the ordinary native intrinsic ABI or promote missing
undefined-effect receipts to proof-complete lifting. Port-string side effects
and legacy segmented execution remain outside this software binding.

The new interfaces take the complete natural-width registers, explicit DF,
comparison input flags where applicable, and constant element/address/segment
controls. MOVS returns SI/DI/CX, STOS returns DI/CX, LODS returns SI/CX/AX,
CMPS returns SI/DI/CX/flags, SCAS returns DI/CX/flags, and INS/OUTS return their
index and CX. Comparison status packs LAHF's five arithmetic flags in AH and
OF in bit zero, with mask `0xd501`. Source overrides retain all six segment
prefixes; string destinations retain architectural ES ownership. LLVM MC may
omit the redundant DS prefix. The DF window ends with CLD on normal return.

NeverD appends seven intrinsic identities and shares their descriptor and
operand/output validation across LowIR, MedIR, LLVM, HighC and LLVM-to-C.
Its LowIR status word stores comparison flags in the low 16 bits and DF in bit
16. The versioned descriptor owns element width, address width, source segment
and REPE/REPNE selection. Register inputs are never narrowed in advance.
In particular, zero-count address-size behavior differs between instruction
families; deriving pointer and count updates in the lifter loses that state.
The native instruction also owns memory accesses, partial progress, comparison
fault flags and restart. Unsegmented 64-bit MOVS/STOS remain available to bounded
analysis through checked sequential expansion with actual completion outputs.

Qualified fork interfaces replace owned assembly automatically. Older SDKs use
one shared fallback template; C selects NeverC builtins when the capability
macro is available. LLVM-to-C validates complete signatures, effects, immediate
controls and exact owned assembly before admitting either form. REP feature
requirements merge with AMX and SGX in one function attribute.

The LLVM/NeverC foundation was qualified at `ab93f1c4de34` and `854866585`.
Each of three x64 routes (LLVM, NeverC and NeverC-to-LLVM) passed 45,152
memory/flags comparisons, 112 real page-fault restarts and 192 controlled port
completions. The 32-bit LLVM emulation matrix passed 8,928 memory cases and
2,304 controlled port cases, including 16-bit addressing. Controlled port
completion changes the saved context after CPL3 faults; it performs no physical
port I/O. Emulation does not qualify hardware fault restart.

`NeverDX86RepStateTests` checks decoded controls, natural-width inputs,
auxiliary outputs, malformed interfaces, pipeline source/object routes and
combined feature requirements. The shared suite lives in
`unittests/lift/x86/X86RepStateTests.cpp`. Its optional `NEVERD_REP_EXPORT_DIR` exports
both C routes, LLVM IR and production codegen objects for all 296 long-mode
and 234 i386 forms, plus complete pipeline C fixtures. The pinned SDK uses the
owned assembly path; the fork SDK uses native intrinsics. Each x64 C or IR
route passes 45,152 memory/flags comparisons, 112 real fault restarts and 192
controlled port completions at O0/O2. The C matrix includes Clang, GCC and
NeverC. Each i386 C or IR route passes 8,928 memory and 2,304 controlled port
cases in emulation. Production objects pass the same matrix once per SDK
(22,576/56/96 on x64 and 4,464/1,152 on i386). Wider direction conditions also
check that normalization occurs before conversion to a builtin's byte input.
Every owned LLVM assembly unit declares both EFLAGS and DF clobbers in MIR.

Run
`scripts/verify_x86_rep_state.py --exports DIR --oracle
NEVERC/tests/verify-rep-state.py --route high --compiler COMPILER`
(and `--route llvm`, `--route ir --llc LLC`, or `--route object`) for the x64
raw-byte and sequential oracles. Add `--neverc` for native builtin compilation.
The source target is x64, including its valid addr32 forms. Wider direction
conditions normalize before conversion to the builtin's byte argument.
`--route pipeline` compiles complete functions for ELF, COFF and Mach-O at
O0/O2 without requiring a target CRT. Use `--keep DIR --report FILE` to retain
source, objects and hashes. The script requires Capstone and LIEF.

## Bounded ENCLU/GETSEC arithmetic-flag transport

The LLVM fork now supplies `llvm.x86.enclu.bounded.state` and
`llvm.x86.getsec.bounded.state`, together with their `state32` counterparts.
They transport four natural-width registers and all six arithmetic flags on
entry and completion. The full rAX selector is constant: its low EAX admits
ENCLU leaves 0, 1, 5..11 or GETSEC leaves 0, 6..8. Code mode, SGX and long-mode
LAHF/SAHF requirements are checked. Existing bounded APIs retain their contracts.

NeverC exposes the matching x64 `__builtin_ia32_enclu_bounded_state` and
`__builtin_ia32_getsec_bounded_state` builtins, advertised by
`__NEVERC_X86_BOUNDED_LEAF_STATE__ == 1`. The shared arithmetic-flag word uses
LAHF bits 8/10/12/14/15 and OF bit zero. One machine operation owns flag
restoration, the native instruction and flag capture, including register
clobbers and unknown memory effects. Neither compiler route uses inline asm.
See the [LLVM contract](https://github.com/NeverSight/llvm-project/blob/0aa03c56ffe3/llvm/docs/X86BoundedLeafState.rst)
and [NeverC builtins](https://github.com/NeverSight/NeverC/blob/874283e94/development.md#bounded-leaf-state-with-incoming-arithmetic-flags).

The independent matrix passes 133,744 controlled encoding/completion checks
through full LLVM and 66,872 through each NeverC route, including NeverC IR
compiled by LLVM. Every route compares 9,984 real CPL3 boundaries against
independent instruction bytes and POPFQ/PUSHFQ flag transport. All physical
observations on this host were faults; successful enclave/SMX operation is
unqualified. The compiler merge also retains identical machine code in all
936 regenerated NeverC/bridge objects, with all 74 privileged-intrinsic tests
passing. `--keep` records per-leaf physical outcomes in
`native-observations.json`.

The NeverD integration below supplies the incoming CFG leaf proof and
leaf-specific register dependencies. These normal-completion APIs do not
transport AEX, VM exits or nonlocal machine continuations. The final LLVM
release, production pin and LLVM submodule update remain pending.


## LLVM assembly arithmetic-flag effects

A native VERR counterexample exposed an independent lowering gap: LLVM's x86
assembly constraint parser ignores `~{cc}`, so a comparison used before and
after VERR could reuse VERR's ZF. Four equal-input cases returned -1 instead
of 0. Replacing that constraint with `~{flags}` restores the original comparison
and all four cases return 0. This is distinct from GNU C assembly's valid
`"cc"` clobber and does not change AArch64's constraint vocabulary.

The corrected shared contracts cover SGX supervisor/VMM completion, VMX status,
system/descriptor checks, legacy REP paths, segment-limit and random-number
results. LLVM-to-C recognizes the corrected exact contracts and rejects old
windows with the ignored condition-code spelling. Native LLVM intrinsics keep
their separate machine-instruction effects.

`NeverDX86AsmFlagsTests` independently executes VERR/VERW/LAR/LSL register and
memory probes across i386/x64 production objects, O0/O2 LLVM IR and emitted C,
plus NeverC x64 source. Production objects use the normal Codegen profile;
their independent driver runs at both levels. Each SDK profile runs 7,168 comparisons. Both
profiles also compile 99 i386 and 95 x64 owned flag-writing forms across three
object formats. An external machine-IR audit checks 420 instruction boundaries
across both profiles, including the native execution probes; each declares
EFLAGS. Privileged forms are compilation/effect coverage, not hardware-success
qualification. These checks do not close the remaining state/continuation gaps
or authorize an intermediate LLVM release.

## NeverD bounded SGX/SMX state integration

NeverD now admits ENCLU leaves 0, 1 and 5..11, and GETSEC leaves 0 and 6..8,
when the final CFG proves the complete natural-width AX value. The shared
contract owns input dependencies, register writes, arithmetic flags and
mode/shape validation. ENCLU's preserved registers and flags keep their
original SSA values. GETSEC PARAMETERS retains the old BX/CX values needed
by its conditional writes. EVERIFYREPORT2 captures actual native flags with
the previous flags as input because SDM 093's pseudocode and Flags Affected
paragraph disagree. A dead flag result does not create an otherwise unused
entry flag dependency; this rule belongs to MedIR liveness.

The decoder retains explicit pending state, including all potentially changed
registers. A bounded byte-fact analysis meets every predecessor, resets
instruction-local temporaries and refuses address-derived selectors. Calls,
independent entries and exception entries supply unknown incoming state.
Partial register writes retain their unaffected bytes. Rebuilding the CFG
starts from the pending decoder records, so another discovered edge can revoke
a proof. Only the final graph publishes unresolved leaves as unsupported;
no-return screening also refuses to guess their control effects. Budget
exhaustion leaves the operation pending. Knowing EAX alone is insufficient in
x64 when the upper AX bytes remain unknown: the published native API requires
the whole AX operand to be constant.

LLVM output selects the real `llvm.x86.{enclu,getsec}.bounded.state{,32}`
interface when available. An older SDK uses a strictly identified, indivisible
assembly window with explicit EFLAGS and memory effects. HighC and LLVM-to-C
share one renderer and validate complete types, selectors, effects and
auxiliary results. NeverC's capability macro selects its native builtin;
other C compilers use the owned assembly. SGX and SAHF requirements compose
with the existing AMX/SGX/REP function attributes.

Qualification covers both SDK configurations: 156 complete pipeline fixtures
per configuration, plus 182 exported IR modules per configuration including
complete-state wrappers. All 182 modules from the new SDK use native calls.
The independent NeverC oracle and `scripts/verify_x86_bounded_leaf.py` pass
678,912 controlled register/flag/ABI checks and 89,856 real Linux CPL3 boundary
comparisons. These include i386, SysV x64 and Win64, reserved flag inputs,
Clang/GCC/NeverC source output, LLVM IR and production objects. NeverC's source
routes are additionally checked to contain the native intrinsic and no inline
assembly. Another 1,872 C compilations cover complete ELF/COFF/Mach-O pipeline
fixtures at O0/O2. The SDKs produce identical complete-state C wrappers; the
60 differing pipeline C files are recompiled in the new SDK matrix.

Every physical observation on this host was a fault. Controlled completions
qualify transport, not successful enclave or SMX semantics. These ordinary
completion values are not a complete guest exception context and do not
implement AEX, VM exits, enclave entry/exit/resume, measured-environment
transitions or other machine continuations. Release and production pinning
remain deferred until the remaining instruction work is complete.

## Unsigned immediate port transport

The LLVM-to-C scalar-system recognizer now renders a validated 8-bit port
immediate from its unsigned LLVM constant. Previously, the signed spelling
of byte 0x80 could widen directly to the 16-bit value 0xff80. DX operands
retain all 16 bits. The correction applies to both native-builtin and MSVC
selection and the shared assembly fallback expression.

`NeverDX86PortSourceTests` covers all 256 immediate ports and eight DX boundary
values across the six byte/word/dword IN/OUT forms. Two SDK configurations
each pass 20 compiled observer programs at O0/O2 with Clang, GCC and NeverC,
for 63,360 controlled operand comparisons. The four exported observer sources
are identical between SDKs. Restoring the signed-widening expression makes
all four observers fail. These are C operand-transport checks; they do not
execute privileged port I/O.

## Native APX atomic output

EVEX AADD/AAND/AOR/AXOR and all sixteen CMPccXADD conditions now retain their
native 32/64-bit transactions through MedIR, LLVM, HighC and LLVM-to-C.
The fork adds ten `llvm.x86.<operation><width>.address` interfaces; NeverC
provides matching `__builtin_ia32_<operation><width>_address` builtins and
`__NEVERC_X86_APX_ATOMIC__=1`. These are native IR operations. The existing
SDK uses validated owned assembly, and ordinary Clang/GCC C output uses the
same native instructions through the compiler fallback.

The interfaces preserve explicit address width, all seven segment-prefix
choices, EVEX encoding, unknown memory/synchronization effects, dead results
and repeated transactions. CMPccXADD retains false-condition write-back and
EFLAGS definitions; RAO-INT preserves flags. Normalized NeverD addresses have
already wrapped before native FS/GS base addition. The C renderer therefore
does not require Clang address-space pointers for these instruction-owned
accesses. The assembly fallback uses AX for address32/64 and DI for i386
address16, sharing its LLVM/GNU constraint choice with descriptor/query output.
Exact older BX-owned IR remains readable. The
RAO mnemonics infer width from their register for GNU assembler compatibility.

LLVM, NeverC and NeverC-IR-to-full-LLVM each pass 120,960 controlled completions
across 10,080 compiled functions, O0/O2 and ELF/COFF/Mach-O. Each profile also
passes twelve ATT/Intel assembly round trips. Function identities, instruction
bytes and offsets within each function are compared; alignment padding and
independent function order do not define instruction semantics. The LLVM
neighbor matrix passes 22 tests, and NeverC's 76 focused frontend tests pass.

The initial pinned and native SDK matrices register 740 tests: 734 pass and six
skip unavailable SDK/platform interfaces. Each SDK passes 159,840 controlled
wrapper completions across 37 programs. Both additionally qualify 504
production pipeline objects, checking offsets, operands, return flags and
nonvolatile registers against the original CMP/atomic/LAHF/SETO sequence.
The 1,008 recovered pipeline C files are identical between SDKs; their 4,032
Clang/NeverC compilations at O0/O2 supply 28,224 controlled completions, reused
only after byte-for-byte source comparison. Production pipeline objects add
3,528 completions per SDK. A separate Codegen regression prevents recoverable
LLVM errors from publishing parseable but incomplete objects.

The subsequent `dev` integration at `101544392` registers 752 tests across
the two SDKs: 746 pass and six skip unavailable SDK/platform interfaces. The
feature-composition regression now covers all sixteen combinations of SGX,
AMX, REP and APX atomics with SHA present, using native interfaces or the shared
owned-assembly templates according to SDK availability. Both SDKs again pass
37 wrapper programs and 504 production pipeline objects. All 1,008 pipeline
C sources match between SDKs; 396 changed since the initial qualification
and were recompiled 1,584 times, while the other 612 reuse the prior evidence
only after comparing source and case metadata.

The following system-contract integration exposes an older-SDK XEND source
failure: its owned LLVM assembly can select a native C builtin, so the shared
feature collector must retain `rtm` for that representation too. The corrected
collector combines RTM with SHA in one attribute. Both native and owned-assembly
regressions compile at O0/O2 without caller feature flags. The complete matrix
and affected rechecks cover 1,024 unique test/profile pairs: 986 pass and 38
skip unavailable SDK, compiler-mode, platform or hardware prerequisites.
The APX IR, C and object exports are byte-identical after this correction.

LLVM `698a418beac3` and NeverC `6efa5e2a6` additionally correct the older
pointer-taking atomic APIs: an integer width of 32/64 bits must not become a
32/64-byte pointer-alignment promise. Machine memory descriptors retain byte
alignment and volatile read/write effects. LLVM checks 48 combinations at
O0/O2 and with APX register allocation enabled; NeverC's x86 backend test
checks the same 48 signatures, alongside 76 passing frontend tests. This
does not change the production SDK pin or qualify physical atomicity.

The remaining row above is deliberately narrower than full RAO/CMPccXADD
support. Legacy RAO and VEX CMPccXADD are covered below. RSP/RBP bases with
64-bit addressing now retain an explicit stack-reference control through
LowIR/MedIR/HighIR. It maps to the fork's `0x100` native memory bit; ignored
CS/DS/ES/SS prefixes cannot replace that independent provenance. Address32,
R12/R13 and FS/GS retain ordinary data-reference forms. The optional final
byte is checked at every IR boundary; invalid widths, values, address
provenance, stack-marker use in i386 mode and FS/GS combinations fail before
memory or results
are committed. The semantic contract lives in `X86/X86AtomicMemory.h`.

The native stack carrier leaves RBP unchanged and uses RBP plus a calculated
index. Older SDK and ordinary C compiler output use the same instruction
through owned assembly, with RDX/flags clobbers covering the address setup.
Native C dispatch additionally requires
`__NEVERC_X86_NATIVE_MEMORY_STACK_REFERENCE__ >= 1`. See
[Intel's canonical-address rule, section 3.3.7.1](https://www.intel.com/content/dam/support/us/en/documents/processors/pentium4/sb/25366521.pdf)
and [APX revision 9 exception tables](https://kib.kiev.ua/x86docs/Intel/APX/355828-009.pdf).
The concrete executor still restricts atomic accesses to aligned ordinary
memory. Controlled completions do not prove physical atomicity, coherence or
hardware fault behavior. LLVM release and production pinning remain deferred
while the remaining instruction contracts are unfinished.

## Legacy RAO and VEX CMPccXADD

Legacy AADD/AAND/AOR/AXOR and all sixteen VEX CMPccXADD conditions retain
separate LowIR identities from their APX forms. Capstone validates raw
prefixes, code mode, addressing, operand widths/access and implicit flags.
The lifter independently checks those details against the instruction bytes
before admitting a transaction. Both encoding families share the operand
shape and arithmetic contract; decoding, LLVM and the C renderers preserve
which encoding was requested.

The LLVM fork adds ten `llvm.x86.<operation><width>.legacy.address` interfaces
for x86-64 and four `llvm.x86.<rao-operation>32.legacy.address32` interfaces
for i386. The former support 32/64-bit operands and addresses; the latter
support 32-bit operands with 16/32-bit effective addressing. Address controls
wrap offsets before native segment-base addition. Native data operands use
register classes excluding APX-only registers. NeverC exposes the ten x86-64
`__builtin_ia32_<operation><width>_legacy_address` builtins and
`__NEVERC_X86_LEGACY_ATOMIC__=1`; its C frontend remains x86-64-only.

The pinned SDK uses validated owned assembly with encoding controls and
legacy register constraints. The native SDK calls the new LLVM intrinsics.
The C renderer shares these controls across HighC and LLVM-to-C. i386 C
output uses Clang's assembly fallback. The concrete executor now also
rejects unknown address, source or comparator bytes before an atomic access;
an uninitialized input cannot become an accidental transaction with zero.

Direct native APIs expose all segment controls. Normalized lifter addresses
retain DS/FS/GS and i386 CS/ES/SS, including implicit SS for stack bases, through
the final-byte contract described below. x86-64 default-stack
RSP/RBP accesses with 64-bit addressing use the explicit stack-reference
contract described above; FS/GS and address32 retain their data-reference form.
Concrete i386 CS/ES/SS accesses still require descriptor state. Hardware atomicity,
write-back memory-type behavior and fault ordering remain unqualified.

The standalone LLVM, NeverC and NeverC-IR-to-LLVM matrices each pass 10,080
functions, 120,960 controlled completions and twelve ATT/Intel assembly round
trips. Capstone's 80 focused x86 tests, NeverC's 85 x86 tests and six atomic
generator tests pass. LLVM's four new legacy tests and nineteen neighboring
codegen/assembler tests pass, including APX-only inputs copied into encodable
registers and invalid i386 mode/address controls.

For each pinned/native SDK, NeverD exports 360 x86-64 wrappers and 504 decoded
pipeline cases, including original flags, addressing and returned values.
The wrapper qualification passes 37 compiled programs and 159,840 controlled
completions per SDK. The pipeline matrix covers 504 production objects and
4,032 HighC/LLVMC compilations with Clang and NeverC at O0/O2. Native pipeline
C and case metadata match the qualified pinned exports byte-for-byte; only
that exact source work is reused, with all native production objects checked.

i386 adds 112 wrappers per format, 21 compiled programs and 35,280 controlled
completions per SDK. Its 144 decoded pipeline cases pass all 720 production/C
objects, including 576 Clang compilations per SDK. The test loader validates
ELF/COFF code relocations and Mach-O local section-difference pairs rather
than executing unresolved object bytes. These results qualify operand
transport, effects, flags and ABI preservation, not physical atomicity.

### Atomic stack-reference qualification

The stack-reference follow-up covers 2,240 APX and 672 legacy/VEX raw
admission combinations. Each SDK passes 639 of 642 registered focused/shared
tests; three Windows EH cases retain their missing-corpus skips. Both SDKs
retain the 480-wrapper and 588-pipeline matrices for each encoding family.
Per SDK and family, 37 ordinary wrapper programs pass 213,120 controlled
completions, and 40 realigned/dynamic-frame programs pass 230,400. The latter
check local canaries, exact return-SP and all ABI-saved GPRs, including
NeverC-native IR recompiled by the full LLVM fork. GCC O2 may fold identical
RAO wrappers into direct-jump aliases; the independent oracle validates their
entry targets and still executes every wrapper independently.

All 588 production pipeline objects pass 4,116 completions per SDK/family.
The 1,176 C sources and 588 case records per family match across SDKs;
their 4,704 Clang/NeverC compilations and 32,928 completions are reused only
after that exact comparison. i386 requalification passes 741 objects and
36,000 controlled completions per SDK. The expanded standalone toolchain
matrix covers 82,080 functions, 984,960 controlled completions and 72 ATT/Intel
assembly round trips across the two families and all three compiler routes.
The [qualification record](evidence/x86-atomic-stack-reference-2026-10-26.json)
binds these results to the source revisions and local artifact hashes.
These results establish no physical atomicity, cache-coherence or hardware
fault certificate. The production LLVM SDK and submodule pin remain unchanged.

## Native compact-memory qualification

The twelve compress-store/expand-load families retain their original opcode
kind and 128/256/512-bit width. `X86CompressExpand.h` owns the stable LowIR
control: element bytes, the floating-point kind bit, load zeroing and the
independent `0x20` stack-reference bit. LowIR and MedIR adapters live in their
own `X86/` directories; native LLVM transport
and C projection likewise stay in the owning component's `X86/` directory.
Both decoders, Low-to-Med conversion, verification, execution and emitters
consume that contract. Invalid controls, insufficient mask widths, mismatched
results and non-x86 inputs fail explicitly.

The LLVM fork supplies six fixed-signature native interfaces with raw i32
vector carriers. NeverC exposes 36 corresponding builtins and the
`__NEVERC_X86_COMPRESS_EXPAND__` capability. Expand-load pointers are const;
stores take writable pointers. Native calls retain conservative memory effects
and lower to volatile, byte-aligned machine memory operands of unknown size.
Zero masks and dead load results retain the instruction. The pinned older SDK
uses a checked owned-assembly interface; C output selects NeverC's native
builtins when available and supports Clang's ATT/Intel assembly alternatives
otherwise. C target attributes use the frontend spelling `avx512f`, without
passing LLVM's backend-only `evex512` spelling to ordinary Clang.

FS/GS arguments carry segment-relative offsets, not pre-added linear
addresses. LLVM's address-space pointer is converted through its integer
offset before entering the native interface; the instruction owns segment
base addition. A constrained data-register carrier retains default DS addressing.
The pinned-SDK and ordinary C assembly alternatives use AX, avoiding compiler-owned
realignment and PIC bases; exact older BX-owned IR remains readable for data
references. A long-mode stack reference uses native control `0x100` when the
SDK/compiler advertises that capability. Its owned assembly fallback computes
the address relative to unchanged RBP in RDX, retains RBP as the SIB base and
declares RDX/flags/memory clobbers. FS/GS, addr32 and R12/R13 data defaults remain
separate. The i386 CS/ES/SS completion below extends this transport. The full
LLVM and NeverD matrices include i386; NeverC's builtin frontend remains x86-64 only.

Concrete execution refuses unknown active masks, addresses and source/prior
values. A zero mask suppresses address and segment-base resolution; all-active
or zeroing loads need no old destination. Native reconstruction of functions
containing these operations preserves entry-value evidence through emission
and rejects remaining unknown values instead of inventing a zero mask.
Analysis output retains the existing unknown-value markers. This does not
introduce an implicit entry-register ABI or a runtime unknown-value helper.

`NeverDX86EVEXCompressExpandMemoryTests` covers masked contiguous access,
zero suppression, merge/zero lanes, upper-lane clearing, malformed controls,
unknown inputs, both decoder routes and both x86 modes. Its existing
partial-store fault model is a software projection; hardware partial-fault
completion has not been independently qualified.
`NeverDX86CompressExpandSourceTests` checks shared contracts, altered native
and assembly effects, unknown-entry rejection, 216 x64 wrapper/pipeline variants
and 324 i386 wrappers with explicit address/mask/vector input setup and observable
load results. Their `KMOVW` setup also checks that a narrowing machine `COPY`
survives Med-to-High expression substitution. The shared conversion retains
that byte slice; an executable regression covers i386, x86-64 and AArch64.
A naked instruction with unrecovered entry RAX/K2 is not an executable C fixture.

Run the source test with `NEVERD_COMPACT_EXPORT_DIR` set, then use
`scripts/verify_x86_compact_memory.py --exports DIR --keep AUDIT_DIR
--llc LLVM/bin/llc --neverc NEVERC/bin/neverc --pipeline`. The script audits
EVEX bytes independently of the lifter and checks width, kind, masks,
zeroing, prefixes, data/stack SIB provenance and instruction counts. It covers
ELF/COFF/Mach-O at O0/O2, both C routes and both assembly dialects. Its C
recorders execute the emitted operand/return transport and compare compacted
bytes, inactive lanes, high ignored mask bits and repeated zero-mask effects
without requiring AVX-512 hardware. Additional full-pipeline recorders run both
C routes through Clang and NeverC at O0/O2, including dirty mask bits above
`KMOVW`'s 16-bit input and each expand result's final memory store.
Those recorders do not certify physical
AVX-512 execution, exception ordering, concurrency or device memory.
The architectural reference is Intel's
[December 2024 instruction-set manual, Volume 2](https://cdrdv2-public.intel.com/843829/325383-sdm-vol-2abcd-dec-24.pdf).

## Native four-source qualification

`X86FourSourceMemory` appends one stable intrinsic identity without renumbering
older IDs. Its operands are a segment-relative address, accumulator, packed
four-source value, lane mask and constant kind/zeroing/stack-reference control.
Scalar SS forms pack only the low dword of each XMM source; packed forms retain
all four ZMM values.
The lifter snapshots those reads before any aliasing destination write.
LowIR, MedIR, concrete execution and both source routes share shape and operand
observation rules in `ir/intrinsics/X86/X86FourSource.h`. Unknown active operands
remain unsupported; a zero mask does not observe the address or source group.
Scalar upper 96 bits always come from the old destination.

LLVM `588b19e45293` introduces six native interfaces. Every source is an LLVM
operand, with XMM4..7 or ZMM4..7 materialized as a complete aligned physical
group. The three unencoded members remain explicit machine-register uses.
Native instructions own the four sequential rounding/saturation steps, MXCSR,
full m128 access and hardware faults. The older SDK uses an exact checked
assembly contract with the same complete register group. NeverC exposes six
corresponding builtins in `336a54b88` and `__NEVERC_X86_FOUR_SOURCE__`; C output selects them
when available and otherwise uses the owned ATT/Intel assembly form.

The native pointer carrier uses constrained data registers; the pinned-SDK and
ordinary C assembly alternatives use AX. Stack references use the independent
native control or the RBP-plus-RDX fallback described above. The i386 segment
completion below retains CS/ES/SS and implicit SS offsets. LLVM and NeverD cover i386 and x64;
NeverC's frontend remains x64-only. Compiler `avx512f` enables the carriers,
but execution additionally requires AVX512_4FMAPS or AVX512_4VNNIW and the
appropriate enabled extended state. Ordinary AVX512F hardware is insufficient.

The earlier data-address follow-up passed 13 source/ownership tests on each SDK,
including realigned dynamic frames for both modes and all three formats. Each
SDK's compact/four-source exports pass 1,962 object audits covering 19,602
functions and 37,422 native instructions, plus 32 executable C transport
recorders. The compiler register/stack interpreter also passes full LLVM and
NeverC probes at O0/O2. These checks retain the hardware-execution limits above.

The long-mode stack-reference follow-up passes 9,828 raw admission cases and
54 realigned-frame object checks per SDK. Each SDK's expanded compact/four-source
matrix passes 2,556 object audits, covering 23,958 functions and 45,540 native
encodings, plus 32 executable C operand/return recorders. Across the pinned
and native SDKs this is 5,112 objects, 91,080 native encodings and 64 recorders.
The shared pipeline/source/private-cleanup suites pass 670 cases per SDK with
three Windows EH corpus prerequisites unavailable. AMX source qualification
passes its 156-case matrix per SDK with the explicit native-API/hardware skips;
all 129 AMX address exports remain byte-identical to the previously qualified
3,072-object corpus.

The four-source register interpreter additionally checks ten LLVM, NeverC and
NeverC-to-LLVM bridge objects at O0/O2, including both NeverC wide-vector ABIs.
Four pointer bit patterns, including noncanonical and wrapping addresses,
exercise 240 functions and 720 controlled native completions. This checks
address, all four source registers, masks, returned values and preserved GPRs;
it does not execute the native arithmetic or qualify physical faults.

The numerical executors retain independent four-iteration FP and integer tests,
including source/destination aliasing, mask suppression, saturation and memory
completion. `NeverDX86FourSourceSourceTests` checks malformed effects and source
groups, unknown operands, 48 x64 wrapper/pipeline variants and 72 i386 wrappers.
Set `NEVERD_FOUR_SOURCE_EXPORT_DIR` and run
`scripts/verify_x86_four_source.py --exports DIR --keep AUDIT_DIR
--llc LLVM/bin/llc --neverc NEVERC/bin/neverc` for O0/O2 ELF/COFF/Mach-O objects,
both C routes, assembly dialects and executable independent operand recorders.
The recorder compares each distinct source, accumulator, mask, segment and
returned value without executing these uncommon instructions.

`scripts/verify_x86_four_source_registers.py` additionally interprets the moves,
spills, mask setup and returns of x64 ELF compiler probes. It checks all four
native register inputs and uses independent result tokens to check return
transport and preserved registers. NeverC probes can select the ordinary C
stack ABI for wide vectors with `--stack-wide-args`; LLVM probes use vector
register arguments. Unrecognized instructions fail. These bounded transport
checks do not simulate native arithmetic or qualify Xeon Phi hardware faults.

The pinned and native SDKs each pass 414 object checks covering 6,804 native
encodings and sixteen executable C operand recorders, eight under Clang UBSan.
Together, these qualify 828 objects, 13,608 instruction encodings and 32
recorders. NeverC passes all 83 focused x86 tests; both its default stack ABI
and AVX512F vector-register ABI pass separate O0/O2 transport probes. The
integrated NeverD matrix registers 931 cases per SDK with zero failures:
the pinned SDK skips three unavailable native descriptor/virtualization APIs,
and both SDKs skip the Windows-only CPUID observer.

The shared scalar C carrier limit is 256 bytes, sufficient for all four ZMM
sources; the ordinary C vector limit remains 64 bytes. LLVM-to-C uses exact
byte transfers throughout that scalar range. Executable O0/O2 UBSan tests cover
513-, 1024-, 2047- and 2048-bit constants and copies, unaligned storage,
little/big-endian layouts, surrounding guard bytes and rejection above the
shared limit. Four-source and compact-memory exports remain byte-identical
after this memory-path correction, retaining their prior object evidence.

## Flag-preserving BMI2 qualification

`X86LiftBMI2` authenticates the seven value instructions through shared VEX/APX
and address validators. The owner rejects mismatched raw/detail fields,
reserved vector/NF bits, unsupported widths and malformed immediates before
publishing any effect. In i386, W/B and the high bit of a used vvvv select no
extra register bank; unused RORX vvvv remains reserved. Legacy Capstone's RORX
immediate has no access annotation, while APX marks it read. Both contracts
require the exact unsigned imm8 value.

The two SDK configurations qualify 75,600 value/flag cases, 1,573,888 exhaustive
and randomized cases, 36,736 register forms, 52 ignored-field cases, 1,890 memory
tails, 2,520 malformed cases and 72 reserved-field cases. Fourteen unmapped
memory cases preserve both destinations and all flags. MULX uses independent
128-bit products; bit deposit/extract and shifts use independent bit loops.
The audit creates no arbitrary flag producer. Symbolic regressions additionally
check earlier arbitrary AF through MULX and the rotate/shift families; this
alone does not qualify symbolic execution of every scalar intrinsic.

The LLVM, HighC and LLVMC source matrix has 480 O0/O2 profiles and 2,545,536
value/flag comparisons per SDK, with pipeline optimization enabled and disabled.
MULX and shifts execute baseline generated code; PDEP/PEXT keep their existing
native BMI2 intrinsics. All profiles executed on this BMI2 host. A separate
original-VEX oracle passed 595,328 comparisons across all seven instructions,
both widths and four initial status-flag patterns, including OF=1. APX physical
execution, native address faults and a complete opaque machine-state contract
remain outside this qualification.

NeverC's `_rorx_u32/u64`, `_sarx_i32/i64`, `_shlx_u32/u64` and `_shrx_u32/u64`
previously existed only as Windows declarations. Their builtins and portable
BMI2 header interfaces now lower to LLVM funnel shifts or masked integer shifts.
RORX requires a constant 0..255 immediate; all interfaces require BMI2. No
inline assembly or unresolved public-intrinsic call supplies these semantics.
LLVM's existing instruction selection can generate these operations; it does
not require a new target intrinsic or an SDK release for this group.
The 14 corresponding NeverC APIs passed 2,072,384 independent value
comparisons in NeverC and standalone fork-LLVM O0/O2 objects. ELF/COFF/Mach-O
profiles verify native SelectionDAG output with no inline assembly or external
intrinsic calls. Default `llc` O0 FastISel may use equivalent ordinary shifts;
those objects were also executed. NeverC qualification uses x86-64 targets
with both operand widths; its existing i686 frontend remains unsupported.

## Native ADX carry values

The [LLVM fork](https://github.com/NeverSight/llvm-project/commit/5b7938a7dea34d00a705a44c6dad43321e11f3e9)
now provides `llvm.x86.adcx.32/.64` and `llvm.x86.adox.32/.64`, with the fixed
signature `{i8, iN} (i8 carry, iN a, iN b)`. Each nonzero input carry byte
supplies one; the result contains unsigned carry and the low sum. Native
lowering seeds CF or OF, executes the selected instruction and captures its
carry as explicit SSA values. It requires ADX and uses neither inline assembly
nor external helpers. The 32-bit operand forms support i386 and x86-64; the
64-bit forms require x86-64. Simultaneous hardware chains without reseeding
remain a code-generation optimization, not an ambient EFLAGS API.

[NeverC](https://github.com/NeverSight/NeverC/commit/23013843f1f8e524aa5d8f51b6f0076e2723bd4d)
exposes `_adcx_u32/u64`, `_adox_u32/u64` and their `__builtin_ia32_*` forms.
The headers accept `(carry, a, b, sum_pointer)` and return the carry byte.
`_addcarryx_u32/u64` uses the native ADCX API; `_addcarry_u32/u64` retains its
baseline implementation without an ADX requirement. These native APIs are
separate from NeverD's baseline arithmetic projections described above.

The fork's native APIs passed 740,352 x86-64 and 65,536 i386 runtime comparisons
at O0/O2, including every input carry byte and independent CF/OF chains.
NeverC and standalone fork-LLVM objects passed another 1,187,840 comparisons;
six ELF/COFF/Mach-O profiles check native instruction selection and no assembly
or unresolved helper calls. NeverC qualification uses its supported x86-64
target. Source availability does not update the released LLVM SDK: that release
and NeverD's production pin remain pending the context/continuation gaps above.

## Native FEMMS and MMX text-IR compatibility

The [LLVM fork](https://github.com/NeverSight/llvm-project/commit/f963558944a686f2c6d2dfb8311011fb6749c530)
now implements `llvm.x86.mmx.femms` with the original opcode and all sixteen
MMX/x87 implicit register definitions. Conservative effects retain repeated
calls and surrounding memory operations. The same update accepts legacy
`3dnow`/`3dnowa` annotations and upgrades textual `x86_mmx` to `<1 x i64>`,
matching the existing bitcode upgrade. The new tests and MMX neighbors pass
26 lit cases, including i386/x64 and O0/O2 lowering.

[NeverC](https://github.com/NeverSight/NeverC/commit/211be3b22fec81588952a25d6de95362258ad96f)
already exposed `__builtin_ia32_femms`; new frontend and descriptor tests
verify its native identity, repeated effects and complete clobber bank.
Its independent `tests/verify-mmx-state.py` checks twelve ELF/COFF/Mach-O
objects at O0/O2, both directly and through the full LLVM fork. Across 432
controlled completions, it checks live MMX values against adversarial FEMMS
payloads, realigned/dynamic frames, memory ordering and callee-saved registers.
These are compiler-transport checks, not physical FEMMS or exception tests.

Both backends now treat EMMS/FEMMS as machine scheduling boundaries. The
physical clobber list alone did not constrain virtual MMX values before
register allocation: O2 moved arithmetic or integer extraction after the
final reset, recreating nonempty x87 tags. All six O2 objects failed the
strengthened empty-tag postcondition before the fix; all twelve now pass.
Both final reset instructions also have frontend and LLVM codegen regressions.
In a separate host experiment, substituting EMMS only for the unavailable
FEMMS boundaries changed the final EMMS cleanup's abridged tag from 255 to 0.
That diagnostic establishes the cleanup counterexample, not FEMMS execution.

NeverD's admission tests cover FNOP, EMMS and FEMMS through three decoder
routes, strict/permissive lifting and x86/x64 with segment/address prefixes.
Missing state ownership now fails without changing the supplied LowIR output.
The x87 capability inventory agrees with that boundary. The owned x64 FEMMS
completion and subsequent owned x64 3DNow state contract are documented below;
unowned contexts remain unsupported.

The extended x87 call tests also exposed a C projection error: preserving an
LLVM signature incorrectly demanded a no-value callee's unknown return
register. LLVMC now keeps the settled return contract independently of its
printed signature. Effects still execute; only an explicitly unused ABI
carrier is zero initialized. Demanded unknown machine state still fails.
Discarded return chains use the shared dead-value eligibility gate, retaining
atomic updates, volatile reads, calls and control-flow effects.

After integration with `85211ac969`, the six affected NeverD test targets pass
277 cases with the full LLVM SDK. The pinned r6 SDK passes 274 and explicitly
skips three newer native virtualization/descriptor cases. The
[qualification record](evidence/x86-mmx-state-2026-10-26.json) retains source
commits, report hashes, counterexamples and both SDKs' generated artifacts.
The production LLVM release pin and submodule remain unchanged.


## Owned FEMMS completion

The shared x87 selector contract now admits `0F 0E`. Its concrete transition
clears TOP, all tags and all payload provenance, preserving the other control
and status bits and saved environment. Logical FXSAVE slots rotate to retain
physical register identity. Waiting exceptions and unknown incoming state
refuse before mutation. MMX writes establish only the written physical slot;
all eight must be known before exporting a complete raw snapshot. Native
LLVM, HighC and LLVMC keep FEMMS within the existing context step. Restore and
step constraints now name MM0–MM7 as well as ST0–ST7: LLVM does not model them
as overlapping physical registers.

The counts in the following historical records predate the
[TOP-reset correction](#portable-owned-fnop-and-mmx-resets); they did not
establish that transition.

`NeverDX87MMXStateTests` checks all eight TOP values, three tag patterns,
both strictness modes and both reset instructions, plus refusal, feature
preflight and ten compiled output objects. The focused legacy, capability,
x87 conversion/fault and reset suites cover 108 distinct tests per SDK.
After integrating `fc0dc696c9`, these suites plus the affected constant-branch
suite pass 134/134 on each SDK (268 total). The published code at
`d516633d27` additionally incorporates the later shared ABI and FP-stack-home
updates: all six focused suites pass 340/340 per SDK (680 total), with no
skips. Its twenty newly generated FEMMS objects also pass the QEMU checks
below. These results identify that fixed code commit independently of later
concurrent changes on `dev`.
The native-evaluator feature test verifies clean refusal on this host, whose
CPUID does not advertise 3DNow; it supplies no physical FEMMS result.

The joint compiler oracle
[`verify-3dnow-values.py`](https://github.com/NeverSight/NeverC/blob/dev/tests/verify-3dnow-values.py)
also executes the twenty saved NeverD objects in QEMU TCG. Each object's
MOVQ/FEMMS/FLD1/FSTP path must store binary64 one, keep input/canaries and leave
empty tags, across all four rounding controls. This is processor-model
execution, not physical hardware or complete exception-continuation coverage.
See [the phase evidence](evidence/x86-femms-owned-2026-10-26.json).

The production SDK pin and LLVM gitlink remain unchanged. The subsequent
owned 3DNow completion is recorded below; the other remaining rows still
require separate work.

## Native 3DNow value interfaces

The [LLVM fork](https://github.com/NeverSight/llvm-project/commit/cf2bde2743795897aef1f1f3712a9fd40a19252d)
now restores all 24 `llvm.x86.3dnow.*` / `llvm.x86.3dnowa.*` packed value
intrinsics, register and foldable-memory instruction patterns, and MMX type
legalization. Without the final legalization mapping, the new `<1 x i64>`
carriers crashed instruction selection; the recorded regression reproduces
that failure and passes after the fix. The 48-function codegen regression
covers i386/x64, O0/O2, default O2 IR optimization, and x64 ELF/COFF/Mach-O.
It and the adjacent MMX/FEMMS tests pass 27 lit cases.

[NeverC](https://github.com/NeverSight/NeverC/commit/880d1e96ff48f41c5069c6d8f9839eaa8f37d64a)
already had 25 builtin spellings for these 24 operations, including the two
PSWAPD vector types. It now also installs `<mm3dnow.h>` and exposes the standard
25 `_m_*` value interfaces plus `_m_femms()` through `<x86intrin.h>`. The header
retains the LLVM 18.1.8 source license and import revision. New frontend tests
verify direct builtins and both header entry points through IR and both
assembly dialects in three object formats: 54 positive compilations and 12
missing-target-feature diagnostics. Its shared QEMU oracle checks
50 register/memory wrappers against independently encoded original
instructions, with eight input pairs and four x87 rounding controls. Eight
O0/O2 routes pass 25,600 value/state/canary comparisons: direct NeverC,
full LLVM i386 and x64, NeverC text IR to LLVM, and NeverC bitcode to LLVM.
The three NeverC routes additionally repeat the checks through the standard
header interfaces, giving eight routes in total.
The observed states include control, status and empty final tags; the oracle
does not depend on substituting scalar floating-point arithmetic.

These interfaces preserve processor-specific reciprocal/refinement behavior
within the same QEMU model. They do not qualify physical 3DNow hardware,
every input/CPU result, or native exception continuations. Their packed value
ABI does not replace NeverD's required owned MMX/x87 instruction-state
contract. The subsequent owned x64 completion is recorded below. See the
[phase evidence](evidence/x86-femms-owned-2026-10-26.json) for exact source
versions, test reports and artifact digests. No production release or SDK pin
changes in this phase.

## Owned x64 3DNow instruction state

All 24 operations now use the owned x64 x87 context. The shared
`X86ThreeDNow.def` inventory owns suffix bytes, source dependencies and the
five enhanced-feature requirements. Lifting authenticates original bytes,
Capstone detail, every MMX register, effective addresses and prefix order
before publishing effects. Ignored operand-size/repeat prefixes do not invent
an operand width; address-size and FS/GS retain their memory meaning.
Long-mode RSP/RBP references carry a separate stack-reference bit. Native
output preserves RBP and addresses the operand through RBP plus an adjusted
index, retaining the instruction's stack-reference classification.

LLVM, HighC and LLVMC execute the original instruction between context
restore and save. There is no scalar floating substitute or ordinary load
before the instruction. The operation preserves the x87 saved instruction
pointer, data pointer and opcode. Concrete evaluation requires explicit
native reference mode, known actual source payloads and the host CPUID bits;
strict/portable modes and pending exceptions refuse without mutation. After
FEMMS, a successful operation establishes only its destination payload,
never the other seven payloads merely because the tags become valid.

The pinned r6 and current native SDK each pass all 116 tests in the new suite
and four adjacent suites at `00dad5a56d`. After integrating the exact remote
`0c7bbba9fa`, code commit `d0559ca48e` passes 85 focused checks per SDK,
including the affected stack, nonlocal-control and x87 call/root paths; its
1,920 newly generated objects repeat the QEMU results below. The new suite includes 110,592 register/prefix/route
checks, 32,256 memory-address checks, malformed-detail and selector rejection,
native feature preflight and FEMMS provenance. Each SDK exports 960 objects:
24 operations, four source forms, default/NoOpt pipelines and LLVM/HighC/LLVMC
projections, with C outputs compiled at O0/O2. HighC helpers name the original
packed instruction and operands.

The reproducible system-QEMU oracle compares those objects against independent
original bytes. Per SDK it passes 368,640 full retained-state comparisons
across TOP, tag patterns, rounding control and selected raw inputs, plus 4,080
fault comparisons including absent-feature #UD and invalid memory. It observes
CW, SW, abridged tags, FOP, FIP, FDP, all eight raw binary80 slots and memory
canaries. These are QEMU 10.2.2 processor-model results, not physical hardware
or a complete machine exception-continuation contract.

Two model limitations remain explicit: original 3DNow instructions do not
raise pending #MF in this QEMU version, although the independent FWAIT control
does; noncanonical RBP references raise #GP instead of #SS. Per SDK, the
1,440 pending-#MF and 240 stack-#SS differential cases are **unqualified**, not
part of the passed fault count. The oracle fails by default on these cases;
explicit model-gap options retain separate unqualified counts. See the
[qualification record](evidence/x86-3dnow-owned-2026-10-27.json) for source
versions, reports, object inventories and counterexamples. Typed/unowned and
i386 3DNow remain explicit refusals. The LLVM release, SDK pin and submodule
revisions are unchanged.


## Signed XBEGIN fallback completion

XBEGIN now admits rel16 as well as rel32 on i386 and x64. The shared
`decode/X86/X86TransactionEncoding.h` reads the signed displacement and
retains the full code-width target, including REX.W override and prefix-order
rules. The [Intel XBEGIN specification](https://cdrdv2-public.intel.com/874247/334569-090-sdm-vol-2d.pdf)
does not truncate a rel16 fallback to 16 bits. Decoder normalization corrects
two authenticated Capstone representations: negative rel16 under i386 addr32,
and rel32 under i386 addr16. Contradictory bytes/detail still fail before
publishing any LowIR effects.

At `ed6a2adc27`, both the pinned r6 and current native SDK pass 38 tests each.
Each run covers 1,572,864 exhaustive rel16 decoder/lifter checks, 1,656
prefix/sign/wrap checks, 96 malformed-detail refusals and 16 controlled status
completions. Full CFG tests retain a backward rel16 abort target reachable
only from XBEGIN. Each SDK produces 120 native/C objects across i386/x64,
ELF/COFF/Mach-O, default/NoOpt and both C routes at O0/O2. NeverC additionally
compiles 48 x64 objects per SDK using its real intrinsic headers. Every object
contains one XBEGIN and one XEND. Integrated commit `f43d711955` repeats
all 38 tests and 168 objects per SDK against the concurrent dev Capstone
update `991f4d6214`; its existing immediate-sign bug remains normalized. See the
[qualification record](evidence/x86-xbegin-rel16-2026-10-27.json).

These checks establish signed fallback admission and the existing two-exit
completion contract. They do not execute physical RTM or qualify checkpoint,
nesting, fallback-address faults or complete rollback. LLVM already supplies
`llvm.x86.xbegin` and NeverC `_xbegin`; this change requires no new compiler
intrinsic, LLVM release or SDK pin.


## i386 compact segments and packed C storage

All twelve compact-memory families now retain i386 CS/ES/SS prefixes and
implicit SS for SP/BP addresses. A checked two-byte control carries the segment
through LowIR, MedIR and HighIR; LLVM and both C routes reuse the existing
native compiler interfaces. Address arithmetic wraps at its original width,
and segment offsets never become relocated process pointers. The existing
one-byte contracts and long-mode stack-reference behavior remain valid.
Concrete execution refuses active accesses without a descriptor environment;
a zero mask still suppresses address/segment observations as specified by
[Intel's E4 exception conditions](https://cdrdv2-public.intel.com/836199/361050-intel-avx10.2-spec.pdf).
Physical descriptor faults and AVX-512 execution remain unqualified.

The new full-source fixtures exposed a C storage bug: `__auto_type input = 0`
allocated only four bytes before a 16-byte packed copy. ASan reproduced the
out-of-bounds read. Compact and four-source HighC projection now declare the
complete packed integer width, including the four-source packed bundle;
LLVM-to-C retains its already typed vector inputs. The regression executes
126 constant-input cases per optimization level, covering all compact kinds
and widths and all six four-source kinds.

At `69ce43af7f`, both pinned r6 and current native SDKs pass 57 tests each,
including 13,608 decoder/lifter checks and 270 i386 native/C objects per SDK.
Each SDK also passes 252 packed-input comparisons under ASan/UBSan, 432
full-source recorder runs (half sanitized Clang, half NeverC), and another
252 packed-input comparisons with NeverC. The external native-interface
checks pass 90 compact and 522 four-source objects per SDK, plus 8 compact and
16 four-source source-recording runs.

Integrated commit `946d55f48f` repeats all 57 tests, 270 i386 objects and 432
full-source runs per SDK after the concurrent MedIR propagation and Capstone
updates. All 804 C/LLVM exports per SDK used by the compact/four-source native
interface matrices are byte-identical to the already qualified exports.

The [qualification record](evidence/x86-compact-segments-2026-10-27.json)
records both SDKs, generated objects, source recorders and the ASan
counterexample. NeverC's native frontend remains x64-only; i386 native objects
are produced by LLVM and ordinary Clang. NeverC also checks the exported i386
C's operand transport through explicitly substituted x64 recorders. This is
source transport evidence, not i386 instruction execution. No LLVM release or
SDK pin changes are needed for these existing compiler interfaces.


## i386 four-source segment completion

All six four-source families now retain i386 CS/ES/SS and implicit SS for SP/BP
bases through LLVM, HighC and LLVM-to-C. The existing byte control remains
valid; a checked second byte carries the new segment. Shared lifter selection
and MedIR/HighIR offset-role classification also serve compact memory.
Absolute offsets that numerically alias an image object stay raw offsets,
and stack parameters remain integer values rather than relocated pointers.

[Intel's four-source specification](https://cdrdv2-public.intel.com/874247/334569-090-sdm-vol-2d.pdf)
admits both 32-bit and 64-bit modes and suppresses the whole m128 access when
no participating lane is active. Concrete execution therefore refuses active
CS/ES/SS accesses without a descriptor environment, while a zero mask requires
no segment observation. Scalar FMA retains the old destination's upper 96 bits
in both merging and zeroing forms. Native instructions continue to own the
four sequential arithmetic steps, descriptor checks and faults.

At integrated code `ed0152e32f` (implementation `b5b724b7c7`), both SDKs pass
78 tests each, including 3,024 four-source and 13,608 compact decoder/lifter
checks. Each SDK emits 540 four-source and 270 compact i386 objects across
ELF/COFF/Mach-O and default/NoOpt pipelines. Each also passes 864 four-source
and 432 compact full-source recorder runs with Clang ASan/UBSan and NeverC,
plus 252 packed-constant comparisons with each compiler. The expanded external
four-source matrices pass 522 objects, 10,656 native encodings and 16 source
recorders per SDK. The unchanged compact native-interface exports match the
previous qualified corpus byte for byte.

The [qualification record](evidence/x86-four-source-segments-2026-10-27.json)
keeps object and source-transport evidence separate from physical execution.
The LLVM and NeverC interfaces already expose these segment controls; no new
compiler builtin, LLVM release or production pin is needed for this change.
NeverC's frontend remains x64-only, so its substituted recorders validate the
exported i386 C's values and storage on x64, not an i386 executable ABI.
## i386 RAO segment completion

Legacy AADD/AAND/AOR/AXOR now retain i386 CS/ES/SS and implicit SS for SP/BP
bases through LLVM, HighC and LLVM-to-C. The optional final control byte keeps
`1` for long-mode stack provenance and uses `0x26`, `0x2e` or `0x36` for an i386
segment offset. The shared shape rejects mixed segments, other modes/encoding
families, wide operands and malformed control storage. Address arithmetic wraps
before native segment selection; offsets stay integers beside ordinary DS
image objects and never acquire process-pointer relocation.

[Intel's RAO specification](https://cdrdv2-public.intel.com/859029/319433-058-architecture-instruction-set-extensions-programming-reference.pdf)
admits 32-bit mode and distinguishes illegal SS addresses from faults in other
segments. Native execution retains those checks. Concrete execution refuses
CS/ES/SS access without descriptor state before reading or changing memory.
The existing relaxed ordering, natural-alignment/WB restrictions and unchanged
arithmetic flags remain instruction-owned.

The register-transport regression exposed a shared HighC defect: after
`MOV EAX,0x4000`, the native segment address printed as `&dword_4000` when an
ordinary DS load also materialized that global. Atomic, compact and four-source
calls now share the raw address renderer and the same representation-neutral
segment-offset role used by type inference. Their source fixtures cover direct
displacements, constants carried through EAX, and high-bit scalar parameters
beside an ordinary DS result, including DS reads through the same EAX value.
Unsupported raw expression shapes retain the
existing explicit diagnostic. Zero/sign extensions and narrow arithmetic stay
intact before pointer conversion. Ordinary GS loads also execute on Linux x64
with a controlled GS base: 40 comparisons per SDK cover 16/32-bit signed and
unsigned parameters/constants, both extension kinds, wrapping addition, byte
extraction and narrowing casts at O0/O2. The shared constant-address evaluator
now applies those views at their declared widths instead of stripping them.

Both the pinned r6 SDK and the native LLVM fork pass 100 focused tests on
integration `8bcd359a15`: the 95 core regressions and five XBEGIN tests. Per SDK,
the atomic segment target covers 1,008 decode/lift combinations, 120 malformed
contracts, 24 wrapped offsets and 12 descriptor-state refusals. Its 72 source
profiles produce 360 objects; compact and four-source regressions add 810.
External validation executes 1,872 Clang/NeverC source cases and 36,720
controlled i386 completions. The final mixed-role fixtures retain byte-identical
C, IR and external native-object inputs; COFF timestamp bytes and command
temporary paths are the only normalized differences. The
[qualification record](evidence/x86-atomic-segments-2026-10-27.json) identifies
code commits `06f7628d0f` and `270a66d88b`, integrations `048f7be35f` and
`8bcd359a15`, toolchain revisions, corpus inventories and hashed reports.
The final integration also checks 65,540 immediate-size metadata cases against
each rebuilt Capstone library, plus the generated full/reduced tables. XBEGIN
adds 1,572,864 rel16 checks, 1,656 prefix/wrap cases and 120 native/C objects
per SDK in a separate corpus. Eight additional pinned-SDK AArch64 pointer and
raw-SP regressions cover the shared source boundary. All tests pass without
skips; the ordinary GS checks execute 40 loads per SDK. Code publication
`bd665c5a16` adds a reviewed upstream symbolic-window size guard; its native
x86 and C address code is identical to the qualified snapshot.

LLVM already supplies the four `.legacy.address32` intrinsic interfaces and
segment controls. This change requires no new LLVM builtin, release or SDK
pin. NeverC's frontend remains x64-only; its substituted host recorders check
the exported i386 C's operand values and storage. i386 native objects and C ABI
checks use LLVM and ordinary Clang. The independent controlled completion
oracle does not establish descriptor faults, physical atomicity, coherence or
WB memory behavior.

## Portable owned FNOP and MMX resets

The explicit owned x64 portable profile now admits FNOP, EMMS and FEMMS across
the concrete interpreter, generated LLVM/HighC/LLVM-C interface and portable
translation selector gate. Pending waiting exceptions, invalid control words
and unknown incoming control/status refuse before mutation. FNOP updates guest
FIP while retaining the profile's undefined condition-code bits. EMMS and FEMMS
clear TOP and empty the tags; FEMMS also invalidates every physical payload's
provenance. General MMX data operations and typed/unowned or i386 state are
still outside this profile.

Original EMMS execution exposed an incorrect TOP-preservation assumption in
both the ordinary owned interpreter and the portable path. A shared private
state helper now resets TOP while rotating FXSAVE logical slots to preserve
physical register identities. Physical tags and known-payload masks do not
rotate. Unicorn's Haswell model reproduces the old incorrect TOP behavior, so
EMMS uses the original native instruction as its reference instead.

LLVM commit `ce2ee24b501f0aad3a8291a378e016848b0727b2` adds the void,
zero-argument `llvm.x86.fnop()` intrinsic with waiting, status and scheduling
effects. NeverC commit `29ed2c9372030696d16ec54c313b542aa67a11c1` adds
`__builtin_ia32_fnop()` and synchronized frontend/backend tables. LLVM IR,
NeverC and its LLVM bridge execute six O0/O2 profiles on the recorded Intel
x64 host, covering 288 state observations and 12 pending-#MF deliveries at
the actual FNOP instruction. This does not add a Clang frontend builtin.

The [qualification ledger](evidence/x86-x87-resets-2026-10-28.json) binds all
results to their tested commits and artifacts. Each SDK passes 36 generated
reset artifacts with 2,700 state observations and 576 original-instruction
comparisons; the prior arithmetic fixture separately passes 36 artifacts with
6,096 observations and 5,760 original comparisons. Publication commit
`710180d84eb925e6ee07fe6721774781055a0f20` passes 1,227 pinned-SDK and 1,225 full-SDK tests with no failures. Each skips 49 native
AArch64 tests on the x64 host and one Windows-only single-step observer.
The full SDK configuration excludes two Unicorn reference tests.
The pinned suite's sole aggregate 3DNow timeout is repaired by giving each
instruction/form its own ordinary CTest deadline: all 103 cases pass and keep
all 960 objects. The existing QEMU guest consumes those exports and passes
368,640 state and 4,080 fault comparisons, while its 1,440 pending-#MF and
240 stack-#SS differentials remain unqualified.

Native ARM64 [run 40680179646](https://github.com/NeverSight/NeverD/actions/runs/40680179646)
executes all 36 new reset artifacts and 2,700 observations at the same publication
commit. Its 225 distinct seeded state transitions match both local x64 SDKs.
The later [run 40697970738](https://github.com/NeverSight/NeverD/actions/runs/40697970738)
at `c27c87a9a1d2f816cf38392278d4017d96d7f832` also passes all seventeen native
AArch64 translation tests. Reset sessions retain 450 observations and 882 direct
JITLink objects, including eighteen refusal cases and completed-prefix checks.
Both native host jobs and their comparison pass; independent downloaded-artifact
audits confirm zero differences across 2,700 reset, 6,096 prior generated and
57,888 arithmetic observations per host.

The local pinned SDK passes 1,544 tests at `c27c87a9a1`; the full asserting SDK
passes 1,542 at `05307e249b4f16b1f2d42821a296060dd7c34e3e`. Each skips 56
platform/fixture-dependent tests. The latter commit only repairs the parameter
count of a negative inline-assembly fixture so LLVM assertions allow the intended
missing-clobber check to run. All nineteen pinned constant/control tests and both
SDKs' generated reset/arithmetic checks pass after that repair. Physical FEMMS,
privileged #NM behavior and complete architectural equivalence remain
unqualified. LLVM release, production SDK pinning and the LLVM gitlink remain
unchanged while the global instruction gaps are open.

## Native x87 control-word interfaces

LLVM `d6719fa9d041bb4b8f4f53ce9b8f8dfdf547923b` supplies the fixed
`void llvm.x86.fnstcw(ptr)` and `void llvm.x86.fldcw(ptr)` interfaces. NeverC
`2537751e7d19915010b32c2b8f71698977886b34` supplies
`__builtin_ia32_fnstcw(unsigned short *)` and
`__builtin_ia32_fldcw(const unsigned short *)`. Their native operations access
exactly two bytes without assuming pointer alignment. FNSTCW is nonwaiting;
FLDCW checks prior pending exceptions before accessing its operand. A control
word that newly unmasks an exception leaves delivery to a subsequent waiting
operation. The LLVM effects retain repeated calls and surrounding memory
operations, and the machine descriptor retains FPCW/FPSW dependencies.

NeverD uses these LLVM interfaces when registered. Its entry control read,
HighC expressions and LLVM-C calls share the private X86 C rendering helper,
which selects the NeverC builtin when available. The old r6 SDK and compilers
without the new builtins keep the existing owned assembly path. One LLVM-call
validator rejects malformed, retyped, aliased, defined, variadic or non-x86
calls before function filtering. Combined constant-load assembly and the
existing typed scalar/state contracts are unchanged; these interfaces do not
establish full fault-PC equivalence for the lifted typed projection.

The [qualification ledger](evidence/x86-x87-control-word-2026-10-28.json) records
eight LLVM code-generation/effect tests, 111 NeverC x86 frontend tests, five
backend tests and fifteen generator tests. LLVM checks i386/x64 ELF, COFF and
Mach-O; NeverC checks its supported x64 targets. Six direct LLVM, NeverC and
text-IR bridge O0/O2 profiles on the recorded Intel Linux host pass 6,912 state
observations, 120 expected faults and 24 page-boundary accesses. Fault checks
observe the actual opcode, saved CW/SW and completed prefix without resuming
generated code. Independent negative controls reject missing stores, early
operand reads, lost prefixes and widened memory accesses.

At `5d9c6f1f876a0252a2da8e3e99ad05adddafdcad`, the pinned SDK passes 1,825
tests and skips sixty; a separate successful NeverC run fills one of those
skips, giving 1,826 passed and 59 skipped. The full SDK passes 1,827 and skips
56. Both repeat the generated reset/arithmetic checks and capability audit.
All 56 retained HighC/LLVM-C constant/control programs also compile through
NeverC at O0/O2, require native control-word IR calls, and pass 86,016 exact
binary80/control comparisons against original instructions. Physical
qualification remains limited to the recorded x64 host; i386 runtime, #NM,
alignment-check delivery and complete architectural equivalence are not
claimed. The production SDK pin and LLVM gitlink remain unchanged.

## Native x87 status, reset and wait interfaces

The LLVM fork now supplies `i16 llvm.x86.fnstsw()`,
`void llvm.x86.fnstsw.mem(ptr)`, `void llvm.x86.fnclex()`,
`void llvm.x86.fninit()` and `void llvm.x86.fwait()`. NeverC exposes the
corresponding header-free `__builtin_ia32_fnstsw`,
`__builtin_ia32_fnstsw_mem`, `__builtin_ia32_fnclex`,
`__builtin_ia32_fninit` and `__builtin_ia32_fwait` builtins. FNSTSW retains
separate AX and two-byte DD /7 memory forms. Both have conservative IR effects
and FPSW dependencies; unused reads still execute. FWAIT keeps its pending
exception check. FNCLEX and FNINIT remain nonwaiting operations.

FNINIT invalidates compiler-owned FP/ST/MMX values through its register
clobbers and scheduling boundary. Live values must survive through spills and
reloads. This describes register allocation, not physical payload erasure.
The old SDK assembly fallback now also declares the MMX clobbers. Ordinary
unconstrained floating-point IR retains its existing environment assumptions.

NeverD's typed FNINIT/FNCLEX/FWAIT operations select registered native calls.
One X86 state-call contract now validates all seven control/status interfaces
before function filtering, and one private X86 helper renders their C builtin
and assembly alternatives for HighC and LLVM-C. Malformed declarations,
retyped calls, aliases, definitions, invokes, calling conventions, address
spaces and non-x86 use are rejected. The former control-only validator has
been replaced by this shared contract and its broader negative tests.

An owned context still executes its restore/operation/save/host-restore as one
assembly unit. Typed `X87ReadStatus` still consumes the status sampled by its
own operation; replacing it with ambient FNSTSW would read the wrong state.

The [qualification ledger](evidence/x86-x87-status-2026-10-28.json) binds LLVM
`5740ed1d13baa01ca5f82d82ebc927e656620b39` and NeverC
`a26c5ba817626a13f58ec0a19d6e238999f8af0d` to forty LLVM code-generation tests,
113 NeverC x86 frontend tests, six backend tests and 53 generator unit tests.
Six direct LLVM, NeverC and text-IR bridge O0/O2 profiles pass 34,560 state
observations, sixty expected faults, twelve page-boundary accesses and 1,536
live-value cases on the recorded Intel Linux x64 host. All profile outputs
agree. The shared qualification driver also repeats the existing control-word
matrix, with unchanged generated sources and all six profiles passing.

At `6f7912079bda8880c2b32597c17ad050875a27a9`, both NeverD SDK profiles run
502 tests: r6 passes 487 and skips fifteen; the native fork passes 490 and
skips twelve. Both execute the Clang and NeverC C projections. Eleven skips
require native AArch64 and one requires Windows single stepping; r6 additionally
lacks three native virtualization/descriptor interfaces. The later dev
integration at `0329646f8c3b9d90cd323a4a625d73c7a9aacf91` repeats 42 affected
x87 interface, source-stack and machine-state tests on each SDK, all passing.

These native interfaces do not close the complete-machine-state, continuation
or physical qualification gaps listed above. LLVM release, the production SDK
pin and the LLVM gitlink remain unchanged until those global gaps close.

## Native x87 environment and register-image interfaces

The LLVM fork and NeverC provide eight fixed interfaces for
`FNSTENV / FLDENV / FNSAVE / FRSTOR`: the `16` suffix selects 14-byte
environments or 94-byte register images, and `32` selects 28 or 108 bytes.
Each LLVM interface takes one pointer; NeverC exposes matching header-free
`__builtin_ia32_<operation><format>` builtins, with const pointers for restores.
Their volatile native memory accesses retain exact sizes and byte alignment.

FNSTENV masks exceptions after saving the incoming environment. FNSAVE also
saves register payloads and initializes the FPU. Restores check already
pending exceptions before reading memory and defer exceptions loaded from the
image until a later waiting operation. Changes to TOP/tags invalidate
compiler-owned x87/MMX values even when physical payloads survive; scheduling
boundaries and register clobbers preserve those compiler values through
spills/reloads.

The unowned NeverD lifter now retains operand-size-16 images explicitly.
Previously the generic memory path discarded that format and could issue a
28/108-byte access for a 14/94-byte operand. REX.W retains its precedence over
66 in long mode. The LLVM emitter selects registered native APIs when
available; r6 retains exact format prefixes and full state clobbers in its
fallback. HighC and LLVM-C share builtin/fallback rendering, including FS/GS
overrides. Owned restore/operation/save sequences remain atomic in their
existing context boundary.

Full LLVM `f35c3ce214cd0bb12849ea46fdb826864444786b` and NeverC
`5382a3f7f8aaebb26cf04f2f53f217e456ad0bc5` pass six native Linux x64
profiles: direct LLVM, NeverC and NeverC IR through full LLVM at O0/O2.
Independent raw-byte references check 55,296 state observations, 480 expected
faults in 624 fault/nonfault cases, 96 protected-page boundaries and 3,072
live x87/MMX cases. All six observation streams match byte-for-byte. The
compiler regression includes 43 LLVM tests, 115 NeverC frontend tests, seven
backend tests, 60 generator tests and 16 synchronization checks.

Physical evidence is limited to the recorded Intel Core i9-13900H Linux x64
host. i386 runtime, privileged #NM, alignment-check exceptions and historical
processors remain unqualified. These pointer APIs do not establish a complete
opaque machine context. Global completion and the LLVM release/production
pin update remain separate work.

NeverD feature `02adae41c2` and integrated source
`fd261b092bc2ccf324f130f3b8e8f166e94654ae` pass the final 18-target matrix:
r6 passes 348 of 349 cases, with the existing REP native-contract case skipped
because that SDK does not register its APIs; the local native SDK passes all
347 cases. The native profile excludes two optional Unicorn references.
Both profiles include 144 decoder combinations, 16 FS/GS variants through
both C routes, and 3,072 C-route comparisons per SDK against original bytes.
NeverC IR audits confirm native calls in all 16 generated environment functions
at O0/O2 for direct-call and legacy-assembly inputs.

The wider run exposed a stock-Clang fixture gap for the fork's older control,
status and reset APIs. `LLVMHostX87Fixture.h` now adapts only the cloned
host-compiler fixture; a regression confirms the production module retains
its native calls. Those source-oracle checks are separate from the six native
compiler qualification profiles. The [qualification ledger](evidence/x86-x87-environment-2026-10-28.json)
records source identities, both SDK matrices, stable compiler inputs and
rehashed artifacts, including the initial failures and their focused repair.

## Native SYSRET/SYSEXIT compiler interfaces

LLVM `230be9f7eaef` and NeverC `e05982e98` add `sysret32`, `sysret64`,
`sysexit32` and `sysexit64` under the `llvm.x86.` / `__builtin_ia32_` prefixes.
The suffix denotes operand width. SYSRET takes PC, flags and an i64 stack;
SYSEXIT takes PC and stack, with flags ambient at the instruction boundary.
All four terminate the compiler function and retain unknown memory effects.
They guarantee their named inputs and abandon the old compiler frame. Other
registers remain compiler-selected; a complete original-image context is not
restored. SYSRET and SYSEXIT64 require x64 code; full LLVM additionally exposes
SYSEXIT32 in protected 32-bit mode. NeverC remains an x86-64 compiler.

The initial glued RSP assignment failed at O2: scheduling moved it ahead of
local frame accesses. The terminal stack carrier now survives allocation and
scheduling, expanding to adjacent MOV-to-RSP and SYSRET only at final MC output.
No compiler frame access, spill, reload or ordinary epilogue can intervene.
The regression includes fixed, dynamic and high-pressure frames, native
encodings, attributes, malformed signatures and ELF/COFF/Mach-O output.

The [qualification record](evidence/x86-native-system-returns-2026-10-29.json)
binds 38 LLVM checks, 120 NeverC x86 checks and 71 generator/sorting checks, all
passing without skips. Six x64 compiler/optimization profiles perform 522,240
native KVM state/RAM comparisons; i386 SYSEXIT32 at O0/O2 adds 43,520. All eight
corrupted operand-transfer controls fail as required. The fixture checks named
input bits before comparing independent original-byte execution, and compares
every GPR, PC, flags, segment/system state and all two MiB of mapped RAM.
XSTATE is outside this comparison. Narrow unused high input bits and arbitrary
compatibility output high halves receive no architectural preservation promise.

Physical evidence is limited to the recorded Intel i9-13900H KVM environment
with CET disabled. Faults, asynchronous unwind/events and other processors
remain unqualified. NeverD's ordinary transfer proofs and explicit state-C
contracts are unchanged. The additional native frame/system-return interfaces
are qualified in the following section. The remaining state contracts in the
table above stay open; no LLVM SDK release or production pin update is claimed.


## Native frame, event and SMM compiler interfaces

LLVM `739d6012881c` and NeverC `d85e5c9c9` add 14 native interfaces:
`iret16/32/64`, `retf16/32/64`, their three immediate far-return variants,
`sysenter`, `rsm`, `erets`, `eretu` and `uiret`. LLVM uses the `llvm.x86.`
prefix and `.imm` suffix; NeverC uses `__builtin_ia32_` and `_imm`.
The frame pointer replaces SP immediately before the CPU instruction, through
a terminal carrier retained until final MC emission. Immediate zero keeps its
CA encoding. SYSENTER reads ambient entry MSRs; RSM uses the SMM save image.
These calls abandon the compiler frame and terminate the current function.
Other registers remain compiler-selected, and the APIs cannot stand in for a
complete original-machine context or a resumable NT/task-return continuation.

The [qualification record](evidence/x86-native-frame-returns-2026-10-29.json)
binds 39 LLVM checks, 123 NeverC x86/header checks and 75 generator/sorting
checks, all passing without skips. Twelve C compiler/format/optimization
profiles verify 168 exact native opcode encodings, including FRED/UIRET,
across ELF, COFF and Mach-O. The frontend registry owns builtin registration
and emission; the backend registry owns frame operation identities and the
pruned intrinsic schema. Existing opcode IDs remain stable.

Six x64 compiler profiles perform 46,080 IRET/RETF/SYSENTER state comparisons;
two LLVM i386 profiles add 10,752. They exercise 16/32/64-bit operands,
CPL0/CPL3 transitions, canonical high and unaligned frame addresses, immediate
cleanup, and plain/fixed/dynamic/pressure compiler frames. RSM adds 2,304
comparisons through KVM-mediated SMM: SMI creates the save image, the fixture
establishes code64 inside SMM, and the compiled transfer is compared with an
independent original-byte vCPU and the saved pre-SMI registers. Both normal
and SMM memory spaces are compared in full. This is not bare-metal firmware
qualification.

The shared KVM setup was extracted into `KvmTransferFixture.h`; the previous
SYSRET/SYSEXIT matrix was rerun, adding 565,760 state pairs. The complete run
therefore compares 624,896 represented state pairs and rejects all 22 negative
controls. Comparisons include GPRs, PC, flags, segment/system state and all
mapped RAM; the new frame/SMM fixtures also compare KVM event state. XSTATE
is excluded. CET, faults, asynchronous events/unwinding, other processors and
successful FRED/UIRET transitions remain unqualified. NeverD decoding and
lifting admission are unchanged by this compiler-interface work. The global
goal, SDK release and production pin update remain incomplete.

## Explicit Intel fast-system continuation

The separate [V7 continuation profile](x64-continuation-source.md#intel-fast-system-calls-v7)
now owns canonical SYSENTER and both SYSEXIT widths through the shared
`X64ContinuationSystemTransfers` owner. Its state appends live SYSENTER
CS/ESP/EIP MSRs to the unchanged V6 layout. MSR reads, writes and transfers
use the same cells; invalid selectors, noncanonical addresses and unsupported
source contexts refuse before state or RAM changes. SYSENTER admits CPL0–3
long-mode code, including conforming segments with DPL below CPL. Both exits
require CPL0; 32-bit SYSEXIT retains the eight architectural arbitrary high
halves through the existing compatibility-return owner. Every transfer stops
before the destination executes, including destinations selected for export.

The [qualification record](evidence/x86-fast-system-continuation-2026-10-30.json)
binds 362 passing regression tests with no skips. The portable matrix compares
317,784 complete states at O0/O2 through HighC and LLVMC with sanitizers.
The independent Intel KVM matrix compares 22,400
native contexts and 72 live MSR readbacks. It observes all mapped RAM and the
available 4096-byte XSAVE image, with explicitly initialized x87/XMM payloads;
larger XSAVE2/AMX and arbitrary full-vector hardware state are not qualified.
The public SDK and CLI export checks cover both C routes, layout, state,
manifest identity and exact instruction budgets. Their generated C also
executes through NeverC and NeverC IR lowered by the LLVM fork at O0/O2.

SYSENTER's strict lift now records an opaque terminal instruction; the V7
owner supplies its explicit semantics. This does not establish an ordinary
source ABI or a complete native rewritten-register context. Earlier profiles,
compatibility entry, legacy modes, faults, CET/FRED, asynchronous events and
SMM restoration retain their existing boundaries. The LLVM release and pins
remain deferred until the other instruction contracts are complete.

### Extended return flags and compatibility fast-system entry

The [entry-flags qualification](evidence/x86-return-entry-flags-2026-10-30.json)
admits RF, every IOPL value and VIF/VIP for the owned return/fast-system forms.
Input TF remains excluded because debug-trap delivery is unowned. Word IRET
retains AC/ID/VIF/VIP and clears input RF; wider IRET restores RF from the
frame. RETF and SYSEXIT clear RF, and SYSENTER clears RF/IF. This corrects the
earlier overbroad description of word IRET retaining RF: its previously
qualified input domain required RF=0. The native frame matrix covers 27,648
original instructions and 110,592 full-state/RAM comparisons; the integrated
qualification passed 1,567 tests with no failures or skips.

The [compatibility-entry qualification](evidence/x86-fast-system-compatibility-2026-10-30.json)
adds canonical unprefixed SYSENTER/SYSEXIT from flat compatibility code with
either CS.D. It checks CS.base and the complete instruction against CS.limit
before effects; SYSEXITQ and other instructions retain their 64-bit entry
requirements. SYSRET is architecturally invalid in compatibility mode.
Independent KVM execution covers 5,760 original instructions and 23,040
full-state/RAM comparisons. The SDK round trip stops at every selected
SYSENTER/SYSEXIT boundary and consumes exactly one step per transfer.
Eight NeverC and NeverC-to-LLVM C-output profiles at O0/O2 also pass.
The initial integrated run passed 1,569 tests with no failures or skips.
After merging the concurrent packed-arithmetic audit and C-call rendering
changes, 1,626 tests across twelve labels passed with no failures or skips.
Nonflat compatibility entry, legacy modes and the other remaining contracts
above are unchanged; no LLVM release or pin update is claimed.


## Native immediate-abort RTM qualification

`llvm.x86.rtm.abort.pair(i32 immarg)` now owns one uninterrupted XBEGIN / XABORT
sequence and returns its actual EAX status. The LLVM fork supports 32/64-bit
code generation; NeverC exposes the builtin and `__rtm_abort_pair` header
interface in both modes. Linux i386 uses the full LLVM external-backend driver.
It also provides a generic native CPUID query. CPUID arguments are
evaluated once, including the existing Microsoft spellings.

The explicit `kernel-events-v6` provider admits canonical rel16 and rel32
XBEGIN immediately followed by XABORT. One shared decoder owns signed fallback
arithmetic; the receipt retains all eight or nine original bytes. The provider
uses native compiler operations when available and keeps the existing single
assembly block for older C compilers. Independent XABORT entry still requires
its own native environment. No general transaction ownership is inferred.

The [November 1 qualification record](evidence/x86-rtm-abort-pair-2026-11-01.json)
binds source, compiler, executable and command hashes. All 256 abort codes pass
against independent raw bytes through NeverC and both LLVM backend pass
managers at O0/O2: 245,760 pairs, including 196,608 forced early aborts. The
actual HighC/LLVMC exports, both dispatch styles and both displacement widths
pass 15,360 represented-state comparisons: 3,072 explicit-abort publications
and 12,288 CPUID refusals. The 24 exported sources, manifests and harnesses are
identical between the local native LLVM SDK and production r6. The full
continuation/HLE/SNP regression passes 57 tests per SDK; NeverC passes all 150
X86 tests, LLVM passes 11 focused tests, and 37 generated-table checks pass.

SDE 10.13.1's `-tsx` overrides forced-abort mode. Omitting it allows exact
statuses 0, 2, 6 and 8 but also clears CPUID.RTM. The direct intrinsic fixture
explicitly enters that emulator-only mode; production source still refuses it.
Consequently these results do not qualify early-abort publication through the
provider's CPUID guard or physical RTM behavior. General transaction bodies,
nesting, memory rollback and fault/event continuations remain open. The LLVM
release, production SDK pin and submodule revision remain unchanged.

## Selected native RTM transaction completion

`native_rtm_regions` now keeps the outer native checkpoint live across
translated body steps and selected guest calls. It commits state and original
RAM at the outer XEND, restores both on explicit/nested/CPUID/PAUSE abort, and
uses a separate private rollback channel for unsupported paths and exhausted
budgets. Standalone XABORT/XTEST, both displacement widths and both source
routes share the [explicit RTM contract](x86-rtm-regions.md). System effects and
nonstatus-flag changes do not inherit admission merely because ordinary V6
source can model them.

[The dated evidence](evidence/x86-rtm-regions-2026-11-01.json) records 576
compiler/emulator configurations, 36,864 harness rounds, identical native/r6
exports and 61 passing regression tests per SDK. It also records the CPUID
header counterexample and native-intrinsic correction in NeverC, plus the LLVM
header constraint fix. This closes selected transactional body, nesting and
rollback execution; physical RTM, other state domains, faults/events and the
release/pinning gate remain separate.


## Native RTM prefix completion and NP correction

The two explicit RTM providers now share the instruction byte grammar with
ordinary lifting. Valid ignored prefixes and XBEGIN width/REX ordering retain
the complete original lengths and signed fallback. Prefixed XABORT immediates
participate in the private-refusal collision check. Immediate-abort pairs
independently admit prefixes on both original instructions.

The same work fixed an existing semantic error: 66/F2/F3 XEND/XTEST were lifted
as valid transactions although their NP encodings forbid those prefixes.
SDE original-byte execution rolls back the preceding store; the previous
canonicalized source committed it. Both lifting modes and both source routes
now reject those bytes. The [qualification record](evidence/x86-rtm-prefixes-2026-11-01.json)
records the counterexample and native compiler/source comparisons. The other
context, fault and physical-execution gaps above remain; the r6 SDK pin is
unchanged.

## Explicit IA-32e fault and event delivery

The V6 `event_delivery` binding now supplies a shared exception/IRQ/NMI entry,
including CPL0–3, non-flat 16/32-bit compatibility sources, conforming handlers,
RSP0–2, all IST choices, optional architectural error codes, RF classification,
CR2 and NMI blocking. It distinguishes inhibited events from invalid state and
stops before executing the handler. Canonical UD2 and admitted unsigned 64-bit
DIV now produce #UD/#DE through this entry when the binding is selected.
The register-division extension below includes IDIV and every operand width.

[The delivery contract](x86-event-delivery.md) and its original-instruction KVM
matrix define this coverage. It is not automatic fault production for every
instruction, complete legacy i386 execution, SMM/SGX transition support or a
faulting descriptor/page-walk model. LLVM/NeverC already express the integer,
memory and control-flow operations used by this projection; no new inline asm
or compiler intrinsic is required for this change.

The [event-delivery evidence](evidence/x86-event-delivery-2026-11-01.json)
records both 202-test SDK suites without skips, byte-identical source artifacts,
and 80,640 additional NeverC/full-LLVM native comparisons.

## Native SMM software-state restoration

The [native SMM V12 profile](x86-smm-return.md) now imports explicit SIMD/MXCSR
and transports x87, CR2, CR8 and KernelGSBase before canonical RSM. The new
`llvm.x86.rsm.context(ptr)` and NeverC builtin keep XRSTOR64/RSM adjacent after
register allocation and scheduling, with no compiler memory or stack access
between them. Hardware consumes the actual ambient SMI save image. SVM and
SMM share XSAVE admission and explicit SIMD import in one owner.

[The recorded qualification](evidence/x86-smm-return-2026-11-01.json) contains
408 passing continuation tests across both SDKs, identical C/manifest artifacts,
18,432 native compiler state pairs and 36,864 native exported-source pairs.
The oracle retains the original image independently of the source projection;
wrong RSM bytes and omitted XRSTOR are rejected. These are KVM-mediated SMM
results. SMI entry, other software-managed banks, fault/event routing, SGX and
legacy i386 state retain their documented boundaries; no release or pin change
is inferred from this qualification.

## Native SGX input state and original instruction address

The [V13 profile](x86-sgx-transfer.md) imports explicit GPRs, flags and
x87/SSE/AVX before terminal native EENTER/ERESUME/EEXIT. The native LLVM and
NeverC interface jumps to the original ENCLU instead of relocating it, retaining
EENTER's next-PC output and the native AEP/continuation. Entry selection stops
at the requested instruction; prefixed forms remain explicit native requests.

The [qualification record](evidence/x86-sgx-transfer-2026-11-01.json) includes
412 passing continuation tests across both SDKs, 442,368 native input-state
observations and 55,296 adjacent SMM state pairs. It checks aligned original-site
target literals with CR0.AM enabled and AC set, and rejects missing-XRSTOR and
wrong-site mutations. The host lacks SGX, so all SGX observations stop before
ENCLU. Actual enclave execution/AEX, full legacy i386 dispatch and general
fault/restart/asynchronous ownership remain unqualified; the LLVM SDK pin and
submodule revision are unchanged.

## Register division and #DE at every operand width

Canonical register DIV/IDIV now have complete undefined-output audits for
8/16/32-bit i386 and 8/16/32/64-bit x64 forms, including legacy high bytes and
REX low/extended registers. Lifting reads the actual high dividend register;
a previous CWD/CDQ/CQO or XOR of that register cannot specialize a separate
instruction span. This also fixes existing memory-divisor lifting and removes
the decoder-local dividend cache; signed and unsigned forms share one lifter.
Quotient and remainder writes retain byte/word merging and
long-mode dword zero extension. The six undefined arithmetic flags are bound
only after successful division.

Explicit x64 control continuations check divisor zero and the full signed or
unsigned quotient range before publishing state. Under V6 `event_delivery`,
these cases deliver #DE through the shared descriptor/frame owner, with the
original faulting PC; otherwise they return status 5 with unchanged state.
Signed guards use unsigned magnitudes and a double-width exclusive bound, so
neither divide-by-zero nor signed-minimum overflow reaches host division.

Both C routes match original CPU DIV/IDIV at O0/O2, including divisor aliases,
signed extrema and complete rejection/fault state. NeverC and the full LLVM
legacy/new backends pass 24 execution profiles and 164,736 native comparisons.
See [the qualification record](evidence/x86-division-2026-11-01.json) and
[event contract](x86-event-delivery.md). The subsequent memory audit admits
ordinary ModRM/SIB, displacement, address-size, RIP/EIP-relative and FS/GS
division forms. Successful operand reads precede #DE and all state publication.
It checks 166,122 memory encoding shapes across i386 and x64; the x64 source
matrix compares 80 original memory instructions and 8,000 input states per
compiler profile against an independent KVM CPU, including full #DE frames.
Memory access faults, redundant prefixes, recursive delivery faults and the
legacy i386 source dispatcher retain separate boundaries.

The optional [IRQ/NMI scheduler](x86-event-scheduling.md) now connects event
delivery to original instruction boundaries, with persistent STI/MOV-SS
inhibition and acknowledgment only after delivery. Controller priority and
arrival are explicit producer inputs; this does not implement APIC/devices,
partial-instruction interruptions, SMI entry or enclave AEX.
The [memory-division and scheduling qualification](evidence/x86-event-scheduling-2026-11-01.json)
records 686 passing regressions without skips, byte-identical exports across
the full fork and r6 SDK, and 180,480 original-CPU comparisons through Clang,
NeverC and both full LLVM code-generation pipelines.

## Native full-dividend division compiler interfaces

The LLVM fork provides `llvm.x86.udivrem8/16/32/64` and
`llvm.x86.sdivrem8/16/32/64`. Each takes the low half, high half and divisor
as equally sized bit patterns and returns the quotient/remainder pair from
one native DIV/IDIV. A zero divisor or out-of-range quotient retains #DE,
including when both results are unused. The byte operation transports full AX
without an AH/REX allocation conflict. Protected code16 and code32 support 8/16/32-bit operands; code16 uses
the 32-bit stack ABI and mode-correct operand-size prefixes. Code64 and x32
also support 64 bits. NeverC retains its existing x64 frontend target.

NeverC's corresponding `__builtin_ia32_[us]divrem*` builtins return the quotient
and store the remainder through their fourth argument only after completion.
The Microsoft `_udiv128(high, low, divisor, remainder)` spelling uses the same
native operation with its own argument order. It no longer lowers overflowing
quotients to ordinary i128 arithmetic and truncation.

NeverD's double-width LLVM emitter selects the intrinsic when the SDK supplies
it. LLVM-to-C validates the native signature and effects, and shares one
result-pair renderer with the earlier assembly contract. Generated C selects
the NeverC builtin where available and retains a native assembly fallback for
other compilers. The explicit continuation's invalid-state/#DE delivery checks
remain at their existing owner before arithmetic; ordinary typed source still
retains its division precondition contract. This compiler interface does not
add general memory-fault recovery or original-PC event continuation.

The [native division qualification](evidence/x86-native-division-2026-11-01.json)
records 662 passing NeverD tests across the native and r6 SDKs, without skips.
LLVM/NeverC execute 14 native i386/x64 compiler profiles with 718,848 original
instruction comparisons, including 416,808 divide errors. The LLVM-C pair
projection adds 27,648 comparisons across both SDKs and both C compilers;
exported continuations add 109,824 Clang and 164,736 NeverC/full-LLVM
comparisons. Sixteen LLVM code-generation regressions, 21 NeverC frontend
regressions and ten generated-table tests pass. The recorded `_udiv128`
counterexample distinguishes the old optimized-away overflow from the new
native call. No release, SDK pin or LLVM gitlink is changed by this work.

The [protected code16 division qualification](evidence/x86-native-code16-division-2026-11-03.json)
adds 165,888 native state pairs on P/E cores, plus 82,944 code32 pairs and
718,848 existing i386/x64/NeverC result/fault comparisons. All ten related LLVM
and ten NeverC frontend tests pass. Wrong-divisor and erased-unused-DIV
controls fail as intended. Protected coverage includes native #DE frames,
argument transport, result projection and ABI return checks at CPL0; it does
not add operand-memory fault or asynchronous-event qualification.

## Owned paged RAM and recursive delivery faults

`translate/X86/X86Paging` owns the bound CPU's legacy i386, PAE and four-/five-level
walks, page sizes, access permissions, A/D publication and architectural fault
metadata. `X86PagedMemory` plans cross-page operands before publishing results
or data; missing physical backing remains an embedding failure. Complete-operand
canonical checks precede page walks, so #GP/#SS cannot be replaced by an earlier
#PF on the first page. PAE register reload validates the complete new bank before
replacement and reports invalid present entries as #GP.

`X64PagedEventDelivery` evaluates the existing shared V6 descriptor/frame
semantics over this RAM. Nested delivery faults retain their selector/IDT error
codes, CR2 updates, NMI blocking and completed descriptor/frame writes. The
exception classes select #DF or shutdown, with no synthesized reset. Same-level
entry avoids an eager extra descriptor read after an accessed-bit write.
Operands, table cells and handler frames support 64-bit linear wrap. Native
#UD/NMI fault chains preserve NMI blocking across recursive entry.

The [contract](x86-paged-memory.md) and
[qualification record](evidence/x86-paged-memory-2026-11-01.json) distinguish this
C++ binding from generated source. Both SDKs pass the 440 existing continuation
regressions plus the paged-memory/event checks. Each SDK executes 900 original
CPU comparisons, including 292 fault/event comparisons within that total;
five-level native execution is explicitly skipped on the non-LA57 host.
The subsequent [generated scalar executor](x86-paged-execution.md) integrates
both C routes with the paged memory context, byte-fetch authentication, scalar
instruction commit and synchronous fault/restart state. Its CPU matrix covers
scalar loads/stores, RMW, full-dividend division, conditional memory reads and
near stack/control transfers. Partial instructions, complete legacy i386
dispatch, SMI/SGX AEX and the documented external-device domains remain open.
LLVM release and pin completion are not inferred from this qualification.

The paged source binding also executes canonical INT n and both INT3 encodings
through the shared IDT owner. Its original-CPU matrix covers every vector,
including software invocations of exception-numbered and OS-service-shaped
vectors, user and supervisor entry, missing gates and faults reading a gate.
Failed software entry restarts INT itself; successful entry saves fallthrough
without a vector-inferred error code. Active CPL3 scalar alignment checks now
require an explicit CPU priority binding, with canonicality checked first;
the local CPU qualifies alignment before paging. These changes retain the
separate partial-instruction and external-device boundaries above.

## Paged IRQ/NMI and virtual-interrupt flags

The paged continuation now reuses the existing instruction-boundary scheduler
with its faultable IDT owner. Event acceptance survives secondary faults and
shutdown; producer acknowledgment is distinct from APIC EOI. Architectural
attempts remain charged if exception entry subsequently encounters missing
physical backing, while operand backing failures preserve restart budgets and
inhibition. Eligible interrupts are selected before instruction fetch.

CLI/STI now cover CPL/IOPL permissions, PVI-directed VIF changes and VIP faults
in this code64 binding. The shared runtime also generates the pre-instruction
#GP for CPL3/PVI with VIF and VIP both set, before any fetch or operand effect.
The generated scheduler starts STI inhibition only when IF actually changes.
Paged event frames also retain noncanonical or out-of-limit saved PCs as data.
Original CPU cases cover a sequential x64 fetch fault, 16/32-bit compatibility
CS-limit faults, and a POPFQ-enabled IRQ before a noncanonical fetch.
The [paged contract](x86-paged-execution.md#paged-irqnmi-scheduling) describes
ownership, runtime linkage and the remaining partial-instruction, device,
legacy-mode, SMI and enclave boundaries. This is not global x86 completion or
an LLVM release/pin claim.

The [November 2 qualification](evidence/x86-paged-scheduling-2026-11-02.json)
records 558 passing tests, two LA57 oracle skips and 118,510 original-CPU
comparisons across the native-intrinsic and pinned r6 SDKs. All 422 exported
artifacts match between SDKs; 186 prior no-fault C/header outputs are unchanged.


## Faultable interrupt returns

The paged V6 source binding now admits canonical IRET, IRETD and IRETQ. It
shares return semantics with the successful-RAM source path and uses a bound
CPU frame-access order for precise CR2 and descriptor-write effects. NMI
unblocking survives return faults; same-CPL data caches are preserved, while
outer returns revalidate selectors. Actual generated handlers can repair a
mapping and retry a faulting IRET, or return from scheduled IRQ/NMI delivery.
Compatibility returns publish their state and undefined upper-half witnesses
at the existing privilege-return boundary. See the
[contract and qualification limits](x86-paged-execution.md#faultable-iret-iretd-and-iretq).

This closes the paged event-entry/handler/IRET/retry path. It does not close
legacy i386 dispatch/task gates, SMI/software SMM, SGX enclave/AEX/EPCM,
REP/gather/XSAVE partial completion, or the external-device, TLB, CET/FRED and
concurrent-memory domains. No final LLVM release or pin update is claimed.

The [IRET evidence](evidence/x86-paged-iret-2026-11-02.json) records 566 passing
tests, two LA57 skips and 130,290 CPU comparisons, including 11,780 new return
and handler comparisons. It explicitly records 272 #AC VMX/NMI discrepancies;
450 exports match across SDKs and 186 earlier no-fault outputs are unchanged.

## Faultable far returns

The paged V6 binding now also executes canonical RETF at all three field widths,
including unsigned immediate cleanup, same/outer-CPL state transitions and
fault-handler repair/retry. It shares descriptor/frame semantics with the
existing source owner. Descriptor reads precede RPL errors; completed accessed
writes survive later faults. NMI stays blocked, and early versus post-write
backing stops retain distinct progress accounting.

Two explicit processor profiles preserve the observed P/E-core difference in
RETFQ compatibility-address validation. The oracle pins its processor and the
qualification exercises both core classes; this is not a universal x86 ordering
claim. Expanded IRET cases also correct competing descriptor-page/RPL faults.
See the [runtime contract](x86-paged-execution.md#faultable-retf-and-parameter-cleanup)
and [qualification evidence](evidence/x86-paged-retf-2026-11-02.json).
The remaining legacy-mode, SMM, enclave, partial-instruction and external-device
boundaries above still apply; LLVM release/pin completion is not implied.

The RETF evidence records 578 passing test runs, two LA57 skips and 170,382
CPU comparisons across both SDKs and both local core classes. Of these, 27,648
exercise RETF; 544 IRET #AC VMX/NMI discrepancies remain explicitly separated.
All 474 primary exports match between SDKs, and the 186 prior no-fault outputs
remain unchanged.

The subsequent [LSS event-boundary audit](evidence/x86-lss-event-boundary-2026-11-02.json)
confirms that successful LSS does not start or renew MOV/POP-SS inhibition.
Its expanded native scheduler oracle covers all three widths and both local
core classes. Existing scheduler semantics are retained; this validation does
not add paged segment loads or close the remaining global state-model gaps.


## Paged far-pointer loads (November 2)

The V6 paged executor now admits long-mode LSS/LFS/LGS through the shared
segment semantics, including 16/32/64-bit destinations, all privilege levels,
GDT/LDT access, null-selector policies, accessed writes and ordered #GP/#SS/#NP/
#PF/#AC faults. Both C routes use the same runtime owner and qualified
`OffsetFirst` processor profile. Single ignored long-mode CS/DS/ES/SS overrides
are admitted by the shared raw grammar. IRQ/NMI scheduling and a generated
page-repair/IRET/retry handler compose with the loads. See the
[paged far-pointer contract](x86-paged-execution.md#faultable-lss-lfs-and-lgs).

The [qualification evidence](evidence/x86-paged-far-pointer-2026-11-02.json)
records 604 passing test runs, two LA57 skips and 768,246 CPU comparisons,
including 580,440 far-pointer comparisons. Both SDKs produce identical primary
and E-core exports; all 484 prior outputs are unchanged. Existing IRET #AC
VMX/NMI differences are counted separately. The native LLVM/NeverC compiler
interface checks also pass without changes to those far-load interfaces.

The earlier LSS audit above remains a historical scheduler qualification; this
change adds the previously refused paged instruction execution. It does not
complete legacy i386 dispatch, SMM/SGX software environments or partial-progress
instructions. The final LLVM release/pin remains deferred until those global
contracts are completed.

### Paged port I/O device binding

Long-mode IN/OUT and canonical single/F3 INS/OUTS now have an explicit paged
V6 device path, including TSS permission checks, faults, partial completion,
device pauses, page-fragment input writes and event resumption. The existing
LLVM/NeverC native interfaces remain available; the software device path emits
ordinary imported calls. This does not complete legacy i386 segmentation,
physical device timing/read-ahead, or the other remaining system-state domains.
See the [port contract](x86-paged-execution.md#explicit-port-devices).

The [qualification record](evidence/x86-paged-port-io-2026-11-02.json) records
779 passing tests and three explicit skips across the native LLVM SDK and r6.
Both SDKs produce the same 704 C/header/manifest artifacts. The port matrix
contains 154,496 KVM comparisons, including 75,840 fault states and 9,728 input
effects retained on a fault. These are intercepted device-emulation results,
not physical port qualification. The 4,096 omitted-#AC cases and 384 incorrect
SS-override fault classifications are asserted separately and excluded from
equivalence counts. Original CPU MOV probes and Intel's ignored-prefix rule
support retaining #GP for noncanonical OUTS despite KVM reporting #SS.
The report preserves the earlier counterexamples and superseded runs instead
of treating their passing results as proof of the corrected implementation.
After merging the shared register-DCE optimization from `e54aa42afd`, both
SDKs pass all 38 focused DCE/port checks. All 24 port source/manifest files
remain identical to the qualified exports; repeated comparisons are recorded
separately from the primary totals.


## Bound legacy segment operands

The common protected 16/32-bit segment owner now checks cached permissions,
whole-offset limits and expand-down bounds before paging. Its paged adapter
retains #GP/#SS priority, #PF details, A/D effects and whole-operand publication
across 32-bit linear wrap. Concrete RAO, compact memory and four-source
CS/ES/SS operands can use an explicit cache for one operation; unbound active
accesses still refuse. See [the segment contract](x86-legacy-segments.md) for
full-limit execution choices, mask behavior and the separation from descriptor
loading, legacy dispatch and exception delivery. The global completion and
LLVM release/pin gates remain open.

The [cached-segment qualification](evidence/x86-legacy-segments-2026-11-02.json)
records 528 passing tests, two LA57 skips, 12,864 original MOV comparisons and
2,340 checked i386 objects. Clang ASan/UBSan and NeverC also pass 3,744 separate
source transport runs plus 504 packed-constant comparisons. The 144 SDK output
differences are explicitly classified as unused LLVMC result copies; 677 other
C/header exports are identical. Physical RAO/AVX-512, complete i386 execution
and the remaining global state environments are not inferred from these counts.


## Protected legacy selector transitions

[Explicit legacy selector execution](x86-legacy-segments.md#explicit-selector-instructions)
now executes MOV Sreg/rm in both directions, PUSH/POP and all five LxS
instructions over bound protected-mode caches and paged RAM. Shared descriptor
rules serve both the i386 concrete transition and x64 continuation lowering.
The executor retains independent code/operand/address/stack sizes, segmented
source addresses, GDT/LDT permissions, ordered accessed writes, coupled
publication and fault/backing distinctions. It returns MOV/POP SS's inhibition
request to the scheduler. This adds the segment-load state transition missing
from the earlier cached-operand work.

The interface deliberately leaves instruction fetch, EIP/RF, persistent
interruptibility and fault/event delivery with the enclosing legacy executor.
It does not complete that dispatcher, task/call gates, real/VM86 state,
software SMM, SGX execution/AEX/EPCM or the other listed machine-environment
contracts. The native compiler interfaces already transport these instructions;
no new builtin, final LLVM release, production SDK pin or gitlink update is
claimed by this transition change.

## Protected legacy instruction and IDT execution

`translate/X86/X86LegacyExecution` now connects the selector transitions to
original-byte CS/paging authentication, EIP/RF completion and persistent
interruptibility. Architectural faults enter 16/32-bit interrupt/trap gates,
including conforming code, ring changes, 16/32-bit TSS stacks, ordered frame
stores, nested exceptions, #DF and shutdown. Software INT to an exception
vector does not acquire that exception's error-code field. Shared event kinds,
error-code sets and exception pairing serve both legacy and IA-32e execution.

This internal execution interface admits the segment instructions plus
the explicitly bound MOV/arithmetic/logic/stack/near-control scalar subset,
full/truncated MUL/IMUL, full-dividend DIV/IDIV, NOP, CLI/STI,
CBW/CWDE/CWD/CDQ, LAHF/SAHF, CLC/STC/CMC/CLD/STD, SETcc/CMOVcc,
BSWAP (dword), XLAT, LEAVE, SHL/SAL/SHR/SAR, ROL/ROR/RCL/RCR,
SHLD/SHRD, BT/BTS/BTR/BTC, BSF/BSR, XCHG/XADD/CMPXCHG/CMPXCHG8B,
AAA/AAS/DAA/DAS/AAM/AAD,
LOOP/LOOPcc/JCXZ/JECXZ, INT/INT3/INTO/INT1,
UD2, protected
16/32-bit IRET/RETF and Intel SEP SYSENTER/SYSEXIT. It is not a general i386
source dispatcher. Protected call gates have the separate far-transfer binding.
Task gates, real/VM86, other unbound debug producers, software SMM and SGX execution/AEX/EPCM
remain separate incomplete contracts. Unsupported input returns an explicit
error. [The execution contract](x86-legacy-segments.md#protected-instruction-and-event-execution)
records the bound processor behavior and native evidence. The global
completion, final LLVM release/pin and submodule-update gates remain open.

The optional [instruction-step debug binding](x86-legacy-segments.md#protected-instruction-step-debug-events)
adds TF and ICEBP causes with explicit DR6/DR7/DEBUGCTL state. It samples entry
TF across POPF/IRET, respects MOV/POP SS suppression, preserves REP progress,
and retains debug status through failed IDT entry and backing resume. Native
checks disable debugger interception and compare real exception frames and
complete state. The additional [execution-breakpoint profile](x86-paged-execution.md#hardware-execution-breakpoints)
shares DR0–DR3 matching and DR6 status with paged x64, including RF/SS inhibition,
coincident single stepping, pending virtual-interrupt priority and accepted
fault continuation. The shared MOV-DR/GD binding adds protected register
access and restart, including explicit saved-RF choices. The shared watchpoint
profile adds data/I/O causes and delayed/event-entry state. Branch stepping
requires the additional branch-watchpoint binding. Task traps require the
[Tasks binding](x86-legacy-segments.md#protected-task-transfers).

[Protected legacy returns](x86-legacy-segments.md#protected-iret-and-far-returns)
now connect IDT entry back to the interrupted code. The explicit return profile
owns same/outer-CPL IRET, RETF and RETF imm16, independent operand and stack
widths, flags, descriptor access ordering, NMI unblocking and restartable faults.
The native oracle covers INT/IRQ/NMI round trips, page-repair/IRET/retry and
descriptor/frame aliasing; shared return rules keep x64 concrete and source
execution consistent. This closes the protected legacy return boundary;
nested-task returns use the separate [Tasks binding](x86-legacy-segments.md#protected-task-transfers).
VM86 returns still require their execution-mode owner.

### Native memory bit strings and protected scans

The LLVM fork exposes `llvm.x86.{bt,bts,btr,btc}.mem{16,32,64}`. NeverC
provides matching `__builtin_ia32_*` APIs and routes Microsoft `_bittest*`
through native IR. Signed register indices retain preceding/following word
selection even for constants; unused results retain the original access and
faults. Machine metadata conservatively aliases unknown memory. Interlocked
compatibility APIs retain their separate native LOCK operations.

LLVM-to-C validates those contracts and emits the new builtins when available;
its stock-compiler fallback keeps the same native instruction. The protected
ordinary-RAM executor separately owns word/dword BT/BTS/BTR/BTC and BSF/BSR,
including complete operand faults and original repair/IRET/retry. LOCK now
requires the additional exclusive-RAM binding described below; REP-prefixed
count instructions remain outside this profile.
Compiler code16 checks use LLVM's 32-bit pointer/stack ABI; compiler runtime
checks cover i386/x64, while NeverC's frontend remains x64-only. None of these
interfaces supplies a complete architectural flag or asynchronous-event API.

[Qualification evidence](evidence/x86-legacy-bits-2026-11-03.json) records the
native comparisons, compiler paths, retained diagnostics and open boundaries.
The global completion and final LLVM release/pin gates remain open.

### Protected exchanges and explicit LOCK execution

The protected scalar owner now executes XCHG, XADD, CMPXCHG and CMPXCHG8B
with original-byte authentication, complete register overlap handling and
restartable operand faults. Failed compares retain the original memory write;
CMPXCHG8B checks all eight bytes and changes only ZF among the flags.
`X86LegacyAtomicProfile::ExclusiveRAM` additionally admits implicit-lock
memory XCHG and the eighteen legal legacy memory LOCK families. It binds one
CPU with exclusive ordinary RAM and excludes competing CPUs, DMA, MMIO and
split-lock/bus-lock trap producers. This is a separate execution contract from
native compiler atomic code generation.

Both LLVM SDK profiles pass their complete P-core paging suite and E-core
scalar suite: 968 successful checks and two explicit LA57 hardware skips.
The new exchange matrices contribute 110,400 original-instruction comparisons
across those four profiles. The accompanying NeverC changes move GC bit-layout
state into each marking instance, keep affinity observations call-local, and
make the global-state audit honor the actual Python build configuration.
All ten previously retained findings are resolved without adding allowlisted
objects; 481 checker controls and 87 compiler/linker/ownership tests pass.
The large GC fixture retains 5,000 live functions, drops 5,000 dead ones and
produces identical serial/parallel executables with the expected native result.

[November 4 evidence](evidence/x86-legacy-exchanges-2026-11-04.json) records
source/tool identities, actual counts, configurations and retained fixture
diagnostics. General i386 source ABI, the remaining scalar/vector/string
families, task/call gates, real/VM86, debug-event production, SMM/SGX state and
exact faulting-walk A/D behavior remain separate completion work. The final
LLVM release, production SDK pin and LLVM gitlink remain gated on that work.

### Protected decimal adjustment and zero-base correction

AAA/AAS/DAA/DAS/AAM/AAD now execute through the original-byte protected scalar
owner. All 256 immediate bases remain distinct; AAM zero delivers #DE while
AAD zero preserves AL and clears AH. Code/operand/address widths do not widen
these implicit byte/word operations. A separate successful-completion flag
image supplies only the documented undefined bits. Defined flags, high
register bits and fault rollback remain owned by the executor.

The ordinary lifter previously changed a zero immediate to one for both
AAM and AAD. Regressions reproduced both incorrect behaviors before the fix.
It now reads the original immediate byte, refuses AAM zero without a fault
continuation, and computes AAD zero correctly. Its six form-specific audits
record exactly the architectural undefined outputs; the same shared rule
supplies the protected execution boundary. This does not introduce a NeverC
i386 frontend or an i386 native compiler intrinsic API.

[November 4 decimal evidence](evidence/x86-legacy-decimal-2026-11-04.json)
records the original CPU matrices, both SDK profiles, lifter regressions and
remaining completion boundaries. The paging matrices pass 1,030 checks with
two explicit LA57 skips; another 152 lifting/audit checks pass. The new decimal
matrices contribute 198,784 original CPU state comparisons. HighC and LLVM-to-C
exports of AAD zero, AAD seventeen and AAM ten run as static ELF32 at O0/O2,
with UBSan trap mode, on both P/E cores. Their 1,572,864 original result
comparisons cover all AX values. Both exporters refuse AAM zero; an original
ELF32 control produces SIGFPE. These source checks use the native fork SDK.
Software SMM, SGX/AEX, task/VM86 state,
general i386 source ABI and the other unqualified environments remain open;
the final LLVM release, SDK pin and LLVM gitlink stay unchanged.

### Exact-width FLAGS and protected stack execution

Protected PUSHF/PUSHFD and POPF/POPFD now use the ordinary-RAM legacy executor,
including independent code/operand/stack widths, original CPL/IOPL checks,
RF/VM snapshot rules, CR4.PVI behavior, old-AC fault priority and restartable
stack faults. Completion updates flags, stack state and interruptibility
together. Newly restored TF takes effect on the following instruction through
the optional instruction-step binding; clearing TF still traps when entry TF
was set.

Word POPF previously widened to POPFD/POPFQ in native LLVM and C output,
incorrectly replacing AC/ID. The LLVM fork now provides native
`llvm.x86.flags.{read,write}.u16` and Clang builtin interfaces; NeverC exposes
the same word builtins. MedLLVM, HighC and LLVMC share one native-width table.
Both C writers prefer the builtin and retain an exact-width GNU fallback for
older compilers, with red-zone-safe temporary stack use. Native compiler ABI
functions and original-state protected execution have separate contracts.

The [FLAGS evidence](evidence/x86-flags-2026-11-04.json) records CPU matrices,
frontend/code-generation checks, unchanged exported-C execution and widened-write
negative controls. The x64 and ELF32 compiler-ABI matrices perform 13,107,200
original word-POPF comparisons on the qualified P/E cores. The separate
protected-state matrices contribute 96,512 FLAGS comparisons, including
privilege and fault state; these counts do not mix ordinary compiler ABI
observations with original-machine arithmetic flags. General i386 source ABI,
data/I/O and other unbound debug producers, task/VM86 state,
software SMM/SGX and the other unqualified environments remain open. This
batch does not advance the final LLVM release, SDK pin or LLVM gitlink.

### Ordered protected stack frames

The protected stack subset also admits PUSHA/PUSHAD, POPA/POPAD and ENTER
through [ordered stack execution](x86-legacy-segments.md#ordered-pusha-popa-and-enter).
It retains partial memory/register effects, exact operand/stack widths, ENTER's
final permission probe and host-backing progress through generated C. Native
POPA reads the discarded SP slot in the bound profile; this is covered by both
fault and hardware-watchpoint comparisons. Ordinary lifting separately fixes
word stack addresses and nested ENTER word-address borrow. See the
[stack evidence](evidence/x86-legacy-stack-2026-11-07.json). This does not close
the other full-machine execution gaps or advance the LLVM release gate.

### Protected bit counts and ADX

Original protected POPCNT/LZCNT/TZCNT/ADCX/ADOX now use the shared scalar
executor and generated C dispatcher. The
[integer-extension contract](x86-legacy-segments.md#protected-integer-extensions)
selects target availability explicitly: absent LZCNT/BMI1 uses BSR/BSF;
absent POPCNT/ADX delivers #UD after fetch. Count undefined flags remain
producer inputs, while CF/ZF and unsigned ADX chains are computed. Operand
faults, guest repair/IRET/retry and data breakpoints compose with their existing
owners. Ordinary lifting and LLVM/NeverC computation support already existed;
the [integer evidence](evidence/x86-legacy-integer-2026-11-07.json) records
both SDKs, CPU core types and post-integration checks. The global state gaps
and LLVM release gate remain open.

### Protected BMI1/BMI2

Original protected ANDN/BEXTR, BLSI/BLSMSK/BLSR, BZHI, MULX, PDEP/PEXT,
RORX and SARX/SHLX/SHRX now use the shared scalar memory boundary and generated
C dispatcher. The [protected BMI contract](x86-legacy-segments.md#protected-bmi1bmi2)
owns explicit target features, dword operands in code16/code32, undefined
flag images, source/destination aliases and faults. Ordinary lifting,
LLVM lowering and NeverC computation support already existed; this adds no
inline-assembly fallback or compiler intrinsic. The
[BMI evidence](evidence/x86-legacy-bmi-2026-11-07.json) records 1,084 passing
checks, including 133,760 original state/debug comparisons across both SDKs
and qualified P/E cores. The other machine-state gaps and LLVM release gate
remain open.

### Protected descriptor queries

Original protected LAR, LSL, VERR and VERW now use the scalar executor and
shared generated-C dispatcher. The [descriptor query contract](x86-legacy-segments.md#protected-descriptor-queries)
owns GDT/LDT visibility, read-only implicit table accesses, exact selector-word
loads and staged GPR/ZF completion. Null, out-of-bounds and invisible selectors
clear ZF; descriptor page/backing failures retain their separate fault/retry
behavior. Queries neither require presence nor set descriptor accessed bits.
LAR's undefined limit nibble requires the explicit `TableImage` CPU profile.

LLVM already lowered these native instructions, but NeverC registered 28
descriptor/machine builtin forms only for x64. Those forms now belong to its
shared i386/x64 registry; seven wide forms remain x64-only. The explicit full
LLVM backend emits i386 machine code directly, without an assembly fallback.
The compiler qualification executes unprivileged queries in real i386 and x64
processes; privileged operations have code-generation coverage.

The [descriptor evidence](evidence/x86-legacy-descriptors-2026-11-07.json)
records 1,154 passing checks and 198,400 original state/debug comparisons
across both SDKs and qualified P/E cores. After dev integration, another 566
checks pass, including the complete kernel-PDB type round-trip and generated
C suites; the paging binaries remain byte-identical. NeverC contributes
10,560 native query comparisons and 252 code-generation form checks.
LDTR/TR loads use the separate system-selector owner below; task switching,
real/VM86 and other unbound system-state domains remain open.
No LLVM implementation change or new release is needed
for this batch; the global release gate remains open and the pin stays r6.

### Protected system selectors

Original SLDT/STR/LLDT/LTR now use the shared protected scalar execution and
generated-C dispatch. The [system-selector contract](x86-legacy-segments.md#protected-system-selectors)
owns CPL/UMIP priority, selector-word accesses, GDT type/presence checks,
LDTR/TR cache publication and the complete-descriptor LTR busy update. The
loaded TR is visible to following event delivery; loading it does not perform
a task switch. Protected LLDT retains its descriptor flag nibble, including
the otherwise unused L bit, without making following instructions reject
their own valid cache state. Native LLVM and NeverC forms already exist.
The [system-selector evidence](evidence/x86-legacy-system-selectors-2026-11-07.json)
records 1,250 passing checks with no skips, including 83,592 original state
comparisons, 2,304 original data-debug comparisons and 48 new generated-C
cases across both SDKs and qualified P/E cores. A descriptor aliasing its own
legacy PTE exposed a stale TR limit: cache publication now uses the busy
operation's updated image, retaining the page-walk dirty bit. The failing
observation and its repaired regressions are both retained.
After the SBF-only dev merge, another 260 SDK/source checks pass and both
paging executables remain byte-identical; those receipts retain their actual
integration commit.
Task switching and the other machine-state domains still gate the final LLVM
release; the production pin remains r6.

### Protected ARPL conditional completion

The protected ordinary-RAM executor now runs original ARPL register and memory
forms through the shared legacy operand grammar. It retains the exact word
width, unrelated register/flag bits and original fault restart state. The
destination is read first; only an actual RPL increase requires a writable
segment and page. ZF is committed after that write succeeds. A false condition
can therefore complete on a read-only operand, while an unreadable operand
still faults before the conditional write check.

The [ARPL evidence](evidence/x86-legacy-arpl-2026-11-04.json) records 100,864
original-instruction comparisons across both SDKs, both paging modes and
qualified P/E cores. It covers all register aliases/RPL pairs, all CPLs,
code/address widths, ignored operand prefixes, segment/page/alignment faults,
exact page-end words and original handler repair/IRET/retry. Native ELF32
read-only page/segment probes independently check conditional access and old
ZF on a failed write. Both complete paging suites pass 814 checks, with two
explicit LA57 hardware skips. The paging binaries remain byte-identical after
the later dev integration, whose FLAGS exports and call-contract checks also pass.
Native LLVM ARPL APIs were already present; this batch
extends original protected-state execution. General i386 source dispatch,
and the other original-state completion boundaries remain open. NeverC's
separate source ABI qualification follows below.

### Native x64 HRESET source

Actual NeverD HRESET exports retain the input EAX control and resumed return
through the x64 native builtin and stock Clang fallback. The controlled witness
decodes HRESET before replacing it with a trap and rejects input corruption.
It does not execute prediction-history reset or establish original fault/event
semantics. Global machine-state completion and the final LLVM release remain
separate.

## Native far CALL/JMP compiler interfaces

NeverC exposes the six x64 far-memory interfaces `lcall16/32/64` and
`ljmp16/32/64`. The suffix is the operand width. These APIs generate real far
instructions without inline assembly or near-branch substitution. Immediate
legacy far transfers remain separate full-LLVM interfaces.

A returning `lcall` takes no C arguments and returns AX/EAX/RAX. The far
entry must obey the platform C callee-saved register contract and restore
CS/SS/exact SP with RETF; call gates must copy zero parameters. Gate frame
width remains independent of the instruction width. LLVM creates a real call
sequence, preserves live values, reserves Win64 outgoing home space and
prevents leaf red-zone allocation. The actual native frame must represent the
generated continuation offset, including narrow direct calls in code64. These
constraints are part of the source interface, not assumptions applied to
arbitrary lifted binaries.

The `ljmp` interfaces take an explicit destination stack and terminate the C
function. A backend terminal keeps the final ESP/RSP assignment adjacent to
the far jump, and its memory target cannot occupy the stack register. The
CPU owns target reads, descriptors, privilege transitions and faults. Other
register values are compiler-selected; this is not an original-image context
restore or asynchronous unwind ABI.

Native target identity and compiler ABI qualification are documented in the
LLVM fork's `llvm/docs/X86NativeFarTransfers.rst` and NeverC's
`tests/neverc/X86/verify_far_transfers.py`. NeverC qualifies x64 source targets. This compiler
interface complements the [protected far-transfer execution
owner](x86-legacy-segments.md#protected-far-transfers). Generic lifting still
refuses far CALL/JMP until a complete machine-state continuation is bound;
these zero-argument source contracts do not justify guessing the original
binary's ABI. Nonzero native gate parameters, task switching and arbitrary
source machine-context transport remain separate work. The final LLVM
release, production SDK pin and submodule update stay gated on global
completion.

The x64 O0/O2 compiler witnesses compare native state, returned ABI values
and rejected value/stack corruptions. These source contracts do not close the
separate original-image context and event domains.

## Protected machine status (2026-11-07)

Protected original-byte execution and generated C now support SMSW, LMSW,
CLTS, CLAC and STAC. LMSW retains PE, reads a fixed word and changes only
MP/EM/TS; CLTS clears TS. CR0 commits before post-instruction debug delivery
and remains unchanged on operand faults or unavailable backing. Dword-register
SMSW requires an explicit FullCR0 choice for its undefined high word.
CLAC/STAC use the bound target SMAP capability, preserve unrelated flags and
deliver #UD for a 66 prefix. The shared fetch owner retains fault priority.

The [qualification evidence](evidence/x86-legacy-machine-status-2026-11-07.json)
records 1,410 passing checks, no failures or skips, across both LLVM SDKs and
qualified P/E cores. New original-instruction coverage comprises 20,880 state
and 1,920 debug comparisons. Generated C runs through Clang/NeverC O0/O2.
After integrating the subsequent HighIR frame-read changes, both SDKs pass
368 additional P-core checks covering the complete generated-C suite, machine
status and ordinary system state; the implementation code hashes are unchanged.
The native LMSW debug case changes TS; the observed KVM interception limit for
changing MP is retained with the failed diagnostic receipts and described in
[the testing contract](testing.md). Fixed software and generated C separately
check the broader CR0 update before data/TF traps and fault atomicity.

## Protected MOV-CR (2026-11-08)

Protected code16/code32 execution and generated C now share MOV-CR handling
for CR0, CR2, CR3 and CR4. Register transfers stay 32-bit despite operand/address
prefixes or the ignored ModRM `mod` field. LOCK and reserved CR indices deliver
#UD before the CPL #GP check. The explicit Intel binding owns supported CR4
features outside the existing paging feature owner and preserves undefined
arithmetic flags. CR0 reserved bits are ignored and ET is fixed; CR3 ignored
bits retain their input values.

Control changes are staged with the core state. Active PAE CR3 writes and the
specified CR0/CR4 changes reload all four hidden PDPTE registers through the
paging owner. A reserved present PDPTE delivers #GP; unavailable physical
backing stops execution. Both retain the previous control bank, and neither
physical table access becomes a linear debug watchpoint. Successful changes
commit before post-instruction #DB delivery and determine the next instruction
fetch and handler translation. Generated C covers a new CR3 mapping, a #GP
handler that repairs the table and retries, and a committed CR3 surviving a
backing stop during debug entry.

The [qualification evidence](evidence/x86-control-registers-2026-11-08.json)
records 1,460 passing checks with no failures or skips across both LLVM
SDKs and qualified P/E cores. New MOV-CR coverage includes
11,096 original-instruction comparisons, including all four hidden PAE
PDPTE registers. Generated C runs through Clang/NeverC O0/O2.
The subsequent HighC frame/typed-pointer overflow and SBF memory-analysis
integration stages add 612 passing generated-C checks across both SDKs. The paging and system-state
executables remain byte-identical to their qualified baselines; their exact
hashes and the unchanged MOV-CR implementation hashes are recorded in the
same evidence.

Full real/VM86/IA-32e mode transfers, task switching, remaining state banks,
software SMM/SGX and unbound asynchronous producers remain open. The final LLVM
release and pin update remain gated; the production SDK remains r6.

## Native x64 VMXOFF status

NeverC exposes `__builtin_ia32_vmxoff_status` on x64. It retains VMfail under
dual-monitor SMM treatment; the older void interfaces retain their ABI.
NeverD uses the status intrinsic when the linked SDK supplies it and exact
assembly otherwise. A same-named unregistered LLVM declaration is rejected.
Both C routes retain the x64 native interfaces across ELF, COFF and Mach-O.
Controlled completions do not establish successful hardware VM entry.

## Native x64 SVM address widths

The shared SVM width contract owns admission for the lifter, intrinsic shapes
and native/assembly plans. NeverC provides the x64 default-address and addr32
interfaces. INVLPGA retains the complete ECX ASID independently of the linear
address; VMLOAD/VMSAVE use physical VMCB addresses. The C renderer requires
exact input widths, effects, fixed registers and code mode. Stopped native
instruction witnesses qualify input transport and the C ABI; selected QEMU
runs separately qualify VMCB/MSR state within that guest.

## Native x64 secure-loader source interfaces

NeverC's `__builtin_ia32_skinit` and `__svm_skinit` use raw EAX input and a
nonreturning native intrinsic on x64. The 32-bit physical operand does not
introduce a 32-bit source target. NeverD's source probes verify the terminal
contract and raw physical input without inventing CPU reset state.

## Native x64 scalar MSR and port source interfaces

Both C routes retain native scalar MSR and port interfaces on x64 across
ELF, COFF and Mach-O. Port operations keep their byte/word/dword data width,
complete selector and partial-register results. Native C qualification checks
live and dead effects, original input transport, ordering and the C ABI at
O0/O2. Controlled completions do not establish successful privileged host I/O.

## Portable x64 system interfaces and CPUID headers

NeverC retains the x64 system builtin capability macros and CPUID headers.
Both C routes select native builtins on supported source targets and keep the
qualified assembly fallback for other compilers. CPUID retains full EAX/ECX
inputs and four output words; source-level data widths remain independent of
the 64-bit target ABI.

## Native x64 translation controls

`__builtin_ia32_tlbsync_control64` retains the full implicit RAX control.
The legacy void TLBSYNC spelling selects zero for CPU-only synchronization.
INVLPGB keeps the complete address/control word, EDX IDs and ECX count,
including the x64 addr32 form. Both C routes qualify these inputs at O0/O2
across ELF, COFF and Mach-O. Software producer ownership, actual hardware TLB
invalidation and asynchronous completion remain separate contracts.

## Proven VMFUNC EPTP-switch source integration (2026-11-09)

VMFUNC with a proven complete EAX=0 now uses
`llvm.x86.vmfunc.eptp.switch` and NeverC's
`__builtin_ia32_vmfunc_eptp_switch` through the shared native plan. Only that
constant leaf argument is removed. ECX retains all 32 bits, including 512,
indices with high bits set and all-ones values; hardware owns invalid-index
VM exits. Partial AX writes do not establish the proof. High RAX bits do not
change an independently proven EAX value. Unknown/nonzero leaves keep the
original two-register instruction transport.

[The Intel SDM, volume 3C, section 26.5.6.3](https://cdrdv2-public.intel.com/774497/326019-sdm-vol-3c.pdf)
specifies that leaf zero selects EPTP switching, preserves registers and flags,
and checks the complete ECX index. The compiler interface keeps unknown memory
effects and supplies no fabricated status. Its C renderer rejects narrowed
operands/effects, speculative or assumed-returning calls and unsupported names.
A dedicated capability macro selects NeverC's native API independently of
other virtualization builtins; stock Clang retains the exact assembly.

The [dated qualification](evidence/x86-vmfunc-source-2026-11-09.json) records
both SDK builds, complete-source comparisons, deliberate corruptions and
existing VMX/SVM regressions. All 35 selected tests pass without skips; the
1,666 unique native/C objects pass 4,998 controlled comparisons and reject
9,426 deliberate corruptions. The unchanged VMX/SVM source matrix additionally
passes 1,776 NeverC compilations. Identical cross-SDK products are counted once.
These are compiler transport and controlled memory-completion checks. They do not qualify successful physical EPT
switching, VM-exit/fault continuation or a new full-machine state domain.
LLVM and NeverC already provide the required native API; neither needs a new
compiler change for this integration. The global release gate remains open,
and the production LLVM r6 pin and gitlink remain unchanged.

## NeverC supported source targets (2026-11-09)

NeverC source compilation is limited to x86-64 and AArch64. The experimental
i386 Linux, Windows and Darwin ABIs, code16/x32 routes, external backend
driver, legacy-only intrinsic entries and associated tests/documentation were
removed in [NeverC ac2335646](https://github.com/NeverSight/NeverC/commit/ac2335646).
Valid x64 narrow operands and address overrides remain. Shared Microsoft C
record-layout and `_BitInt` storage fixes remain for supported targets.

NeverD's NeverC source qualification uses x64 targets only. Its portable
protected-machine dispatcher executes as a 64-bit host program; the simulated
guest mode does not select the host compiler ABI. Stock Clang and the full LLVM
fork retain their separate legacy-code checks. VMX/SVM and SKINIT legacy C
exports compile with Clang and keep their original-byte boundary witnesses;
FLAGS retains both code modes under Clang. Historical evidence records
past compiler configurations and does not define current NeverC support.

Mode/task transitions, software SMM/SGX and unbound asynchronous producers
remain incomplete. The production LLVM release and pin are unchanged.

## Protected legacy MPX execution and branch effects (2026-11-09)

Protected code32 execution now routes BNDCL, BNDCU, BNDCN, BNDMK,
BNDMOV, BNDLDX and BNDSTX through the existing shared MPX owner. A private
legacy adapter connects original segment caches, paged RAM and IDT faults;
no second bounds interpreter is introduced. The explicit
`MpxMemory=WholeOperandRAM` profile covers whole bounds/directory/table
operands in exclusive ordinary RAM, with the original MIB segment, unscaled
index, fault priority and untouched reserved BTE field.

A host backing stop retains fetched bytes, the original CPU and paging
controls, completed directory reads and pending data watchpoints. This fixes
the case where the BTE page walk changes a PTE that also stores the already-read
BDE. Repair and resume use that retained BDE, do not refetch changed code and
do not spend a second instruction-attempt budget. A deliberate control change
exposed a missing continuation check during development; the final owner now
rejects that change before completing the pending instruction.

Original near CALL/RET/JMP and short/near Jcc apply the shared branch rule
only after successful completion, including untaken Jcc and before a debug
trap. F2, BNDPRESERVE and disabled MPX preserve bounds; F3 does not supply BND
preservation. Faults retain the qualified bounds state, and #BR status or an
unknown BNDLDX destination becomes visible before IDT delivery. Generated
`protected-legacy-v1` C uses the same stateful executor, including original
fault handlers and backing continuation. LLVM and NeverC already provide the
native MPX APIs, so this integration does not require another compiler change.

The [dated MPX evidence](evidence/x86-legacy-mpx-2026-11-09.json) binds the
clean integrated source, both SDK builds, compiler identities and all test
reports. Each SDK passes 954 of 955 selected tests; its single remaining skip
requires LA57 on the bound KVM CPU. The original 34 CPU-profile skips per SDK
are retained in the logs and pass after binding the already-qualified P/E-core
choices. All 14 new execution tests and 12 compiled MPX cases pass per SDK.
The portable dispatcher is compiled for the x64 host by Clang and NeverC.
Its guest code32 state is represented explicitly by the shared executor; no
NeverC i386 source target is required. The retained dated evidence describes
the earlier qualification configuration.

After integrating the concurrent SDK function-type update, both source targets
were rebuilt at `f3a03c1f1e` and all 165 source cases per SDK passed again. The
evidence additionally binds the loaded `libneverd.so` hashes. All 256 exported
dispatchers per SDK remained identical, and the three original instruction-test
binaries and their execution sources were unchanged.
The final captured x86 SEH merge was rebuilt at `35d4988e8a`; both complete
source matrices passed again with identical exported inputs and explicit shared
library hashes. Repeated integration runs do not inflate the selected-test count.

This November 9 qualification predates the [code16/VM86 extension](evidence/x86-vm86-returns-mpx-2026-11-10.json).
Its original scope did not qualify physical MPX, code16 MPX operands, 16-bit
address forms, non-flat-DS bounds tables, transactional aborts, MMIO, shared-memory
synchronization or ordinary function-ABI bounds transport. Whole-operand
publication and BNDMOV alignment are explicit software-profile choices. Full
mode/task transitions, remaining original-machine banks/providers, software
SMM/SGX and unbound asynchronous producers remain global gaps. No LLVM
release is declared, and the production r6 pin and LLVM gitlink remain unchanged.

## Protected HLT, persistent waiting and event wake (2026-11-09)

The protected original-byte executor now owns HLT completion and a persistent
halted CPU state. It authenticates the complete instruction before LOCK/CPL
faults, retains the following EIP on success and performs no next fetch while
waiting. Existing IRQ/NMI inhibition and debug completion rules decide wake;
event acceptance clears the halt before IDT entry, including failed or paused
entry. Delivery resume cannot replay the instruction or accept an event twice.
The generated C dispatcher uses the same state and counts only the original
HLT attempt, including when its following code is unselected or unavailable.
See [the halt contract](x86-legacy-segments.md#protected-hlt-and-event-wake).

The integrated local full-SDK build passes 407 distinct execution, event and
generated-source cases, with no skips. The new native HLT matrix performs
344 original-instruction comparisons on each of the Intel P-core and E-core
lanes. Its 8 E-core test replays are not added to the distinct-case count.
All 268 generated dispatch libraries are host x64, using Clang/NeverC at
O0/O2. The pinned r6 SDK was not rerun for this change. Build identities,
commands, reports and the corrected KVM fixture diagnostics are recorded in
[the qualification evidence](evidence/x86-legacy-halt-2026-11-09.json).

Native HLT already has an LLVM intrinsic and NeverC x64 builtin. This change
adds owned software execution and keeps both generated-C compiler lanes on
x64. It adds no NeverC 32-bit target. SMI/INIT/RESET and machine-check wake,
full mode/task transitions, software SMM/SGX and unbound event producers remain
separate completion work. The final LLVM release and production pin are
unchanged.

## Protected task transfers (2026-11-09)

The explicit [OrderedTSS binding](x86-legacy-segments.md#protected-task-transfers)
connects protected task CALL/JMP, GDT/LDT/IDT task gates and NT IRET to one
execution owner. It retains outgoing stores, incoming register/address-space
publication, task/debug causes, fault recovery and host-backing continuation.
Generated host-x64 C uses that owner; NeverC remains a 64-bit source compiler.
The [merged qualification](evidence/x86-legacy-tasks-2026-11-09.json) records
2,402 passing checks across both SDKs and qualified P/E cores. KVM's 28 task
comparisons per SDK/core are software-reference evidence, because KVM emulates
VMX task-switch exits. They do not establish physical task microcode or debug
behavior. VM86 task destinations stop explicitly with retained state; full mode
transitions, software SMM/SGX and unbound event/state owners remain open.

The [Actions runner discovery](evidence/x86-sgx-runner-discovery-2026-11-09.json)
also found no usable SGX1/EPC/device on Ubuntu 24.04 or Intel macOS 15/26. It
executed zero enclave instructions. No final LLVM release, production pin or
LLVM gitlink update is implied by either result.

## Continuous protected/compatibility/code64 execution (2026-11-11)

The [full-width mode owner](x86-mode-execution.md) executes original WRMSR,
MOV-CR, far-JMP and RETFQ instructions through protected32 → compatibility32 →
code64 → compatibility32 → protected32 without host mode rewrites. It shares
control-write validation, retains complete register/descriptor/debug addresses,
uses committed LMA for event frames and authenticates suspended instruction or
event state. Long64 bodies use paged HighC/LLVM-to-C exports compiled by Clang
and NeverC for the x64 host; guest code16/code32 adds no NeverC source target.

At integration `12a6f114ea`, each SDK passes 1,308 primary execution, paging,
source, boundary and SDK cases, with two LA57 hardware skips. Alternate-core
replays add 15 passes and one LA57 skip per SDK, reported separately. The mode
source matrix covers both emitters/compilers at O0/O2; original CPU streams
compare one complete roundtrip and four mode-dependent event frames per core.
The [dated evidence](evidence/x86-mode-execution-2026-11-11.json) records exact
source/binary hashes, reports, identical generated sources across SDKs, isolated
artifact replays and recoverable cleanup of superseded fixtures.

This internal C++ boundary still requires separate integration for external
inputs and other non64 state owners, including task/system selectors, segment
reloads, ports/strings/MPX, legacy returns and call gates. Real/unreal execution,
software SMM/SGX and unbound event producers remain open. The production r6 pin
and LLVM gitlink remain unchanged; no final LLVM release is declared.


## Continuous-mode IRQ/NMI and retained acceptance (2026-11-11)

The [full-width mode owner](x86-mode-execution.md#selected-external-irqnmi)
now accepts explicitly selected IRQ/NMI inputs in protected16/32,
compatibility16/32 and code64. Committed LMA selects the event owner; complete
stack witnesses, NMI blocking, accepted frame effects and frozen options
survive backing repair. Acceptance is reported once, including secondary
faults and zero-budget resumes. Halt wake, terminal shutdown and pending-state
authentication precede further fetch or budget checks. Inhibited or refused
inputs publish no trial bank or paging-control changes.

At integration `b9bcfd819c`, the development SDK and production r6 SDK each
pass 476 primary paged-source, legacy-source, boundary and SDK cases. Another
29 alternate-core replays and five regressions from the latest upstream
runtime-varargs/frame-pointee changes pass per SDK, counted separately; there
are no failures or skips. Original STI/HLT wake and repeated NMI/IRETQ streams
use one initial SREGS write and no host mode or blocker rewrites. Both C
emitters retain identical generated artifacts across SDKs. The
[dated evidence](evidence/x86-mode-interrupts-2026-11-11.json) records exact
source/binary/artifact hashes and the unchanged lower-owner paging baseline.
A subsequent merge at `da61cae5e7` includes upstream type-cache, function-edit
range and MIPS-only Capstone changes. Both SDKs rebuild and pass 154 affected
mode, boundary, SDK, type-context and session checks each, with no failures or
skips; these integration replays have their own exact-source records.

The producer still owns arrival timing and APIC/PIC/CR8 priority arbitration.
Other non64 state-owner integrations, real/unreal execution, software SMM/SGX
and unbound event producers remain open. NeverC remains host x64 only. The
production r6 pin and LLVM gitlink are unchanged; no final LLVM release is
declared.

## Continuous-mode selector transfers and retained faults (2026-11-11)

The [full-width mode owner](x86-mode-execution.md#selector-loads-and-full-caches)
now admits MOV/PUSH/POP segment registers and all five LxS forms in protected
and compatibility code. Complete GDT/LDT addresses, full cache/base replacement,
null FS/GS choices, accessed writes and coupled pointer publication use the
existing segment owner. Its shared journal retains operands, watchpoints and
paid attempts across backing repair; successful-load receipts survive immediate
#DB entry, while a guest fault retires instruction progress before event resume.

Original CPU streams found distinct descriptor-tail error codes on the local
hybrid core types. Both reject a noncanonical eight-byte range before paging;
explicit `SelectorForStart` and `SelectorForRange` bindings preserve the measured
#GP(0)/#GP(selector) distinction without host inference. A high-address #PF
retains full CR2. The same run checks non-CS L/D metadata and null FS/GS base
observability after actual far jumps into code64.

At implementation `ecc5c3c22b`, each SDK passes 1,342 primary cases across full
paged source, paging, legacy source, instruction boundary and SDK suites, with
2 LA57 hardware skips. Alternate-core replay adds 48 mode and 13 control passes
per SDK, with 1 LA57 skip, counted separately. The
[dated evidence](evidence/x86-mode-segments-2026-11-11.json) retains source,
binary, report and artifact hashes, the failing pre-implementation cases,
original fault probes and verified recovery archives. Generated sources use
both emitters and host-x64 Clang/NeverC; NeverC gains no 32-bit target.

This closes the selector-transfer integration unit. Other mode-aware state
owners, real/unreal/VM86 composition, software SMM/SGX and unbound event producers
remain open. Code64 descriptor-tail policy needs its own original-byte evidence.
The production LLVM r6 pin and gitlink remain unchanged; no final LLVM release
is declared.


The [November 16 integration](x86-mode-execution.md#integration-with-current-dev-2026-11-16)
rebuilds and replays 1,058 cases per SDK after merging current dev and repairing
a shared HighIR synthetic-label collision. The upstream LLVM gitlink update is
preserved; the production r6 pin and final-release boundary remain unchanged.


The [code64 segment continuation qualification](x86-paged-execution.md#resuming-a-suspended-segment-transfer)
adds retained MOV/PUSH/POP segment and LFS/LGS/LSS progress through generated C,
direct runtime and full-mode dispatch. Both SDKs pass 524 cases with
1 LA57 skip each; original CPU alias comparisons preserve complete RAM.
This does not close the remaining full-machine qualification gaps or authorize
a final LLVM release.


The [code64 descriptor boundary qualification](x86-paged-execution.md#code64-descriptor-boundary-profiles)
adds explicit target fault-code profiles for selector MOV/POP and LFS/LGS/LSS,
retained through backing suspension and full-mode dispatch. Both SDKs pass
529 tests with 1 LA57 skip each; the new matrix contains 936 original
CPU/generated-state and complete-RAM comparisons per SDK. High-end wrapping and
accessed-update protection checks are included. Return/event descriptor-tail
profiles and remaining full-machine owners stay open; no final LLVM release
or production pin update is claimed.

The [code64 return descriptor qualification](x86-paged-execution.md#code64-return-descriptor-profiles)
adds explicit target tail-fault profiles for IRET and RETF, including all operand
widths, immediate cleanup and return CS/outer SS. Both SDKs pass 535 tests
with 1 LA57 skip each; the new groups contain 2,496 original CPU/generated
state and complete-RAM comparisons per SDK. Return, event and full-mode
continuations preserve the accepted fault choice and charge the instruction
once. Event descriptor-tail qualification and remaining mode/machine owners
remain open. No final LLVM release or production pin update is included.

The [code64 event descriptor qualification](x86-paged-execution.md#code64-event-descriptor-profiles)
adds independent selector/EXT fault profiles for INT/INT3, IRQ and NMI.
Both SDKs pass 543 tests with 1 LA57 skip each. The new groups include
320 original/generated state and complete-RAM comparisons per SDK, plus
retained event, instruction and full-mode bindings. At that checkpoint, the
preserved A=0/read-only CR2 red cases and cross-line KVM internal errors remained
separate unresolved accessed-update work. Remaining mode/machine owners, physical SGX and the final
LLVM release/pin gate are still open. NeverC remains host/source x64.

The [code64 event accessed-update qualification](x86-paged-execution.md#code64-event-accessed-updates)
closes the aligned read-only CR2 and self-PTE cache-image differences. Per SDK,
320 original/generated complete State/RAM comparisons and 32 original write-
watchpoint comparisons agree; ordinary/full-mode/debug continuations retain
completed updates. Both SDKs pass 551 tests with 1 LA57 skip each.
Cross-line/split-lock, further mode/machine owners and physical SGX remain open;
no final LLVM release, production pin or NeverC source-target expansion is included.

## Continuous-mode debug-register transfers (2026-11-16)

The [mode debug-register qualification](x86-mode-execution.md#debug-register-transfers-and-complete-addresses)
closes MOV-DR integration for protected16/32 and compatibility16/32. Explicit
addressed-write receipts clear exactly one full bank's high32 on a completed
write, including unchanged low halves; immediate TF comparisons use the new
bank, and event backing repair preserves the write without replaying it.
Shared GD/DE/CPL/LOCK rules retain their original priority.

At `f95dc84266`, each SDK passes 569 full regression tests with 1 LA57 skip.
The new matrices include 256 raw observations, 256 direct-owner and 128 generated
comparisons per SDK, plus TF, GD and privilege faults. The subsequent native
fixture admission change passes all eight groups per SDK and has a separate
source/binary record; production code is identical. NeverC remains host/source
x64. Ports/strings/MPX, legacy returns, task/system and fast-system transitions,
VM86 composition, software SMM/SGX and physical SGX remain outside this unit.
No final LLVM release or production pin change is declared.

## Continuous-mode machine status (2026-11-16)

The [machine-status binding](x86-mode-execution.md#machine-status-and-paid-operand-progress)
admits LMSW/CLTS through protected16/32 and compatibility16/32 using the existing
CR0 owner. CR0 commits before debug delivery without reloading PDPTEs or
changing other controls. Memory SMSW/LMSW now keep authenticated bytes and their
paid attempt across operand backing stops; success and guest faults retire
that marker before separate event entry.

At `d314e78acf`, both SDKs pass 1398 regression tests each with 2 LA57
skips each, including full paging and both generated-C suites. Each SDK's new
coverage includes 768 raw execution cases, 768 direct-owner comparisons,
96 original/generated cases, 24 original TF/SS cases and 16 fault-priority
cases. Software repair matrices separately check repeated zero-budget progress,
frozen bindings, complete banks and a single completion before suspended #DB.
These KVM observations do not claim physical interception-free LMSW behavior.
A separate test-only follow-up at `c86cda5c49` passes four compiled-source tests
per SDK, totaling 32 generated-C software recovery cases per SDK. It verifies
reconstructed RAM/context, changed bytes and zero-budget completion against an
uninterrupted compiled baseline; production code is unchanged.
NeverC remains host/source x64. Other mode/machine owners, software SMM/SGX,
asynchronous producers and physical SGX remain open; production LLVM stays r6.
