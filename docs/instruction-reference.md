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
variants (`mips64el`, `riscv32`, `powerpc64le`, ...). `--lang` takes a code of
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
| PowerPC | `.` (record), `o` (overflow) and branch hints `+`/`-` |
| EVM | `push1`…`push32`, `dup1`…`dup16`, `swap1`…`swap16`, `log0`…`log4` |
| Solana SBF | exact mnemonics |

A spelling that adds meaning (a condition, an ordering, a vector prefix) is
explained in the reply's `notes`.

## What is documented

The EVM and Solana SBF references are complete: every opcode the engine defines
has an entry (`python3 scripts/isa_help.py check --complete` compares the table
with the engine's own opcode definitions). The other families document the
instructions that code actually uses, chosen by how often they occur in real
code, with every alias of a documented form; an instruction without an entry is
answered as `no_entry`, never guessed.

`python3 scripts/isa_help.py stats` prints what each table holds. An alias is
another spelling of an entry, `Examples` counts every worked example and `Run`
the ones a machine ran (see [The data](#the-data)):

| Family | Entries | Aliases | Examples | Run |
|--------|--------:|--------:|---------:|----:|
| x86, x86-64 | 841 | 126 | 546 | 531 |
| AArch64 | 548 | 7 | 501 | 494 |
| ARM (A32/T32) | 328 | 42 | 369 | 354 |
| MIPS | 221 | 0 | 214 | 193 |
| RISC-V | 330 | 0 | 347 | 206 |
| PowerPC | 554 | 35 | 655 | 297 |
| EVM | 89 | 1 | 40 | 40 |
| Solana SBF | 80 | 0 | 83 | 83 |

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
that for all x86-64 examples); small reference evaluators run the EVM and SBF
examples. `check` fails when a recorded state does not follow the example's
`report`, so an edited example cannot keep a stale result.

Some examples have no state to record: the instruction cannot run in an
emulator (a system call, `cpuid`, a privileged instruction), or the emulator
lacks its extension (most RISC-V extensions, the PowerPC vector unit). They show
the assembly and a note; a result the note states was worked out by hand, and
the note says so in every language. `isa_help.py stats` counts both kinds
(`examples`) and the ones a machine ran (`run`).

```bash
python3 scripts/isa_help.py check --complete   # schema, languages, aliases, EVM/SBF completeness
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
  `check` cannot compare them with a machine. Most of them are PowerPC and
  RISC-V examples.
- Some entries have no example. Many are instructions that cannot run in an
  emulator here: system and virtualization instructions (`wrmsr`, `lgdt`,
  `vmcall`, `tlbi`, `mret`, ...), the AArch64 memory-tagging instructions
  (`addg`, `subg`; Unicorn has no MTE), the 32-bit-only decimal-adjust
  instructions of x86 (`aaa`, `daa`, ...), SHA-NI and GFNI on x86 (neither
  Unicorn nor the Rosetta 2 oracle runs them), and the EVM opcodes that need a
  chain state. The rest are not written yet: AArch64 SM3, SM4, I8MM and most of
  SVE, and a few x87 and string-I/O instructions on x86.
  `python3 scripts/isa_help.py stats` shows the entry counts, and
  `neverd isa --arch=<name> <mnemonic>` shows whether an entry has an example.
- Families other than EVM and SBF do not document every instruction. The engine
  answers `no_entry` for what is missing, which includes (found by probing, not
  only from the sample):
  - x86, x86-64: most AVX-512 instructions (the opmask `k` instructions,
    `vpternlogd` and the gathers have entries; the permutes, compress and
    expand, `vpopcnt`, `vpconflict`, `vscalef`/`vgetexp`-style arithmetic,
    down-converting moves, scatters and the BF16, VNNI, IFMA and VBMI
    extensions do not), AMX, SGX, MPX, and the AMD and legacy sets 3DNow!, XOP,
    TBM and SSE4a.
  - AArch64: of the 1,421 instruction names Capstone prints, 808 have no entry.
    Most are SVE, SVE2 and SME instructions. The others include the memory copy
    and set instructions (120 spellings: `cpyfp`, `setp`, ...), the
    read-check-write atomics (`rcwcas`, ...), the memory-tagging instructions
    other than `addg` and `subg` (`irg`, `stg`, `ldg`, ...), the unprivileged
    loads and stores (`ldtr`, `sttr`), `ldapur` and `stlur`, the 128-bit
    atomics (`swpp`, `ldsetp`), transactional memory (`tstart`, `tcommit`),
    `fjcvtzs`, `sb` and `eretaa`.
  - MIPS: the TLB instructions (`tlbp`, `tlbr`, `tlbwi`), `eret`, `wait` and the
    R6 compare and select forms (`cmp.eq.s`, `sel.s`, `maddf.s`).
  - RISC-V: the vector extension, the hypervisor extension (`hlv.w`, `hsv.w`),
    `cbo.clean` and `sinval.vma`.
  - PowerPC: newer Power ISA additions such as `setb`.
- The reference needs the architecture to be named or a binary loaded. It does
  not guess an architecture from a mnemonic.

The known defects and the open work are kept with the maintenance guide in
[the instruction reference skill](../.agents/skills/neverd-instruction-reference/references/state.md).
