# Xtensa binary analysis

NeverD reads little-endian Xtensa ELF images (`EM_XTENSA`), as ESP32 and
ESP8266 firmware is built, under either of Xtensa's two ABIs. The support is
experimental: an integer subset lifts to LowIR, and both the default
pipeline and `neverd fast-decompile` read it. Native rewriting is not
available.

## Profile

| ABI | Architecture name | Integer arguments and results | Calls |
| --- | --- | --- | --- |
| Windowed | `xtensa` | the caller's `a10`–`a15`, which the callee's `entry` names `a2`–`a7`; result in the caller's `a10`/`a11` | `call8`, `callx8`; `entry` and `retw` in the callee |
| CALL0 | `xtensa-call0` | `a2`–`a7`; result in `a2`/`a3`; the callee keeps `a12`–`a15` | `call0`, `callx0`; `ret` |

The assembler records the ABI in the `.xtensa.info` section: `ABI=0` is the
windowed ABI and `ABI=1` CALL0. Where an image has no such record, as LLVM's
output has none, its function symbols' first instructions decide: a
windowed function starts with `entry`, which CALL0 code never runs. An image
with neither is read as windowed. Any other ABI number is refused, and so is
a record of absolute literals (`USE_ABSOLUTE_LITERALS=1`), which `l32r`
reads through a `LITBASE` the image does not give. The loader accepts the
machine-configuration field and the `XT_INSN` and `XT_LIT` flags of the ELF
header and refuses any other flag, and any big-endian Xtensa file, by name.

An app image of an ESP32, ESP32-S2 or ESP32-S3, the `.bin` file ESP-IDF
flashes, loads as the chip's bootloader loads it: each segment at its
address, as code, constants or data by the chip's memory map, and the entry
the header names. The image is read under the windowed ABI. Its segments,
checksum and SHA-256 digest must hold; `identify` names the chip and the
project and version of the app's description. The app images of the
chips whose cores are RISC-V load the same way, as
[RISC-V and PowerPC](riscv-powerpc.md#esp-app-images) describes; the
ESP8266's images and whole flash dumps are not read as app images.

Instructions are two or three bytes long and start at any byte. The
decoder reads the ESP32 configuration: the core instructions with the
density, windowed, loop, multiply, division, minimum and maximum,
sign-extension, clamp and normalization options.

## What the lifter models

- **Register windows.** A windowed call rotates the window by eight
  registers, so within one function the rotation is a set of copies:
  `entry` sets the caller's `a0`–`a7` aside, where no instruction of the
  callee can name them, gives the callee's `a0`–`a7` the caller's
  `a8`–`a15`, and takes the frame from the caller's stack pointer. `retw`
  gives the callee's `a0`–`a7` back as the caller's `a8`–`a15` and shows the
  caller's own `a0`–`a7` again, so the stack pointer and every register the
  convention keeps are as the caller left them. `call8` and `callx8` write
  the return address to `a8`. `movsp`, which code that allocates on the
  stack uses, is a move. `call4`, `call12` and their indirect forms are
  refused, as is a call or return of the other ABI.
- **Literal pools.** `l32r` reads a word of the pool below the code that
  reads it. In an image that runs where it was linked, a literal that no
  relocation writes and no instruction can change is lifted as the
  constant it holds, as another machine's immediate is.
- **Zero-overhead loops.** `loop`, `loopnez` and `loopgtz` set `LCOUNT` to
  one less than the trip count; `loopnez` and `loopgtz` skip a loop of no
  trips. The last instruction of the loop goes back to the loop's first
  while `LCOUNT` is not zero, counting it down. That instruction must not
  transfer control itself, and two loops must not end at one address; such
  code is refused.
- **Shifts.** `ssr`, `ssl`, `ssa8l` and `ssai` set `SAR`, which `srl`, `sra`,
  `sll` and `src` shift by; `src` shifts the 64 bits of two registers.
  `rsr`, `wsr` and `xsr` read and write `SAR`.
- **Arithmetic.** Multiplication (`mull`, `muluh`, `mulsh`, `mul16u`,
  `mul16s`), division and remainder (`quou`, `quos`, `remu`, `rems`),
  minimum and maximum, `abs`, `neg`, `sext`, `clamps`, `nsa`, `nsau` and the
  conditional moves.
- **Barriers.** `memw` and `extw`, which order memory and external
  effects, and `isync`, `rsync`, `esync`, `dsync` and `excw` become a native
  barrier that C output writes as inline assembly; nothing is dropped.
- **Special and user registers.** `SAR`, `LCOUNT` and `SCOMPARE1` are
  registers of the lifter's own, and `LBEG` and `LEND` are read. Any other
  special register that `rsr`, `wsr` and `xsr` name, the user registers of
  `rur` and `wur`, as the thread pointer, `rsil` and `waiti` become native
  operations by the register's number or the level, which C output writes
  as inline assembly. The Boolean registers as one word, `LITBASE`, MAC16's
  registers, the window's own registers and a write of `LBEG` or `LEND` are
  refused.
- **Atomics.** `s32c1i` compares the word with `SCOMPARE1` and stores where
  they are equal, in one access that orders memory both ways.
- **Floating point.** The single-precision registers `f0`–`f15` take
  arithmetic, `madd.s` and `msub.s` rounded once, moves, the comparisons
  into Boolean registers, loads and stores, and the conversions: `float.s`
  and `ufloat.s` divide by the power of two they name, `round.s`,
  `trunc.s`, `floor.s`, `ceil.s` and `utrunc.s` multiply by it and give the
  processor's results for NaN and values out of range. Arithmetic rounds
  to nearest, as `FCR` starts; a write of `FCR` is kept as written.
- **Booleans.** `b0`–`b15` hold one truth value each: `bt`, `bf`, `andb`,
  `andbc`, `orb`, `orbc`, `xorb`, `any4`, `all4`, `any8`, `all8` and the
  moves on them.

The floating division and square-root steps, the update forms of the
floating loads and stores, MAC16, the other atomics, cache and TLB
instructions, `ill`, `break`, `syscall`, the returns from exceptions and
other privileged instructions are refused by name.

## Routes

The fast route reads a switch's table of addresses; the default route
leaves such a jump unresolved, as it does on the other integer ELF targets.
Under the windowed ABI the rotation copies every argument register, so the
default route's MedIR, and its LLVM C output, take all six; its C output
names those the function reads.

## Tests

`XtensaTests.cpp`, in `NeverDELFIntegerTargetTests`, loads linked windowed
and CALL0 executables through identification, both output routes and LLVM
verification, chooses the ABI from the assembler's record and from the
code, refuses a call of the other ABI, and writes a special register, a
compare-and-swap and a float addition as C. `FastXtensaTests.cpp`, in
`NeverDFastDecompileTests`, covers the window rotation of arguments and
results, calls through literals, loops of two- and three-byte
instructions, immediate branches, zero-overhead loops, words on the stack,
barriers, special registers, `s32c1i` and floating point in the fast route.
`ESPAppImageTests.cpp`, in `NeverDXBEModuleTests`, reads app images the
tests lay out, refuses those that fail a check, and identifies, loads and
reads one in the fast route.

```sh
python3 scripts/build.py build-release --target NeverDELFIntegerTargetTests NeverDFastDecompileTests NeverDXBEModuleTests --parallel 4
ctest --test-dir build-release -R '^(Xtensa|Targets/XtensaTarget|FastXtensa|ESP)' --output-on-failure
```
