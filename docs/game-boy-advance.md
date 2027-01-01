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
neverd decompile --language=c sample.gba -o sample.c
```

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
address computed from the PC. The CFG builder also checks the producer in
the current block before emitting a direct tail call. A word-aligned Thumb
`bx pc` resumes in ARM state after the intervening halfword.

## Inspection

`objdump` reports both the address of the reset instruction and its branch
destination. The `headers` table links the title, game and maker codes,
device information, software version and complement byte to file ranges.
The `segments` table uses the same regions as the loader.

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

This is static analysis of the linear ROM. Header recognition alone does
not verify that a file boots. Code copied into RAM, hardware registers,
external save storage and BIOS services require additional information.
An explicit flat ARM mapping at another base keeps the supplied placement.
