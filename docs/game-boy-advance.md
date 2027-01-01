# Game Boy Advance cartridges

NeverD recognizes a linear cartridge by its bytes, including homebrew images
without a boot logo. The filename can have any extension.

```sh
neverd identify sample.gba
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

## Scope

This is static analysis of the linear ROM. Header recognition alone does
not verify that a file boots. Code copied into RAM, hardware registers,
external save storage and BIOS services require additional information.
An explicit flat ARM mapping at another base keeps the supplied placement.
