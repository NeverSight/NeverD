# Writing and running examples

An example holds `asm`, `before` (the state going in), `report` (the names to
read back), `after` (recorded by a run, never typed), a `note` in all 11
languages, and for some families a `mode`. `scripts/isa_help.py run` assembles
the `asm`, loads `before`, executes, reads the `report` names and compares them
with `after`; `--write` records them. `check` fails when `after` does not follow
`report`, so an edited example cannot keep a stale result.

## Writing the state

- A pair is `[name, "value"]`. The value is a string Python's `int(text, 0)`
  reads: `0x...` or decimal.
- Memory is named `[0x1000]`. In `before`, the number of hex digits of the value
  is the number of bytes written (`"0x00000001"` writes four). In `report`,
  `[0x1000]:4` reads four bytes; without a width it reads eight.
- Memory is little-endian, except PowerPC, EVM, M68000, SPARC and Cell SPU memory, which is big-endian.
- Registers are recorded as `0x` hex, flags as `0` or `1`, vector registers
  zero-padded to their width.
- The data page is 0x1000 to 0x10fff, the code starts at 0x401000 and the stack
  pointer at 0x8000. Use the data page for memory operands. The native x86
  oracle moves that page for you.
- A pair name appears once per list. `report` lists what the note talks
  about, and `after` repeats those names in that order.
- A note that works a result writes it in symbols (`10 + 5 = 15`). The same
  expression is shared by all 11 notes, and `check` rejects three or more
  lower-case English words in a row in the notes of the languages written in
  Chinese, Japanese, Korean, Cyrillic or Arabic script.
- An example that cannot run has no `report`. Its note says so in every
  language when it states a result. Every entry has at least one example.
  In such notes a list of vector elements starts with element 0, a stack
  `[a, b]` has `b` on top, and any assumption about a callee or outside state
  is written in the note.

## Names and modes by family

| Family | Names in `before` and `report` | `mode` | Runs on |
| --- | --- | --- | --- |
| x86, x86-64 | `rax`, `eax`, `al`, ..., `xmm0`-`xmm15`, `ymm0`-`ymm15`, `mm0`-`mm7`; flags `CF PF AF ZF SF DF OF` | none (64-bit) | Keystone and Unicorn; VEX and EVEX examples and instructions Unicorn rejects on the native oracle |
| AArch64 | `x0`-`x30`, `w0`-`w30`, `sp`, `v0`-`v31` (and the `q d s h b` views); flags `N Z C V`; `fp`, `lr` | none | `llvm-mc` and Unicorn's `max` CPU model |
| ARM | `r0`-`r12`, `sp`, `lr`, `s0`-`s31`, `d0`-`d31`, `q0`-`q15`; flags `N Z C V Q`; `ge` | `thumb` for T32, none for A32 | `llvm-mc` (`armv7a`, `thumbv7a`, then `armv8a`) and Unicorn's `max` model |
| MIPS | o32 names `$t0`, `$a0`, `$f0`, `hi`, `lo` | `mips64` for MIPS64r2, none for MIPS32r2 | `llvm-mc`, little-endian, `.set noreorder`: write the delay slot into the example |
| RISC-V | `a0`, `t0`, `ft0`, `fa0`, `fflags`, `frm`, `fcsr` | `rv32` for RV32GC, none for RV64GC | `llvm-mc` with `+m,+a,+f,+d,+c` |
| PowerPC | `r0`-`r31`, `f0`-`f31`, `cr0`-`cr7` (four bits LT GT EQ SO), `lr`, `ctr`, XER flags `so ov ca` | none | 32-bit, big-endian; no AltiVec, VSX or 64-bit instructions |
| EVM | `stack[i]` (0 is the top), `[addr]:w`, `storage[key]`, `transient[key]`, `calldata`, `returndata`, `code`, `balance`, `address`, `caller` and the other context names | none | the evaluator in `isa_help.py`; no calls or contract creation |
| Solana SBF | `r0`-`r10`, `[addr]:w` | `v0` to `v4`; `v1` when absent; `v2` for the SIMD-0173/0174 instructions, `v3` and `v4` for static calls and the 32-bit jumps | the evaluator in `isa_help.py`; no syscalls; `callx` takes a byte address with the code at 0 and 8 bytes per instruction |
| JVM, CPython, classic Lua, WebAssembly, CIL | `stack[i]` (0 is the top); JVM, CPython, classic Lua and CIL also `local[i]`; CIL also `arg[i]`; classic Lua also `k0`…; WebAssembly also `local0`…, `global0`… and `[addr]` | none | the evaluators in `isa_help_bytecode.py`; integer subset, IEEE floating-point bits, a small array or table heap, and WASM linear memory and integer and floating-point SIMD |
| Dalvik / DEX | `v0`-`v15` | none | the evaluator in `isa_help_bytecode.py`; integer subset and IEEE floating-point bits |
| Lua, LuaJIT, Luau | `r0`-`r15`, constants `k0`… | none | the evaluators in `isa_help_bytecode.py`; integer subset and a small table heap; `nil` and `false` read back as 0 |
| AVR | `r0`-`r31`, `sp`; flags `C Z N V S H T I`; memory `[0x1000]` | none | the evaluator in `isa_help_cpu_run.py` and `isa_help_cpu_more.py`; little-endian |
| M68000 | `d0`-`d7`, `a0`-`a7`; flags `C V Z N X`; `vbr`, `sr` | none | the same CPU evaluators; big-endian; privileged traps stay hand-worked |
| SPARC | `g0`-`g7`, `o0`-`o7`, `l0`-`l7`, `i0`-`i7`, `f0`-`f31`, `y`, `fcc`, `gsr`, `asr18`; flags `N Z V C` | none | the same CPU evaluators; 32-bit integer view, big-endian; write the delay slot; `,a` annuls it; reserved encodings and privileged returns stay hand-worked |
| Xtensa | `a0`-`a15`, `f0`-`f15`, `b0`-`b15`, `m0`-`m3`, `sar`, `acc`, `scompare1`, `gpio_out`, `gpio_in`, `fcr`, `fsr`, `ps` | none | the same CPU evaluators; little-endian ESP32 byte order; `divn.s`/`mkdadj.s`/`mksadj.s` and privileged returns stay hand-worked |
| Cell SPU | `r0`-`r127`, channels `ch0`-`ch127` and `chcnt0`-`chcnt127`, special registers `sp0`-`sp127`, `fpscr`, `srr0`; memory `[0x1000]` | none | the evaluator in `isa_help_spu_run.py`; 128-bit registers, big-endian; listing names `$n`; halt, `bisled` and `fi` stay hand-worked |

An SBF instruction outside its version fails the run with a message that names
the mode to give (`... exists only in SBF v2: give the example mode "v2"`).

## How long a run goes

x86 runs as many instructions as the example assembles, except when it contains
`rep`, `repe`, `repz`, `repne`, `repnz` or a `loop` form, which run to the end
of the code. Every other family runs to the end of the code and stops after 4096
instructions, so a loop that never ends is an error, not a hang. A branch to a
label of the example works: the families with PC-relative branches assemble an
object file so the target resolves.

## What each oracle cannot do

- Unicorn is QEMU 5. It has no AVX, FMA, BMI2 or AVX-512, and it decodes some
  VEX instructions as their legacy SSE forms without an error (`vzeroupper`
  does nothing). Every VEX or EVEX example therefore runs on the native oracle.
- The native x86-64 oracle needs macOS, `clang` and, on Apple silicon, Rosetta 2
  (`softwareupdate --install-rosetta`). Rosetta 2 runs AVX2, FMA and BMI.
  AVX-512, SHA-NI and GFNI have no oracle here, so no recorded x86 example uses
  them. x87 registers cannot be reported; an x87 example reports through memory
  or `ax`. Unicorn computes `insertq` wrongly, so that example is hand-worked. `run --native` forces every x86 example onto
  the oracle; a sweep that did so on one macOS 15 machine errored on `call`,
  `repe cmpsb` and `enter` and once hung, leaving Rosetta processes that only a
  reboot removes. Use `--native` with `--entry`, under a timeout.
- AArch64: Unicorn's model has no pointer-authentication keys, so a signing
  instruction's example signs and authenticates again. SVE, SME, MTE, BFloat16
  and the Armv8.6 matrix instructions do not run.
- MIPS: no DSP, MSA, microMIPS or release 6.
- RISC-V: no vector or bit-manipulation extension.
- PowerPC: XER's carry and overflow bits live outside the register Unicorn lets
  a script read, so the runner sets and reads them with `mtxer` and `mfxer`.
- EVM: stack, arithmetic, comparison, bit, memory, storage and hashing opcodes
  run. Context opcodes read the value `before` gives them, and one `balance`
  and `code` describe every address. `blockhash` runs only for the current or
  a later block, where it returns 0. The call and create opcodes, `blobhash`
  and `selfdestruct` are not modelled.
