# Instruction reference

NeverD carries a local reference that explains what a machine instruction does:
a summary, the operation in a compact notation, the assembler forms, the flags
it reads and writes, practical tips, and worked examples with the machine state
before and after. Every text is written ahead of time in the workbench's 11
interface languages (English, 简体中文, 繁體中文, 日本語, 한국어, Français, Deutsch,
Español, Italiano, Русский, العربية). A lookup reads an embedded table: it calls no
model, opens no file, needs no network and needs no loaded binary.

The same answer reaches every front end, because all of them ask the same
engine function:

| Where | How |
|-------|-----|
| Workbench | Right-click an instruction in the disassembly (or the graph or the list) and choose **Inspect instruction…**, whose first page explains it, or choose **Explain instruction…** in the **Help** menu |
| CLI | `neverd isa --arch=<name> [--lang=<code>] [--json] <mnemonic>...`, and `neverd isa --arch=<name> --list` |
| C API | `neverd_instruction_help_json`, `neverd_instruction_help_list_json` |
| Worker | `instruction_help` (see [the worker protocol](../tools/neverd-worker/PROTOCOL.md)) |

## Workbench

The explanation is the first page of the modeless instruction inspector, which
also shows the instruction's LowIR and MedIR (see
[Inspect one instruction](gui-instruction-navigation.md#inspect-one-instruction));
what each of those operations does is explained by the
[IR reference](ir-reference.md).
It explains the instruction under the cursor of the disassembly view, in the
interface language, and keeps following the cursor while **Follow the selected
instruction** is ticked; clear it to keep one explanation open while you read
on. **Copy** puts the explanation on the clipboard as plain text.
Changing the interface language asks again for the same instruction.

The command is available wherever the cursor is on an instruction, inside a
function or not, for every supported instruction set including EVM and Solana
SBF programs, and needs no analysis to have run. **Help → Explain
instruction…** opens the inspector on this page; **Inspect instruction…**
(Shift+V) opens it on the page you last left it on.

## CLI

```bash
# What jz does, in Simplified Chinese
neverd isa --arch=x86_64 --lang=zh-CN jz

# A prefix is explained next to the instruction it precedes
neverd isa --arch=x86_64 --lang=ja rep movsb

# The reply the workbench and integrators read
neverd isa --arch=aarch64 --json b.eq

# Every documented instruction of an architecture
neverd isa --arch=sbf --lang=fr --list
```

`--arch` names the instruction set as `neverd info` does: `x86_64`, `x86`,
`aarch64`, `arm`, `mips`, `riscv64`, `powerpc`, `evm` and `sbf`, with their
variants (`mips64el`, `riscv32`, `powerpc64le`, ...). The bytecode families
are named `jvm` (also `java`), `dex` (also `dalvik` or `smali`), `python`,
`lua` (Lua 5 register bytecode), `luajit`, `luau`, `luastack` (classic Lua
before 5.0), `wasm` and `cil`. The later CPU families are named `avr`,
`m68k`, `sparc` (also `sparcv9`), `xtensa` (also `xtensa-call0`) and `spu`.
`--lang` takes a code of
the interface languages (`en`, `zh-CN`, `zh-TW`, `ja`, `ko`, `fr`, `de`, `es`,
`it`, `ru`, `ar`); without it the command reads `LC_ALL`, `LC_MESSAGES` and
`LANG`, so `LANG=ja_JP.UTF-8 neverd isa --arch=x86_64 jz` answers in Japanese.
A language the reference lacks is English. The command takes no binary. It exits
with a non-zero status when the mnemonic has no entry, so a script can tell.

## C API

```c
#include "neverd/sdk/NeverDCAPIInstructionHelp.h"

neverd_session_t session = neverd_session_create();
const char *reply =
    neverd_instruction_help_json(session, "x86_64", "jz", "zh-CN");
/* ... parse reply ... */
neverd_free_string(reply);
neverd_session_destroy(session);
```

The reply is a JSON object with `schema_version` 1. `found` says whether the
mnemonic has an entry; when it does not, `reason` is `no_entry`,
`unsupported_architecture` or `data_error`, and `message` says so in the
language. A found reply carries the headings (`labels`), the `family`, the
`prefixes` written before the mnemonic and the `entry`: `mnemonic`, `alias_of`,
`group_name`, `summary`, `operation`, `forms`, `flags`, `tips`, `examples` (each
with `asm`, the machine state `before` and `after`, and a `note`), `see`,
`notes` on how the mnemonic was spelled, and `fallback`, which is true when a
text had no translation and English stood in. An empty architecture means the
loaded binary's.

## How a mnemonic is read

A listing writes mnemonics the way each assembler does, so the engine reads the
spelling, not only the entry names:

| Family | Spellings read |
|--------|----------------|
| x86, x86-64 | `jz`/`je`, `retn`, `movsb` as `movs`, prefix words (`rep`, `lock`, ...), `vpaddd` as the AVX form of `paddd` |
| AArch64 | `b.eq` as `b.cond`, atomics with ordering and size letters (`ldaddalb`) |
| ARM (A32/T32) | `.w`/`.n` qualifiers, condition codes, the `s` suffix (`addseq`) |
| MIPS | the format after the dot (`add.s`, `c.eq.d`) |
| RISC-V | `c.` compressed forms, `.aq`/`.rl` ordering, `fadd.s`/`fadd.d` |
| PowerPC | `.` (record: CR0, CR1 for floating point, CR6 for vector compares), `o` (overflow) and branch hints `+`/`-` |
| EVM | `push1`…`push32`, `dup1`…`dup16`, `swap1`…`swap16`, `log0`…`log4` |
| Solana SBF | exact mnemonics |
| JVM, DEX, CPython, Lua, LuaJIT, Luau, classic Lua, WebAssembly, CIL | the mnemonic a listing prints (`iadd`, `add-int/2addr`, `LOAD_FAST`, `MOVE`, `i32.add`, `ldarg.0`) |
| AVR | the mnemonic a listing prints (`add`, `breq`, `sec`) |
| M68000 | a size suffix is read off the name (`move.b` as `move`) |
| SPARC | a comma suffix is read off the name (`ba,a`, `ba,pn`, `ba,a,pn` as `ba`) |
| Xtensa | the mnemonic a listing prints, including `.n` and `.s` (`add.n`, `add.s`) |
| Cell SPU | interrupt, prefetch and channel-sync suffixes (`bie`, `bid`, `hbrp`, `syncc`) |

A spelling that adds meaning (a condition, an ordering, a vector prefix) is
explained in the reply's `notes`.

## What is documented

The EVM, Solana SBF and bytecode references are complete: every opcode the
engine defines, and every WebAssembly and CIL mnemonic the reference lists,
has an entry. AVR, M68000, SPARC, Xtensa and Cell SPU likewise have an entry
for every listing mnemonic in their inventories (`python3 scripts/isa_help.py
check --complete` compares the tables with those definitions). x86-64, ARM,
RISC-V, MIPS, PowerPC and AArch64 (SVE, SVE2, SME and SME2 included) answer
every name the engine's Capstone prints, apart from the few listed under
[Limits](#limits). An instruction without an entry is answered as
`no_entry`, never guessed.

`python3 scripts/isa_help.py stats` prints what each table holds. An alias is
another spelling of an entry, `Examples` counts every worked example and `Run`
the ones a machine ran (see [The data](#the-data)):

| Family | Entries | Aliases | Examples | Run |
|--------|--------:|--------:|---------:|----:|
| x86, x86-64 | 1,025 | 715 | 736 | 607 |
| AArch64 | 796 | 430 | 617 | 525 |
| ARM (A32/T32) | 472 | 55 | 473 | 440 |
| MIPS | 392 | 778 | 255 | 199 |
| RISC-V | 462 | 876 | 407 | 206 |
| PowerPC | 847 | 579 | 688 | 297 |
| EVM | 89 | 1 | 82 | 82 |
| Solana SBF | 80 | 0 | 84 | 84 |
| JVM | 202 | 0 | 181 | 181 |
| Dalvik / DEX | 224 | 0 | 163 | 163 |
| CPython bytecode | 258 | 0 | 122 | 122 |
| Lua | 89 | 0 | 66 | 66 |
| LuaJIT | 96 | 0 | 63 | 63 |
| Luau | 94 | 0 | 58 | 58 |
| Classic Lua | 203 | 0 | 152 | 152 |
| WebAssembly | 496 | 0 | 426 | 426 |
| CIL | 218 | 0 | 175 | 175 |
| AVR | 110 | 0 | 110 | 110 |
| M68000 | 158 | 0 | 158 | 148 |
| SPARC | 410 | 0 | 410 | 396 |
| Xtensa | 279 | 0 | 279 | 260 |
| Cell SPU | 199 | 0 | 199 | 189 |

### Coverage of real code

Those counts do not say how much real code the tables answer. That was measured
once, by looking up with the engine's own function every mnemonic that Capstone
prints for a sample of code (its text is what a right-click hands to the
reference). The x86-64 and AArch64 rows use the Capstone built from
`third_party/capstone`, the engine's own disassembler; the ARM, MIPS, RISC-V and
PowerPC rows were measured with the `capstone` 5.0.6 Python package, which can
print another spelling for an instruction. The last two columns count
mnemonics; the share in brackets is the share of the sample's instructions they
account for, and an example counts whether or not a machine ran it:

| Family | Instructions | Mnemonics | With an entry | With an example |
|--------|-------------:|----------:|--------------:|----------------:|
| x86-64 | 1,582,131 | 437 | 437 (100%) | 414 (99.98%) |
| AArch64 | 2,483,500 | 410 | 410 (100%) | 369 (99.95%) |
| ARM | 24,268 | 291 | 291 (100%) | 291 (100%) |
| MIPS | 16,131 | 107 | 107 (100%) | 107 (100%) |
| RISC-V | 14,974 | 118 | 118 (100%) | 118 (100%) |
| PowerPC | 13,247 | 168 | 168 (100%) | 168 (100%) |

The x86-64 sample is the code of 16 macOS command-line tools (the `x86_64` and
`x86_64h` slices). The AArch64 sample is the `arm64e` slices of the same tools
and 7 Homebrew libraries. The ARM, MIPS, RISC-V and PowerPC samples are small: a
third of the compiler-rt builtins and a stress file, compiled for A32 and T32
(ARMv7-A with NEON), MIPS32r2 and MIPS64r2 (big-endian), RV32GC and RV64GC, and
PowerPC 32-bit (AltiVec) and 64-bit (POWER8, with VSX). They show that what
compilers emit is covered, and nothing about hand-written assembly, kernels or
rarely used extensions. Instructions Capstone could not decode (132 in the
x86-64 sample, none in AArch64, 1 in ARM) are not counted, and neither are the
13,344 byte sequences in the x86-64 tools that `llvm-objdump` itself finds no
instruction in. Of the 132, 128 are a lone `lock` prefix that `llvm-objdump`
prints on a line of its own. The sampling scripts and the samples are not part
of the repository, so these figures are a measurement to read as such, not
something `check` keeps true.

A sample only shows what that code uses. The whole vocabulary of the decoder was
measured as well, by decoding every possible instruction word with the engine's
Capstone and looking up each mnemonic it prints (the same lookup as above):
every 32-bit word for AArch64, A32, PowerPC (32 and 64-bit, big-endian) and
RISC-V (RV32 and RV64 with the compressed halfwords), the same for every MIPS
release the engine decodes (MIPS I to V, MIPS32 and MIPS64 releases 1, 2, 3, 5
and 6, big-endian), every first halfword and each second halfword that can
follow it for T32, microMIPS (releases 2 and 6) and MIPS16, and for x86-64 a
structured
walk over the prefix, opcode-map (legacy, `0F`, `0F38`, `0F3A`, 3DNow!, VEX,
EVEX, XOP), opcode and ModRM space. A name is a spelling, so ARM counts `addeq`,
`addseq` and `vadd.i8` apart; nearly all of them reach their entry through the
rules above.

The x86-64 walk misses one kind of name: Capstone spells a compare as a
predicate pseudo-op only for the immediates it has a name for (`vcmpgeps`,
`vpcmpnleud`, `vpcomltb`, ...), and the walk fixes the immediate at 0. A second
probe tried every compare opcode with each immediate and found 271 more names,
which the x86-64 row includes.

| Family | Names Capstone prints | With an entry | Without |
|--------|----------------------:|--------------:|--------:|
| x86-64 | 1,882 | 1,880 | 2 |
| AArch64 | 1,527 | 1,527 | 0 |
| ARM (A32/T32) | 6,317 | 6,315 | 2 |
| MIPS | 1,231 | 1,231 | 0 |
| RISC-V | 1,508 | 1,508 | 0 |
| PowerPC | 1,633 | 1,633 | 0 |

The two ARM names are Capstone's own spellings for an undefined encoding
(`__brkdiv0`, `stm<und>`). Every AArch64 name has an entry, the 410 that only
SVE, SVE2, SME and SME2 instructions print included (written offline, checked
afterwards against the Arm instruction pages, and without an example: see
[Limits](#limits)). MVE
(the Armv8.1-M vector extension) is not in the figures at all: this Capstone
build prints none of its mnemonics, so a sweep cannot count them. `check`
does not keep these figures true either; they were taken with tools that are not
part of the repository.

## The data

The reference is data, not code. `resources/isa/common.json` holds the shared
headings, the 25 instruction categories and the notes on mnemonic spellings;
`resources/isa/<family>.json` holds one family's entries. `cmake/NeverDEmbedBytes.cmake`
embeds the files into `libneverd`, so the CLI, the worker and the C API cannot
disagree.

An entry has a `summary` and a list of `tips` (each a text in every language),
an `operation`, the assembler `forms`, the `flags` it reads, writes or leaves
undefined, `see`-also keys and `examples`. An alias is `{"alias": "<entry>"}`.
Examples give the assembly, the machine state before, and the state after:

```json
{
  "asm": "add rax, rbx",
  "before": [["rax", "0x7fffffffffffffff"], ["rbx", "1"]],
  "report": ["rax", "OF"],
  "after": [["rax", "0x8000000000000000"], ["OF", "1"]],
  "note": {"en": "Adding 1 to the largest signed value overflows: OF is set."}
}
```

The `after` of an example is never typed in: `scripts/isa_help.py run --write`
assembles the example (Keystone), runs it and records what it reached. Unicorn
runs the x86-64, AArch64, ARM, MIPS, RISC-V and PowerPC examples. An x86-64
instruction Unicorn does not implement (AVX, FMA, BMI2) and every VEX or EVEX
example run natively, through clang and Rosetta 2 on macOS (`--native` forces
that for all x86-64 examples); small reference evaluators run the EVM, SBF,
bytecode, AVR, M68000, SPARC, Xtensa and Cell SPU examples. `check` fails when a recorded state does not follow the example's
`report`, so an edited example cannot keep a stale result.

Some examples have no state to record: the instruction cannot run in an
emulator (a system call, `cpuid`, a privileged instruction), or the emulator
lacks its extension (most RISC-V extensions, the PowerPC vector unit). They show
the assembly and a note; a result the note states was worked out by hand, and
the note says so in every language. `isa_help.py stats` counts both kinds
(`examples`) and the ones a machine ran (`run`).

```bash
python3 scripts/isa_help.py check --complete   # schema, languages, aliases, opcode completeness
python3 scripts/isa_help.py run --family x86 --write   # re-record the examples (needs unicorn, keystone)
python3 scripts/isa_help.py stats
python3 -m unittest scripts.tests.test_isa_help -v
```

`check` also enforces what keeps a translation honest: the 11 languages are
all present, a text is not left in English, each language is in its own script,
and every register, flag, number and mixed letter-digit word of the English
text reappears in each translation (`{n}` and the other placeholders too).

To add an instruction, add its entry with all 11 texts, run `format`, `run
--write` and `check`. To add a language, add it to
`lib/sdk/capi/InstructionHelpLanguages.def` and the workbench's `Languages.def`
(the validator requires them to agree), then translate every text.

## Limits

- The reference explains instructions; it does not read operands. It shows
  what `jz` does, not whether this `jz` is taken.
- The examples run in an emulator or evaluator, not on every CPU model. Where
  a flag is architecturally undefined the entry lists it as undefined instead
  of showing a value. The AArch64 emulator does not insert
  pointer-authentication codes (`pacdza` leaves its register unchanged), so the
  example of a signing instruction signs and authenticates again (a round trip)
  instead of showing the signature.
- Some examples are worked out by hand because no emulator here runs the
  instruction: they show no recorded state, say so in every language, and
  `check` cannot compare them with a machine. Most of them are PowerPC,
  RISC-V, x86 (AVX-512, TBM, ADX, decimal adjust) and AArch64 (SVE, I8MM)
  examples. Lists of vector elements in those notes start with element 0. The M68000 privileged traps, SPARC reserved encodings and
  privileged returns, and the Xtensa divide/square-root adjustment helpers
  (`divn.s`, `mkdadj.s`, `mksadj.s`) and privileged returns stay in that
  group. Cell SPU `stop`, `stopd`, the halt-if compares, `bisled` and `fi`
  stay there as well.
- Some entries have no example. Many are instructions that cannot run in an
  emulator here: system and virtualization instructions (`wrmsr`, `lgdt`,
  `vmcall`, `tlbi`, `mret`, ...), the AArch64 memory-tagging instructions
  (`addg`, `subg`; Unicorn has no MTE), SHA-NI and AMX on x86 (neither
  Unicorn nor the Rosetta 2 oracle runs them), the RISC-V vector crypto and
  hypervisor extensions, the MIPS DSP and microMIPS extensions, and the
  PowerPC decimal floating-point, transactional-memory and ISA Future
  instructions. The rest are not written yet: AArch64 SM3 and many SVE2, SME
  and SME2 entries, part of the AVX-512, RISC-V vector and MIPS MSA
  extensions, and a few x87 and string-I/O instructions on x86.
  `python3 scripts/isa_help.py stats` shows the entry counts, and
  `neverd isa --arch=<name> <mnemonic>` shows whether an entry has an example.
- The bytecode evaluators run an integer subset of each family, IEEE
  floating-point bits, a small array or table heap, classic-Lua locals, CIL
  arguments, and WebAssembly linear memory and integer and floating-point
  SIMD. Lua `nil` and `false` and Python `None` are shown as 0. An example
  that would need a call, a garbage-collected object or a wider runtime is
  left unwritten, and the entry then has no example. The EVM evaluator takes
  `address`, `caller` and the other context values from the example's input
  state, and one `balance` and `code` stand for every address. The call and
  create opcodes, `blobhash`, `invalid` and `selfdestruct` have no example.
- The native families other than EVM and SBF do not document every
  instruction. The engine answers `no_entry` for what is missing; the counts
  are those of the table in
  [Coverage of real code](#coverage-of-real-code):
  - x86, x86-64 (2 names): `fstpnce` (an undocumented x87 encoding) and
    `rmpchkd`, which could not be checked against a vendor manual. The
    AVX-512, AMX, AMD (3DNow!, XOP, FMA4) and VIA PadLock families all have
    entries now. Instructions this Capstone build does not decode at all are
    outside the figures and have no entry: `serialize`, `xresldtrk`,
    `xsusldtrk`, `rdpru`, `pcommit`, AVX512-BF16, `vp2intersect`, AVX512-FP16
    and AVX-VNNI-INT8. No AVX-512, AMX, 3DNow!, XOP, FMA4 or PadLock entry has
    an example, because neither Unicorn nor Rosetta 2, the machines behind the
    examples, executes those instructions: the decoder confirms their names
    and operand shapes, but no machine confirmed the results the texts
    describe.
  - AArch64 (0 names): every name this Capstone build prints has an entry,
    including the 410 that only SVE, SVE2, SME and SME2 instructions print
    (`ld2b`, `whilege`, `sqshrnb`, `fmopa`, `bf1cvt`, `addha`, `movt`,
    `smopa`, ...), with the Armv9 FP8, LUTI and matrix-multiply forms that act
    on Z registers. None of the 123 entries that closed the vocabulary has an
    example (the examples' runner covers neither SVE nor SME), and a composite
    entry stands for every spelling in its alias list; see defect 9 in the
    maintenance notes. A name that scalar, Advanced SIMD and SVE or SME
    instructions share (`sqadd`, `fcvtn`, `sxtw`) answers with the older
    entry. For 205 of the 248 such names (and for `cmpge` and `stnt1b`, which
    lacked a form) the entry's forms list the SVE and SME shapes next to the
    older ones (including the gather and scatter addressing, the SME2 ZA and
    multi-vector forms, the tile slices and the SVE2.2 zeroing forms), and the
    tips say how those forms differ: predicated, merging or zeroing, per
    128-bit segment, and never setting `FPSR.QC`.

    That SVE and SME wording was written without the Arm manuals and has been
    checked since. The 328 entries the sweeps wrote or extended were read, text
    by text, against the Arm A64 instruction pages (release 2026-03), and what
    an Apple M4 runs (SME and SME2 in streaming mode, vector length 512) was
    executed there. The reading corrected 91 entries, among them the carry
    source of `adclb`, the direction of `whilege`, the flags `ptrues` sets, the
    result order of the packing forms (`fcvt`, `sqrshrn`), the vectors `fmlal`
    updates, the accumulate-or-replace rule of the ZA array forms of `add` and
    `sub`, the odd-element rule of `fcvtx`, and the selection `ftssel` makes.

    A follow-up compared Capstone's operand layouts with the Arm instruction
    pages and assembled 337 new or revised forms with LLVM 22. They include
    scalar `cnt` and min/max, Advanced SIMD FP8 narrowing, SME2 register
    groups and ZA operands, unpredicated `addpt` and `subpt`, and
    pre-indexed `stlr`, and system forms such as `zero {zt0}`. The reference also
    answers six additional Arm spellings: `cpy`, `fcpy`, `fdup`, `mova`, `facle` and `faclt`.
    [Arm A64 instruction set, 2026-03](https://developer.arm.com/documentation/ddi0602/2026-03)

    Further execution checks covered representative non-streaming SVE and
    streaming SME forms in QEMU at vector lengths of 128, 256 and 512 bits.
    They compared register, memory and tile results for gather/scatter, ZA
    slices, FP8 conversion and accumulation, and the newer `/Z` forms.
    The `/Z` forms of `fcvtnt`, `bfcvtnt` and `fcvtxnt` preserve every even
    destination element and clear inactive odd elements. Arm AEMvA Fast
    Models verified grouped BFloat16-to-FP8 `bfcvt` in Streaming SVE mode at
    128, 256, 512, 1024 and 2048 bits, including E4M3 and E5M2 with scaling.
    The first source fills the lower half of the destination, and the second
    source fills the upper half. The same encoding trapped in QEMU 11.2.0-rc3
    and on the Apple M4 Max used for the hardware checks.
    [Arm Architecture FVPs](https://developer.arm.com/Tools%20and%20Software/Fixed%20Virtual%20Platforms/Arm%20Architecture%20FVPs)

    Representatives of 25 additional Arm names were also executed. The six
    `*tmopa` names required local fixes to the emulator's control register
    and indexed control slice. Those 25 names now have entries: `expand`,
    `firstp`, `lastp`, `bfscale`, `pmlal`, `aesemc`, `aesdimc`, and the
    `*mop4*` and `*tmopa` outer products, whose extra spellings are aliases.
    Their examples are worked out by hand, because the AArch64 runner covers
    neither SVE nor SME. Native-speaker review remains open.
  - ARM (2 names): only the spellings for an undefined encoding. MVE, the
    Armv8.1-M vector extension, is not decoded by this Capstone build, so it
    is outside the figures and has no entry (`vctp`, `vpst`, `dlstp`, `letp`
    and the other MVE-only names).
  - MIPS (0 names): every name this Capstone build prints has an entry,
    including the MIPS SIMD architecture (MSA: `ld.b`, `addv.w`, `fadd.d`, ...),
    the DSP extension (`addq.ph`, `dpa.w.ph`, ...), the release 6 branches and
    compares (`bc`, `beqc`, `aui`, `cmp.eq.s`, `sel.s`, `maddf.s`, `mod`), the
    TLB and exception-return instructions (`tlbp`, `tlbr`, `tlbwi`, `eret`,
    `wait`, `ei`, `di`), the EVA, virtualization and multithreading
    instructions, microMIPS (`addu16`, `lwm16`, `jalrs16`, `bc1nezc`) and
    MIPS16. What the engine's decoder does not print is outside the figures and
    has no entry: an instruction that needs a Capstone mode flag the engine
    does not set (the Octeon and nanoMIPS modes). Of the 171 entries that
    closed the vocabulary only `drotr32` and `drotrv` have an example (no
    emulator here runs the MSA, DSP, microMIPS or release 6 instructions), and
    they were written without the manuals; see defect 9 in the maintenance
    notes.
  - RISC-V (0 names): every name this Capstone build prints has an entry,
    including the vector extension (`vsetvli`, `vadd.vv`, `vle8.v`, ...) with
    its crypto and bit-manipulation parts, the hypervisor extension (`hlv.w`,
    `hsv.w`, `hinval.gvma`), `cbo.clean`, `sinval.vma`, `wrs.nto`, `pause` and
    the CORE-V `cv.*` extensions. What the engine's decoder does not print is
    outside the figures and has no entry: the CORE-V hardware-loop
    instructions (`cv.setup`, `cv.starti`, ...) and `cv.elw`, and every
    instruction that needs a mode flag the engine does not set (T-Head,
    SiFive and Ventana vendor extensions, Zcmp, Zcmt, `Zfinx`, RV32E).
    The vector, crypto, hypervisor, cache-block and CORE-V entries still
    need runnable examples. A manual check clarified immediate handling in
    `vaeskf1.vi`, `vaeskf2.vi` and `vsm4k.vi`, result width in `vwsll`,
    and shift and rounding rules in `vnclip` and `vssr*`. The maintenance
    notes track the rest of the semantic review.
    [RISC-V vector specification](https://docs.riscv.org/reference/isa/v20250508/unpriv/v-st-ext.html)
    [RISC-V vector cryptography specification](https://docs.riscv.org/reference/isa/v20250508/unpriv/vector-crypto.html)
  - PowerPC (0 names): every name this Capstone build prints has an entry,
    including the whole of AltiVec/VMX (`vcmpgtfp`, `vpkpx`, `vsldbi`,
    `vcipher`) and VSX (`xvadddp`, `xxperm`, the quad-precision `xsaddqp`),
    the decimal floating-point and BCD instructions (`dadd`, `bcdadd.`),
    transactional memory (`tbegin.`), the embedded and server system and cache
    instructions (`tlbsx`, `slbmte`, `dcbfep`, `wait`, `paste.`), the Power ISA
    3.0 and 3.1 additions (`setb`, `brd`, `hashst`) and the Dense Math
    instructions of the unpublished ISA Future extension (`dmxor`). What the
    engine's decoder does not print is outside the figures and has no entry:
    the engine sets none of the QPX, SPE, Book-E or paired-single modes, so the
    Book-E instructions (`rfci`, `tlbivax`, `tlbre`, `tlbwe`, ...) are not
    decoded, and this Capstone build prints none of the matrix-multiply-assist
    instructions (`xvf32ger`, `xxmfacc`). None of the 293 entries that closed
    the vocabulary has an example, and they were written without the manuals;
    see defect 9 in the maintenance notes.
- The reference needs the architecture to be named or a binary loaded. It does
  not guess an architecture from a mnemonic.

The known defects and the open work are kept with the maintenance guide in
[the instruction reference skill](../.agents/skills/neverd-instruction-reference/references/state.md).
