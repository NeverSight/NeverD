# AVR binary analysis

NeverD reads linked little-endian AVR ELF executables (`EM_AVR`), as
avr-gcc and Clang build them for 8-bit AVR microcontrollers. The support is
experimental: the integer instruction set lifts to LowIR, the default
pipeline writes C and LLVM IR, and `neverd fast-decompile` reads it too.
Native rewriting is not available.

## Profile

| Item | What NeverD reads |
| --- | --- |
| Cores | `avr2`, `avr25`, `avr3`, `avr31`, `avr35`, `avr4`, `avr5`, `avr51` and `avr6`, from the ELF header's flags |
| Program memory | flash at the byte addresses the ELF file gives; jumps and calls count words |
| Data memory | data address `a` at image address `0x800000 + a`, as the GNU linker places it |
| Registers | `r0`–`r31` as 16 pairs `r1:r0` … `r31:r30`, each byte its own view; `X`, `Y` and `Z` are `r27:r26`, `r29:r28` and `r31:r30` |
| Arguments | avr-gcc's: from `r25` down, each starting at an even register, then the stack past the return address |
| Results | `r24`, `r25:r24`, or `r25`–`r22` for 32 bits |
| Kept by a call | `r2`–`r17`, `r28` and `r29`; `r1` holds zero |

The core decides which instructions decode: `avr2` has no `movw`, `mul`,
`jmp` or `call`, `avr4` and up multiply, and `avr6`'s calls push a
three-byte return address and reach through `EIND`. The `avr1` core, the
reduced (`avrtiny`) and XMEGA cores, a header that names no core and AVR
object files are refused by name: an object file is read once linked, as
NeverD does not apply its relocations.

The stack pointer is a register holding the image address of the last byte
pushed, one above the free byte the processor's stack pointer names, so a
function starts with its return address there, as on other machines. A
caller leaves the arguments past the registers from its stack pointer up;
the callee finds them past the return address, two bytes up, or three on
`avr6`, whose calls push a three-byte return address. A variadic function
takes all its arguments that way. `SREG`'s eight bits are flags of their
own; `in` and `out` of `SREG`, `SPL`, `SPH`, `RAMPZ` and `EIND` reach them,
and any other I/O address is memory. A load or store of a data address
below `0x20`, where the registers themselves lie, is refused.

A function starts with `r1` zero, as avr-gcc's convention keeps it, but for
an interrupt handler, one that returns with `reti` or that avr-gcc names
`__vector_N`. A handler starts with whatever `r1` held where it
interrupted, and clears it itself; it keeps every register of the code it
interrupts, so each register it pushes is a save, and it takes no
arguments and returns nothing.

## What the lifter models

- **Register pairs.** Code does a pair's 16-bit arithmetic a byte at a
  time: `add` and `adc`, `sub` and `sbc`, `cp` and `cpc`, `subi` and `sbci`,
  `cpi` and `cpc`, `lsl` and `rol`, `lsr`, `asr` or `ror` and `ror`, two
  `mov` or `ldi`, two loads low byte first or two stores high byte first,
  through `lds` and `sts`, `ldd` and `std`, a stepped pointer, or `in` and
  `out`. Where the two instructions lie in one block, so that nothing
  enters between them, they lift as the one 16-bit operation, with the flags
  as the second leaves them. Elsewhere each byte is its own operation.
- **The stack pointer.** `in` of `SPL` and `SPH` takes its data address
  into a pair; writing `SPH` and `SPL` back, with `SREG` restored between
  them as code that moves the stack pointer with interrupts off does, is
  one write. A data address taken from the stack pointer and moved by a
  constant reaches the stack pointer's own image address moved alike, so a
  frame that code reaches through `Y` is the function's frame.
- **Flags.** Every instruction sets `C`, `Z`, `N`, `V`, `S` and `H` as
  Microchip's AVR Instruction Set Manual gives them. A subtraction or
  comparison sets them as the comparisons of its operands it equals, and
  one with carry keeps `Z` set only where every byte was zero.
- **Skips.** `cpse`, `sbrc`, `sbrs`, `sbic` and `sbis` branch over the next
  instruction, one word or two.
- **Program memory.** `lpm` and `elpm` read flash through `Z`, `elpm` with
  `RAMPZ` above it; `ijmp`, `icall`, `eijmp` and `eicall` go to the word
  `Z` (and `EIND`) names.
- **Native operations.** `sleep`, `wdr` and `break` become native
  operations, which C output writes as inline assembly.

`spm`, `des`, the XMEGA's `xch`, `las`, `lac` and `lat`, and the pointer
forms the manual leaves undefined, which load or store a byte of the
pointer they step, are refused.

## Routes

Both routes read a register pair's byte instructions as one 16-bit
operation where nothing enters between them, from the same lifting
(`avr::liftRun`): the default route once the CFG builder's blocks are final,
the fast route with each round's graph, where a jump a later round finds
into such a pair leaves the function out and says why. Both take an
interrupt handler by the same test (`avr::interruptHandler`): the default
route writes it keeping every register, and the fast route leaves it out
and says so.

The fast route reads the pairs as two-byte cells and takes r1 as zero where
a function starts. It returns a 32-bit value in r25:r24 above r23:r22 where
a caller reads r23:r22 after the call. A push of r8–r17, which carry
arguments and which a function keeps for its caller, is no read of an
argument where nothing reads it back but the pop that puts the register
back; nor is a write of one byte of a pair that keeps the other, unread. It
reads the low 16 bits of a frame address, moved back into the data space,
as the frame address, so that Y names the frame. Arguments on the stack lie
two bytes each above the two or three bytes of the return address.

## Limits

- A 32-bit result is read as one where a caller reads its low pair
  `r23:r22` after the call, as one that narrows a `long` result does: the
  callee returns both pairs, `r25:r24` the high one, and the call gives the
  caller the 32-bit value. A function whose callers are not in the image
  returns its high pair alone. A 32-bit argument is two parameters.
- A variadic function, which takes all its arguments on the stack, is read
  as one that takes the argument registers first: its C names the stack
  arguments it reads but not its variadic ones, each in its place past the
  nine register pairs. A call passes for those pairs what the registers
  hold there, or zero; the caller takes none of them as a parameter.
- A data address reached through a pointer prints as the image address it
  is, `0x800000` past the pointer, and an I/O register by its image address.
- The LLVM C route (`--llvm`) refuses a function that reaches memory through
  such a pointer or an I/O register's address, which it cannot yet place;
  the default C route and `neverd lift` write it.
- Both routes place stack arguments as GCC does. Clang's code for the cores
  with a 22-bit program counter reads them one byte lower; its functions
  then read slots beside the parameters their headings name.
- The fast route names no stack argument of a function that takes the
  address of one, as a variadic function's `va_list` does: its C reads them
  as slots of the frame its caller passed.

## Tests

`AVRTests.cpp`, in `NeverDELFIntegerTargetTests`, checks the decoder
against LLVM's names for the instruction words on each core, the skips,
the loader's cores and refusals, each instruction's flags against the
manual's equations, the pair operations against their instructions lifted
alone, the stack frame, stack arguments, 32-bit results and interrupt
handlers, and writes functions of linked AVR executables as C.
`FastAVRTests.cpp`, in `NeverDFastDecompileTests`, covers the fast route:
a pair's addition, a comparison against r1, a pair's loads, a 32-bit
result, an interrupt handler left out, a comparison of pairs before a
branch, registers saved a byte at a time, and an argument read through Y.

```sh
python3 scripts/build.py build-release --target NeverDELFIntegerTargetTests NeverDFastDecompileTests --parallel 4
ctest --test-dir build-release -R '^(AVR|FastAVR)' --output-on-failure
```
