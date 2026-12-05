---
name: neverd-arm64-linux-alternatives
description: Diagnose an early function end at an arm64 Linux alternatives branch, or an invented cache-helper return in NeverD HighC and LLVMC. Use for flat kernel Images, EFI-stub Images, linked vmlinux, B/NOP patch sites and adjacent BTI entries sharing a cache loop.
---

# arm64 Linux alternatives and cache routine returns

Read the instruction word at the reported branch and identify the next
independent entry from Linux symbols. A BTI landing pad reached by a tail
branch can fall directly into another named entry. Keep both identities and
check which parameters the transfer forwards. Verify the call tree includes
the adjacent entry and any external target present only in replacement code.

For a linked kernel, locate the alternatives section or its linker bounds.
For a flat Image or its EFI wrapper, check the kallsyms address encoding,
symbol length encoding and marker offsets before rebasing from the boot header.
The current reader handles base-relative offsets preceding one-byte-length
names, including complemented offsets for absolute per-CPU tables.
Decode each signed displacement from its own field in the 12-byte record. Check both lengths, the capability
and the referenced instructions. A single B that can become NOP has both a
target and a fallthrough. The replacement of a callback or a longer sequence
needs its own semantics. [Linux alternatives format](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/alternative.h)

Use the kernel declaration to decide what a data-cache helper returns. The
line-stepping loop leaves a cursor in x0. A differently declared routine can
return those same bits, and user-access cache routines can return an error.
Inspect the definition and the tail caller on both C routes. [Kernel cache declarations](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/cacheflush.h)

Run the address-relocated regression from the repository root. On an available
kernel Image, inspect the CFG from the public entry, then decompile that entry
with and without `--llvm`. Use `--callees` for a combined HighC listing.
On LLVMC, select the fallback entry directly to inspect its implementation.
Check the patched path through its barrier and return, and confirm the next
routine has its own entry.

```sh
python3 scripts/build.py build-release --target neverd
ctest --test-dir build-release -R '^NeverDArm64LinuxAlternatives$' --output-on-failure
```

For a new branch form, reassemble a scalar example and execute both the
original and relocated replacement on two separately patched copies. Exercise
an ordinary tail branch at another address and a function that returns its cursor.
Check a CRC dispatcher against its software fallback. The default tail call
forwards a 32-bit checksum, a buffer and a full-width length. Use a length
with nonzero upper bits in the scalar control. Verify both arms return a
32-bit checksum and the fallback occupies its own function. Compile the
caller and fallback together to check pointer types and symbol spelling.
[Linux CRC declarations](https://github.com/torvalds/linux/blob/v5.10/include/linux/crc32.h)
