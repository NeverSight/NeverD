---
name: neverd-arm64-linux-alternatives
description: Diagnose lost arm64 Linux alternative paths, wrong kernel call signatures, or missing physical register state in NeverD HighC and LLVMC. Use for flat or EFI-stub Images, linked vmlinux, adjacent BTI entries, task switches and CPU suspend/resume.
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
Decode each signed displacement from its own field in the 12-byte record.
Check both lengths, the capability and every control instruction. Follow the
original and relocated replacement CFG separately before checking their
combined graph. Internal replacement branches include the end label in their
local range. External branches and ADRP keep their destinations after copying.
A replacement with a normal exit rejoins the instruction after the original
patch range. Check that storage bytes never claim an independent entry or
contribute to the function's contiguous extent. A callback record requires
its callback's patch behavior. [Linux patch application](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/alternative.c)

Use the kernel declaration to decide what a cache helper returns. A data-cache
loop leaves a cursor in x0. Keep the void wrappers and the error-returning
entries distinct, including a signed int result for invalidate_icache_range
and a signed long result for __flush_cache_user_range. Check that conditionally
skipping a call leaves the incoming value available on that path. Inspect
the definition and the tail caller on both C routes. [Kernel cache declarations](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/cacheflush.h)

Check page clear and copy routines for the same cursor issue. Confirm the
kernel release from its named `linux_banner` when an internal declaration
varies between versions. The switches to check include the argument count of
`check_and_switch_context` and the result of `__apply_alternatives`. [Kernel page declarations](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/page.h)

Run the address-relocated regression from the repository root. On an available
kernel Image, inspect the CFG from the public entry, then decompile that entry
with and without `--llvm`. Use `--callees` for a combined HighC listing.
On LLVMC, select the fallback entry directly to inspect its implementation.
Check the patched path through its barrier and return, and confirm the next
routine has its own entry.

For an EFI kernel routine with a missing x18 live-in, check whether
`str x30, [x18], #8` and `ldr x30, [x18, #-8]!` implement Shadow Call Stack.
Check the memory transfer and the writeback in both C routes. Execute a
nested control with x18 reserved and verify the cursor seen by the child,
both saved links and the restored entry cursor. Also check a bare x18 input
under a generic ABI and under a platform ABI that reserves it.

For a context switch or suspend routine, compare the actual memory operands
against both C routes. Check the full x19–x30 bank, an SP read before a frame
change, the restored SP and link, and any x18 save or reload. A source function
with a compiler-generated frame can hide these effects even when the stores
look correct. Follow a Linux fork continuation through its indirect call
using the actual x19 target and x20 argument, then check its terminal branch.
Bind direct calls to verified kernel declarations before treating a trap on
x0 or x1 as a physical live-in failure.

Reassemble the physical source at O0 and O2. Check the original instruction
words, writeback forms, replacement bytes and capability in `.altinstructions`.
The physical body also needs patch records whose replacements change only
system registers or data. Keep the continuation when a patch changes a
terminal instruction to a fallthrough. Test a different entry address and
a conventional stack save. For bodies with ADRP or external branches,
check the ELF relocations to the original image page and code labels. A
standalone link supplies those labels at the corresponding mapped destinations.
[Linux context switch](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/entry.S) ·
[Linux suspend and resume](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/sleep.S)

```sh
python3 scripts/build.py build-release --target neverd
ctest --test-dir build-release -R '^(NeverDArm64LinuxAlternatives|NeverDAArch64ShadowCallStack)$' --output-on-failure
```

Reassemble a scalar example and execute both the original and relocated
replacement on separately patched copies. Include a conditional branch
within a replacement, a branch to its end, a skipped call and an early return.
Compare the original machine code with both C routes at O0 and O2. Exercise
an ordinary tail branch at another address and a function that returns its cursor.
Check a CRC dispatcher against its software fallback. The default tail call
forwards a 32-bit checksum, a buffer and a full-width length. Use a length
with nonzero upper bits in the scalar control. Verify both arms return a
32-bit checksum and the fallback occupies its own function. Compile the
caller and fallback together to check pointer types and symbol spelling.
[Linux CRC declarations](https://github.com/torvalds/linux/blob/v5.10/include/linux/crc32.h)
