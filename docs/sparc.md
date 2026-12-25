# SPARC binary analysis

NeverD reads SPARC ELF images: 32-bit SPARC V8 and V8+ code (`EM_SPARC`,
`EM_SPARC32PLUS`) and 64-bit SPARC V9 code (`EM_SPARCV9`), big-endian. The
support is experimental: an integer subset lifts to LowIR, and both the
default pipeline and `neverd fast-decompile` read it. Native rewriting is
not available.

## Profile

| ELF machine | Class | Integer arguments and results | Encoding |
| --- | --- | --- | --- |
| `EM_SPARC`, `EM_SPARC32PLUS` | ELF32 | `%o0`–`%o5`, then words from `%sp + 92`; word result in `%o0`, double-word result in `%o0`/`%o1`, high word first | V8 integer instructions and the V9 ones a V8+ processor runs in 32-bit code |
| `EM_SPARCV9` | ELF64 | `%o0`–`%o5`, then doublewords from `%sp + 2047 + 176`; result in `%o0` | V9 integer instructions |

The stack-argument window starts from the physical stack top, not the
biased register. A load of just the ninth word still places that input
after the six register positions and two preceding stack words.

The loader accepts the memory-model and processor-extension flags of the
SPARC ABI (`EF_SPARCV9_TSO`, `PSO`, `RMO`, `EF_SPARC_32PLUS`, `SUN_US1`,
`HAL_R1`, `SUN_US3`) and refuses any other flag, and any little-endian
SPARC file, by name. A relocatable object whose allocated sections still
carry relocations is refused as well: link it first.
The SPARC V9 architecture manual and the SPARC Compliance Definition 2.4.1,
which covers both ABIs, are among SPARC International's
[technical documents](https://sparc.org/technical-documents/).

On V9, the 16-byte alignment applies to `%sp + 2047`. The register itself
is 1 modulo 16, including at process entry. Machine displacements and the
first stack argument stay register-relative. The synthetic frame in both C
routes can omit the bias when every memory operation fits in the private
allocation. Compute the biased register as an integer, not a pointer before
the array. An unknown access, a call or an access outside the private bytes
keeps register-relative storage with the correct residue. Otherwise selecting
the last byte of a word by setting two address bits can read the first byte
instead on a big-endian target.

## What the lifter models

- **Delay slots.** Every transfer runs the instruction after it first. A
  call writes its own address to `%o7` before its slot runs; a jump reads
  its destination before. An annulled conditional branch runs its slot
  only where it is taken, and an annulled `ba` or `bn` never does. An
  instruction in a delay slot that transfers control is refused.
- **Register windows.** `save` and `restore` copy the outgoing registers
  of one window to the incoming registers of the other: `save` computes
  its sum in the caller's window and writes it in the callee's, `restore`
  the other way round. V9's `return` goes back to the caller's window
  before its delay slot runs, so the slot writes the caller's registers.
  The convention keeps `%l0`–`%l7` and `%i0`–`%i7` across calls. A call
  whose delay slot is `restore` enters its callee in the caller's window,
  so the callee returns for the function: it is lifted as a tail jump.
  The window transfer alone does not make all six argument registers
  parameters. In a leaf, track the incoming bytes through the moves,
  including a value that reaches a result register in the delay slot.
  Reading only `%i5` still requires the five earlier argument positions.
- **Condition codes.** `icc`, and on SPARC64 `xcc`, hold N, Z, V and C as
  separate truth values, so a comparison and the branch that tests it read
  as one condition. `addx` and `subx` carry in icc's C, and their `cc`
  forms set the codes from the whole sum or difference, as a 64-bit
  addition or comparison in 32-bit code needs. The floating codes are
  refused.
- **Multiplication and division.** `umul` and `smul` write the high word of
  the product to `%y`; `udiv` and `sdiv` divide `%y:rs1` and clamp a
  quotient that does not fit, as the processor does.
- **Barriers.** `membar` and `stbar` become a native barrier that C output
  writes as inline assembly; nothing is dropped.

Floating-point instructions, alternate address spaces, atomics and
privileged instructions are refused by name, as are SPARC32's
`unimp`-marked returns of a structure.

## Linkage

A SPARC jump-slot relocation names the PLT entry itself, whose
instructions the dynamic linker rewrites: the loader records the entry as
the import's veneer, past the four entries the dynamic linker reserves,
12 bytes each on SPARC32 and 32 bytes each on SPARC64. Calls of it call the
import, and the entry is not listed as a function of the image. The PLT
shares a writable, executable segment with the GOT, so a slot is told from
code by its section.

GCC's position-independent code finds the GOT with a helper whose whole
body is `retl; add %o7, %reg, %reg`. A call of it is lifted as that
addition, after the call's delay slot, so the register holds the GOT's
address and loads through it read the slots the dynamic linker binds.
Linux keeps the stack protector's value at `%g7 + 0x28` (SPARC64) or
`%g7 + 0x14` (SPARC32); the fast route reads the check as the protector's.

GCC keeps a switch's table of offsets from the table in `.text`, and the
delay slot of the branch that guards it scales the index. The fast route
reads such a table; the default route leaves the jump unresolved.

## Tests

`SPARCTests.cpp`, in `NeverDELFIntegerTargetTests`, loads linked SPARC32 and
SPARC64 executables through identification, both output routes and LLVM
verification, checks biased and raw stack addresses with low-bit byte
selection, refuses an unknown ABI flag, lifts a call of the get-PC
helper as its addition, and checks the PLT entries a jump slot may name on
both classes. `FastSPARCTests.cpp`, in `NeverDFastDecompileTests`, covers
delay slots, annulled branches, register windows, tail calls through
`restore`, the get-PC helper, PLT calls and barriers in the fast route.

```sh
python3 scripts/build.py build-release --target NeverDELFIntegerTargetTests NeverDFastDecompileTests --parallel 4
ctest --test-dir build-release -R '^(SPARC|Targets/SPARCTarget|FastSPARC)' --output-on-failure
```
