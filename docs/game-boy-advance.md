# Game Boy Advance cartridges

NeverD recognizes a linear cartridge by its bytes, including homebrew images
without a boot logo. The filename can have any extension.

```sh
neverd identify sample.gba
neverd objdump --headers sample.gba
neverd objdump --segments --json sample.gba
neverd objdump --table=save_libraries sample.gba
neverd sections sample.gba
neverd funcs sample.gba
neverd fast-decompile sample.gba
neverd decompile --language=c sample.gba -o sample.c
```

On Linux the light `neverd` entry runs `fast-decompile` of a recognized
cartridge itself, including `--func=0xADDRESS` for a listed function. A
failed header check or a reset branch outside the file leaves the input to
the full command line, as do the multiboot options below.

## Image layout

The [GBATEK cartridge header and memory map](https://rust-console.github.io/gbatek-gbaonly/)
describe the fields and addresses. Detection requires an unconditional ARM
reset branch to a complete word beyond the header, the fixed byte and main
unit code, printable or zero-padded text fields and a valid complement byte.
The image must fit the 32 MiB ROM window.

| Address | Contents | Access |
| --- | --- | --- |
| `0x08000000` | Reset branch in ARM state | Read, execute |
| `0x08000004` through `0x080000bf` | Cartridge header after the branch | Read |
| `0x080000c0` through the last file byte | Cartridge code and data | Read, execute |

The reset instruction is the entry point. The target need not be the first
word after the header. Reachable instructions select ARM or Thumb state.
A branch exchange can select a Thumb routine using a tagged literal or an
address computed from the PC. For a conditional ARM exchange, discovery
also follows unshifted register copies and the fallthrough of a direct
conditional branch. The CFG builder checks that every incoming path proves
the same pointer, including the state bit. A conditional tail call keeps
its original fallthrough when the condition fails. A word-aligned Thumb
`bx pc` resumes in ARM state after the intervening halfword.

In ARM state, a comparison immediately followed by `ldrls pc, [pc, Rn, lsl #2]`
or `addls pc, pc, Rn, lsl #2` can select cases from an inline table. The first
reads addresses as data. The second jumps to branch instructions. NeverD
checks the comparison, default branch and every slot in fixed cartridge
bytes before resolving these cases.

The [Game Pak I/O port](https://rust-console.github.io/gbatek-gbaonly/#gba-cart-io-port-gpio)
can override data reads at `0x080000c4` through `0x080000c9`. The file bytes
remain available for inspection and instruction decoding. A read overlapping
those bytes cannot establish a constant or prove a branch destination.

## ARM7TDMI memory transfers

For a single `LDR` or `LDRH`, the ARM7TDMI reads an aligned word or halfword,
zero-extends it and rotates the 32-bit result right by eight bits per byte
of displacement. For example, reading a word at `0x080000c1` reads bytes
`0x080000c0` through `0x080000c3` and rotates by eight. `STR` and `STRH`
round the bus address down without rotating the stored value. `LDRSH` reads
one signed byte at an odd address and a signed halfword at an even address.
When the address is dynamic, only the selected access takes place. Base register
writeback uses the original address calculation. Byte transfers are unchanged.
See [GBATEK, Mis-aligned Memory Accesses](https://rust-console.github.io/gbatek-gbaonly/).

Function discovery uses the same read and rotation when a literal supplies
the target of a `BX`. In the word example above the read ends before GPIO,
so a fixed word there can establish a target. A word load at `0x080000c7`
reads the port at `0x080000c4` and cannot establish one.

## Device accesses

For a recognized cartridge or multiboot image, both C backends and the fast
listing keep accesses to known device addresses `volatile`. This includes
reads whose results are discarded and consecutive reads at the same address.
For example, two samples of `KEYINPUT` at `0x04000130` can differ.
An access to an entire known register retains the numeric address alongside
a name such as `REG_KEYINPUT` or `REG_FIFO_A`. A word spanning both
`KEYINPUT` and `KEYCNT`, a mode-dependent serial data register or a
dynamic selection between registers keeps only its address expression.

The address check covers the I/O register block, internal memory control
and its mirrors, the BIOS interrupt flag and handler words in on-chip work
RAM, cartridge GPIO in all three ROM windows, and the 64 KiB save window
at `0x0e000000`. These ranges follow the
[GBATEK memory map and register descriptions](https://rust-console.github.io/gbatek-gbaonly/).

The check follows constants, copies, masked offsets, shifts and aligned reads
from immutable literal pools. When the high address byte is known and the
possible byte range overlaps a device, the access remains observable. For
example, a word load at `0x040000a0 + (r0 & 7)` can select either of two
registers. Its address stays dynamic. An unknown pointer or a load from
writable RAM alone cannot identify a device. Each read is a separate statement,
even if its result is unused. The target environment supplies the device
behavior.

## BIOS services

In a cartridge or multiboot image, the service number is the top byte of
an ARM SWI operand or the entire Thumb immediate. Div (06h) divides the
signed value in r0 by r1. DivArm (07h) exchanges the operands. Both set r0
to the quotient truncated toward zero, r1 to the signed remainder and r3
to the unsigned magnitude of the quotient. The Fast listing names the
two services separately. High C shares one signed division helper.

The C outputs widen the signed division to represent the quotient of
INT32_MIN and -1 before narrowing to the low 32 bits. Division by zero
has no reliable returning BIOS result. The outputs trap on that path,
even if the caller discards all results. See [GBATEK, BIOS arithmetic
functions](https://rust-console.github.io/gbatek-gbaonly/#bios-arithmetic-functions).

Sqrt (08h) returns the floor of the unsigned square root of r0. Each C
view uses integer arithmetic with a 16-bit candidate and a 32-bit square.
The instruction preserves r2. A read of r1 or r3 after Sqrt has no
specified value. Fast marks such results as `__gba_swi_unspecified`.
The C emitters diagnose a live use of either register. Merely reaching a
return with r1 unchanged after the call does not count as a use.

SoftReset (00h) and HardReset (26h) leave the current program. A
conditional ARM reset ends only the path that executes it. Calls through
an ARM stub to a Thumb reset can end the caller's path once the CFG proves
the exchange target and that the target cannot return. The outputs
use separate external functions `__gba_swi_soft_reset(void)` and
`__gba_swi_hard_reset(void)`. Both have a void result and must never
return. The target environment supplies the new entry point and the
hardware effects of the reset. See [GBATEK, BIOS reset
functions](https://rust-console.github.io/gbatek-gbaonly/#bios-reset-functions).

The following services call external functions supplied by the target
environment. Each parameter passes one 32-bit register value. The functions
return no value. A call may wait for hardware, even when its caller uses
none of the registers afterward.

| SWI | Function | Inputs |
| --- | --- | --- |
| 01h | `__gba_swi_register_ram_reset` | r0 selects memory and peripheral groups |
| 02h | `__gba_swi_halt` | None |
| 03h | `__gba_swi_stop` | None |
| 04h | `__gba_swi_intr_wait` | r0 selects whether to discard old flags, r1 selects interrupts |
| 05h | `__gba_swi_vblank_intr_wait` | None |
| 27h | `__gba_swi_custom_halt` | The low byte of r2 selects the power mode |

Halt preserves all registers on GBA. For the other services in this
table, the ordinary [BIOS convention](https://rust-console.github.io/gbatek-gbaonly/#bios-functions)
leaves r0, r1 and r3 unspecified. An explicit read of one of these
registers before the next definition receives the same diagnostic as a
scratch register after Sqrt. A return alone does not consume the register.

## Multiboot programs in work RAM

Use the binary loader to place a downloaded image at the start of external
work RAM. Automatic detection still loads the same bytes as a cartridge.

```sh
neverd segments --loader=binary --load-base=0x02000000 --json demo.gba
neverd objdump --raw-arch=arm --raw-map=0x02000000:0:0 --segments --json demo.gba
neverd decompile --loader=binary --load-base=0x02000000 --language=c demo.gba -o demo.c
neverd decompile --loader=binary --load-base=0x02000000 --load-entry=0x020000e0 --language=c joy.gba -o joy.c
```

The selected bytes must pass the cartridge header checks and contain an
unconditional ARM branch at offset `0xc0`, the normal and multiplayer
entry. Selecting the Joybus entry at `0x020000e0` also accepts a boot
branch there. The branch must reach a complete ARM word at or beyond
offset `0xe0` in the selected bytes. A recognized program must fit in
256 KiB. An explicit entry must name a complete, aligned ARM instruction
at offset `0xc0` or at or beyond `0xe0`.

The [GBATEK multiboot layout](https://rust-console.github.io/gbatek-gbaonly/#gba-cartridge-header)
places the program in writable memory. The loader keeps the header and
the boot data at offsets `0xc4` through `0xdf` separate from code. It
also keeps the word at `0xc0` as data when using the Joybus branch.
Loads through writable literal pools can observe changes at run time.

## Inspection

`objdump` reports both the address of the reset instruction and its branch
destination. The `headers` table links the title, game and maker codes,
device information, software version and complement byte to file ranges.
The `segments` table uses the same regions as the loader.

When `--raw-map=BASE:OFFSET:SIZE` selects a recognized cartridge or
multiboot program, the report keeps the `raw` format and gives the
`mapping_kind` as `gba-rom` or `gba-multiboot`. Each segment records its
writable and executable flags. File ranges include the selected offset.
Virtual addresses start at the requested base. A size of zero selects
all remaining bytes.

Storage hardware is inferred from the backup library IDs documented by
[GBATEK](https://rust-console.github.io/gbatek-gbaonly/). The
`save_libraries` table records the first word-aligned occurrence of each
recognized prefix with three version digits or the literal `nnn`, followed
by a zero byte or the end of the file. JSON includes the inferred
`save_type` in the summary.

| ID prefix | Inferred type |
| --- | --- |
| `SRAM_V` | `sram` |
| `EEPROM_V` | `eeprom`, capacity unspecified |
| `FLASH_V` or `FLASH512_V` | `flash64`, 64 KiB |
| `FLASH1M_V` | `flash128`, 128 KiB |

The value is `unknown` when no complete marker is present and `conflicting`
when the supported markers disagree. The file may contain unused library
strings. The inspector creates no save memory from this evidence.

## Scope

This is static analysis of linear cartridges and explicitly placed
multiboot images. Header recognition alone does not verify that a file
boots. Code copied from ROM into RAM, hardware registers, external save
storage and other BIOS services require additional information. A flat ARM
mapping outside these layouts keeps the supplied placement.
