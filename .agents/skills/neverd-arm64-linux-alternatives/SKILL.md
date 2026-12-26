---
name: neverd-arm64-linux-alternatives
description: Diagnose lost arm64 Linux alternative paths, wrong kernel call signatures, or missing physical register state across calls and exception returns in NeverD HighC and LLVMC. Use for flat or EFI-stub Images and linked vmlinux.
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
The reader handles base-relative offsets before the names or after the token
index, including complemented offsets for absolute per-CPU tables and the
extended two-byte name lengths. Compare the writer in the matching source
tree, not just the release number. Check [early absolute tables](https://github.com/torvalds/linux/blob/v4.4/scripts/kallsyms.c)
with 256-byte alignment and eight-byte markers. For [packed tables](https://github.com/torvalds/linux/blob/v7.0/scripts/kallsyms.c)
use each offset word's own address and check the trailing three-byte
permutation. Do not invent a relative-base pointer. If `_text` is absent,
check the boot branch against `primary_entry` or `stext`, then bound the
rebased text interval. A legacy banner match must identify one aligned
origin. Test a second plausible banner and a displaced entry as negatives.

For real samples record the exact banner, configuration where available,
and Image hash. Compare each selected range to PT_LOAD bytes in the matching
vmlinux. For distribution Images without an ELF, use independent symbol
offsets and report the missing comparison. Keep release candidates separate
from released GKI builds. Launch the CLI on isolated symlinks so loader
overrides do not persist in a user's project.

Decode each signed displacement from its own field in the 12-byte record.
Check both lengths, the capability and every control instruction. Follow the
original and relocated replacement CFG separately before checking their
combined graph. Internal replacement branches include the end label in their
local range. External branches and ADRP keep their destinations after copying.
A replacement with a normal exit rejoins the instruction after the original
patch range. Check that storage bytes never claim an independent entry or
contribute to the function's contiguous extent. A callback record requires
its callback's patch behavior. [Linux patch application](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/alternative.c)

For KVM guest exits compare `arch/arm64/kvm/hyp/entry.S` and the
`_kvm_extable` macro to both signed displacements in each record. The two
local PCs straddle a single ISB. Neither is a C function, and the first RET
is not the end of the fixup. Check that both relocated PCs reach the same
exception handler, that ELR/ESR/SPSR and the saved exit code survive, and
that RAS bytes remain in the replacement subsection. Keep the following
FPSIMD functions separate even without BTI. Test VHE and nVHE separately;
a stripped namespace is not evidence for borrowing the other's symbols.

Check `alt_cb_patch_nops` by exact executable entry, callback bit, zero
replacement length and a one-word B at the site. Do not follow callback code
as a patch body. Check both successor addresses, an interior callback
address, an unknown callback and overlapping records. For a switch after a
join, verify the bound on every incoming lane and retain a bypass negative.
Compare the actual dispatch in all three C outputs for Image and vmlinux;
a successful export can still contain an unproved indirect-branch trap.
When the ELF places a table in a writable segment, verify the relocation
inventory including the last pointer, aliases and one-past, never assume
read-only storage from a section name. If a trace system string starts at
the exclusive end, require its bytes, the event class and matching relocated
probe. Test independent pointers to the same address, a string inside the
table, and both contiguous and split storage ranges.

Use the kernel declaration to decide what a cache helper returns. A data-cache
loop leaves a cursor in x0. Keep the void wrappers and the error-returning
entries distinct, including a signed int result for invalidate_icache_range
and a signed long result for __flush_cache_user_range. Check that conditionally
skipping a call leaves the incoming value available on that path. Inspect
the definition and the tail caller on both C routes. [Kernel cache declarations](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/cacheflush.h)

Check page clear and copy routines for the same cursor issue. Confirm the
kernel release from its named `linux_banner` when an internal declaration
varies between versions. [Linux 5.9](https://github.com/torvalds/linux/blob/v5.9/arch/arm64/mm/context.c)
dropped the CPU argument to `check_and_switch_context`. Test 5.8 as the
two-argument control. Retain an unrecognized banner as a control
and check the version-specific result of `__apply_alternatives`. [Kernel page declarations](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/page.h)

For `clear_page`, `copy_page`, `__memset`, `__memcpy` and `__memmove`,
check the MOPS path and the scalar fallback. Reassemble HighC and both
LLVMC optimization modes. Compare all three consecutive SET or CPY words,
including register and option fields. A flag read, a scalar store or any
other instruction between stages is a failure. Check the patch site, NOP
replacement and capability in the object as well as the return type.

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
x0 or x1 as a physical live-in failure. Android common 5.10 and upstream
5.10 disagree on the second argument of `kvm_skip_instr32`. Check the
named release banner and the actual reads at the destination.

For a kernel exception exit, trace GPR loads, SP changes and system-register
writes through the instruction that consumes them. A call before ERET may
preserve a private link or use an existing exception frame. Check both the
source definition and its callers for these effects. Authenticate
`work_pending` by the conditional edge from `ret_to_user` and the rejoin at
`finish_ret_to_user`. Check similarly named routines outside the path.
Boot-mode initialization writes the caller's link to ELR and returns the
mode in w0. Its caller's fallthrough must survive the LowIR and MedIR
no-return proofs. [Linux exception entry](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/entry.S)

For an escaped image address that HighC cannot materialize, look up the address
and the next distinct kallsyms address in a readable mapping. Test a pointer
starting inside the object and compare the original bytes and offset. LLVM C
uses the live image span, so check the matching address there. A text start may
bound a direct callee's ABI proof even when the leaf has no entry marker. Verify
unchanged argument registers in the caller and the callee's actual reads.
After BRK #0x800, check whether the nearby instructions are stored alternative
bytes or a separately named entry before extending the CFG. A replacement load
or system register operation still occupies storage. [Linux kallsyms lookup](https://github.com/torvalds/linux/blob/v5.10/kernel/kallsyms.c)

Read the relative kernel bug table when nearby instructions still look
reachable. The same BRK immediate serves both BUG and WARN. Check the
warning flag and retain the immediate in both C projections. Use paired
fixtures with matching BRK encodings and different flags. Check that the
BUG path cannot lend argument reads to the next basic block and that the
WARN path still resumes. [arm64 BUG and WARN definitions](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/bug.h)
Text-only kallsyms can omit both table bounds. Check the entire verbose
table against all aligned BUG breaks, including unordered sites. Validate
the two historical bases of the file displacement separately. Break a
different record in the negative fixture: even the intact site must keep
its continuation. Never turn all BRK instructions into terminal traps.
When the original Image branches unconditionally into a BUG, look for a
`__jump_table` record for that branch before proving the callee cannot return.
Kernel patching can replace the branch with a NOP. Reassemble both C routes
and check the instruction, target and tagged static-key relocations.
[arm64 static jump records](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/include/asm/jump_label.h)

Follow untouched x0 through x7 across the shadow stack push before an
ordinary C call. Use the callee's declared prototype for zero-argument
kernel APIs and check the source argument count even when x0 remains live
for the caller. Recompile both projections to check opaque pointee
declarations and casts when a call takes the address of a stack slot.
For the PSCI suspend callback, check the CFI type ID, the preserved target,
and both paths to the indirect call. Its first argument uses w0 on the fast
path and after the slow path reload.

Use the declared result width when a wrapper returns after a typed call.
Check the low W0 value on both routes when the other bytes of X0 are
unavailable. Trace a void call's clobber through the exit before treating
it as a result.

## Check a failed lift against the owning entry

Keep three separate counts: independently bounded ELF functions, text-symbol
candidates, and proven inline data. Record every original interval, including
data entries that happen to decode as instructions. Match the input hashes,
the link base and the mapping symbols from the paired vmlinux before comparing
a raw Image. A name alone does not distinguish a literal from an entry. Check
data references, type markers, pointer targets or table layout as appropriate.

For an out-of-body failure, inspect the *incoming edge*. A word before the
next text start can be a KCFI type ID. It may even decode as a branch. This
is a cue to check the callee, **not** proof of no return. Compare a standalone
strict CFG with the pipeline's body proof; preserve overrides, returning
wrappers and the ordinary continuation of delay calls. For a local, weak or
mangled definition verify the exact path and the kernel contract. Do not
match a panic suffix or give every Rust radix wrapper a diverging type.

A switch can have an impossible unsigned default, including an inverted
branch whose fallthrough reaches data. Prove the mask, register view and
NZCV producer on the final graph. A predecessor that skips the mask, a
partial write, a call or an independent entry can invalidate that proof.
For a loop, require a bounded count, zero initialization, unit increment,
equality exit and invariance through **every** path back to the test.
A table size is not a bound on an arbitrary incoming register. Keep
unproved edges visible. Do not delete failure rows, clip a walk to a symbol
size, or turn the following word into a NOP or an invented trap.

For a range supplied by callers, compare the raw Image and the linked
vmlinux. A supplied size may turn the very same invalid path into a tail
transfer or stop the walk after a BL. Count all direct invocations, including
incoming conditional transfers from adjacent functions. Reject unresolved
transfers, aliases, exposed addresses, independent roots and incomplete
caller lifts. A relative reference is not necessarily an escape: check the
CFI reader's FDE and exact initial-location field. Neither a nearby type
word nor a local name makes an arbitrary entry contract safe.

Check the arguments at the calls, not just the preceding source lines:
- For a set-bit walk, prove the AND mask on every incoming path and the
  nonzero edge before RBIT/CLZ. The all-zero input would yield the width.
  Retain every valid register case in both outputs. Distinguish a synthetic
  out-of-domain default from a trap on an actual input.
- For an unrolled retry, follow the same selector through copies and calls.
  Verify the polarity and destination of every earlier equality exit.
  Keep the returning delay calls reached by valid inputs. A redefinition,
  a caller-saved register across a call or another argument outside the
  covered differences must keep the unknown continuation visible.

Run `AArch64GuardCoverage.*` in `NeverDAArch64DecodeValidityTests`,
`NeverDNoReturnTests`, `NeverDLibCTests` and `NeverDJumpTableTests`. Recheck
the same entries in HighC, LLVMC and LLVMC-O0. Keep lift coverage, C output
availability, resolution of indirect control flow and source equivalence
as separate results.

## Kernel type evidence

In Local Types, separate the program's own records from system headers.
Open the Image with the real load options, then issue a paged
`local_types` request locating a record and a `local_type` request for
its layout. Check `stats.origins`; a source of `none` does not mean the
header library is empty. Check the same input with `neverd types --origin=btf`.
For GKI and ordinary arm64 kernels, validate the Image's BTF and the linked
vmlinux section independently. Repacking can renumber type IDs, even with
the same build and the same record layouts. Compare each table by its own
IDs, then compare sizes, member bit offsets and name collisions across the
pair. Distinguish unions, typedefs, anonymous fields and bitfields.

For a kernel with no BTF, check the embedded configuration when present and
verify header-only types such as list_head, not a guessed task_struct. Do
not select glibc based on an ELF note, or UEFI solely on the PE stub.
Check x86 boot headers with both word sizes and the opposite-mode negative.
A compressed boot payload is not directly readable BTF: use the extracted
ELF. Retain a negative with BTF bytes in unrelated firmware.

For changes to common kernel types or linked signatures, update the
`signatures/linux-kernel` submodule first. Run its ABI and collision tests,
including a held-out build, and keep the source-archive header in sync.
Check the real `SignatureDB::loadForImage` selection and candidate addresses
against symbol truth, keeping strict names separate. Never search a
compressed x86 boot payload for linked functions.

## Paired boot image addresses

When the Segments view shows `seg000`, check the saved `load.json`, not
just automatic detection. Run `neverd segments IMAGE --json` on the project,
then use separate input paths for `--loader=auto` and
`--loader=binary --processor=aarch64`. Check the EFI section names, file
offsets, RVAs, memory sizes and flags independently. Only a complete flat
arm64 Image with matching boot and EFI extents can inherit those permissions.
Preserve the raw entry, base, executable boot prefix and file-only suffix.
Retest with a slice, a truncated payload, an inconsistent section table
and a nonzero base. Do not infer a text boundary from a release or address.
A zero-sized `.reloc` beside one RWX `.text` owns no bytes: preserve the
mixed mapping, do not invent a data split. Check both boot and EFI entries
against the file-backed code, not virtual padding.

For non-EFI Images, compare `neverd identify`, automatic and forced loading.
A branch starting in two zero bytes can look like COFF. Do not treat
`text_offset` as a base or `image_size` as a file length. For a split, check
the init entry, linker aliases, the final status store in `__enable_mmu`,
and the separate BSS clearing proof. With text-only kallsyms, verify all
five named mapping calls, including continuity across calls. Break a pair,
overwrite an argument and trim the last word in negative controls.

After a split, compare `neverd funcs` against the embedded text starts.
A word in read-only data that resembles a code address can split a real
function and manufacture stack arguments. Check calls in HighC and LLVMC,
including O0. Test `neverd export --format=decompile --func=ENTRY` too:
the image view can keep a mapped address where plain C needs evidence.
Check a large unnamed object and a log format starting with KERN_SOH.

Compare the selected function bytes in Image and vmlinux using the matched
`System.map` and `_text`. Use separate paths for automatic EFI recognition
and forced raw loading to keep their loader settings independent. Compare
the data bytes too. A repacked ELF can have stale `PT_LOAD` offsets even
when all the selected instructions match. Check the allocated sections
against the boot header and the matching Image before trusting an initializer.

Follow `__schedule` through the page address, `kimage_voffset` load,
subtraction, store and system-register use. Check the arm64 linker script,
`mmu_context.h` and early boot stores. A linker reservation can lie in a gap
and inherit a text symbol type. Keep its address relocatable without
inventing readable bytes. Preserve boot-written values in read-only
mappings. Check the symbol count, markers and optional three-byte name
index when the flat view alone loses a symbol. Check a modern table with
zero padding before the name stream and offsets after the token index.
Verify automatic platform selection separately from a manual override.
For references past the last segment, compare the boot allocation size
to `_end` before extending the source storage span. In older text-only
builds, trace the paired page materializations to the TTBR writes in
`__enable_mmu`. Check BSS separately against startup's clearing sequence:
an alignment gap after the file is not itself BSS.
For a signed EFI stub, compare the certificate directory's file offset
and size with `_edata` and EOF. Never zero over a certificate. If a text-only
table lacks BSS bounds, check the final writable section's file and virtual
coordinates against the flat Image. Mismatched allocation sizes, truncated
payloads and unexplained suffixes must not create a zero-fill segment.
For a zero-size header, compare the linked table before
[`__mmap_switched`](https://github.com/torvalds/linux/blob/v3.16/arch/arm64/kernel/head.S)
with its ADR, paired load and clearing loop. Verify both bounds and corrupt
the store in a negative control. Test an indexed access past EOF on raw
and EFI loads. Do not admit an isolated page fragment as a data address.

In `debug_kinfo_probe`, distinguish the indirect load of the kallsyms
base from direct address formation for `_text` and `_einittext`. Inspect
both kinds of address with a zero-based Image. When an ADRP to zero and
an ADD of zero meet, keep the operand that carries address provenance.
For nVHE `__hyp_pa(fn)`, confirm an exact entry,
an eight-byte `hyp_physvirt_offset` data symbol and no relocation at the
offset word. Exercise ADR and ADRP plus ADD. Older kallsyms writers omit
private nVHE names. Inspect the `.hyp.rodata` linker bounds in that case
and keep unresolved indirect calls conservative.

Run `NeverDArm64LinuxAddresses` and `NeverDArm64LinuxAlternatives`. Check
HighC, LLVM C and LLVM C O0 with two distinct layouts. Change the load
address and runtime offset independently when executing the result. Include
a missing boot signature and an unrelated label at the same address to
exercise refusal of unproved page fragments.

For `__primary_switched`, distinguish a tail branch to `start_kernel`
from a call with a fatal BRK backstop. Check a text-only build where
unnamed replacement storage follows the BRK. A resumable warning is a
negative control: the immediate alone never proves a fatal transfer.

For a boot continuation ending in `br Xn`, verify the page symbol and
branch in the generated assembly. A linker reservation can prove the
address but cannot supply bytes for a literal load. A stripped nVHE Image
can place an independently called PAC frame immediately after a transfer
to the identity map. Check the direct call target, `.hyp.text` bounds and
the continuation in the paired ELF. Verify the indirect call still uses
both the translated address and its arguments. Repeat without the direct
call evidence and check that normal fallthrough survives.

For a separate `.cold` entry, check the matching owner, incoming jump and
jump back into its interior. Test the owner and fragment independently.
Only a linear fragment with both edges proved can replay the live
registers as a naked continuation. Include a mismatched name, an incoming
call and a return to the owner's first instruction as negative controls.

## Compiler-owned arm64 return protection

Use the kernel's `arch/arm64/Makefile`, its build configuration and the
actual function instructions to check the return signing and shadow stack
policy. Align named functions with `System.map` or the ELF symbol table
before comparing the Image with `vmlinux`. Get the GKI profiles from
`runtime/android/kernel/arm64/gki-local-evidence.json` in the NeverC SDK.
Through 6.18, cover both Android branches for 5.10 and 5.15, then 6.1,
6.6, 6.12 and 6.18. Check dynamic shadow stack builds using their on-disk
PAC instructions and unwind information.

Follow the signed LR through copies, private frame saves, shadow pushes
and the matching reload. The signing and authentication need the same
entry SP. A typed RETURN may name the data result, so inspect the physical
LR separately. Check an unsigned early return, a new signing episode
after a restored frame, a W30 scratch view, and a saved LR that becomes
visible to a caller. Link-register spills can create an x18 shadow frame
in a leaf. Compare the C return-address builtin to any instruction that
strips the entry signature for a profiling or tracing data use.

For `perf_arch_fetch_caller_regs`, inspect the final stores of FP, LR and
SP separately. The current frame record uses `__builtin_frame_address(0)`.
Require the original FP/LR save, matching FP setup and restoration. Test
a different FP offset as a control. Verify the LLVM C result after image
address resolution as well as the initial LLVM store. Repeat with and
without DWARF. Check that register dead-code elimination retains the FP
restore and the restore of any saved register used to hold LR before
XPACI. Compile the resulting units with the system headers enabled.

Both C routes use the function's `branch-protection` attribute for the
proved PAC frame. For a compiler-owned x18 shadow frame, recompile with
Clang's `-fsanitize=shadow-call-stack -ffixed-x18`. Check PAC and shadow
push/pop order in the new object at O0 and O2. A separately rendered x18
use or an unproved return path needs its explicit instruction semantics.
[Clang ShadowCallStack](https://clang.llvm.org/docs/ShadowCallStack.html)

## Call contracts and return registers

Compare the normal, KASAN and lock-debug builds separately. Check the
actual uses in the emitted function, not just its declaration. A fixed
KASAN load/store takes an address; its `N` variant also needs the size.
Never drop an argument because a different build specialized it away.
For an unread register between two inputs keep the later input in its
original slot. Verify both the overwrite-before-read proof and a build
where the callee reads the slot. For LL/SC helpers, corrupt the restore
in a fixture and confirm the scratch register is no longer preserved.

Check `__schedule` with a word spill of a byte parameter. A private
word slot whose reloads only consume the byte differs from an observed
full word. For `cpu_idle_poll` compare the actual exit definitions with
the caller-only view. A trace argument is not a result. If a machine
return is dropped, check loop PHIs and forwarded loads: only copies
feeding the omitted result can disappear. Retest a real post-call w0
write in HighC and both LLVMC optimization modes.

For `enable_debug_monitors` and `disable_debug_monitors`, check both ELs,
with and without scheduling. A join of incoming w0 and the clobber from
`preempt_schedule_notrace` is not a return definition. Test a real w0
write as a counterexample. Check the ordered counter writes, MDSCR_EL1
mask and DAIF restore, including the path after a genuine WARN. Enable
LLVMC source projection without runtime call discovery when checking
shadow-stack transfers. An unrelated x18 access still needs its own input.

Recompile all three outputs at O0 and O2. Give TPIDR_EL1 a nonzero offset,
check the address **after** adding the backing-array index, and run both
the LSE replacement and the exclusive retry loop. To exercise a failed
store, change the counter between LDXR and STXR and require a second
attempt. Do not skip the store or supply its status in the harness.

For the Linux SMCCC wrappers, check the first four result registers and the
post-call x6 used by the Qualcomm quirk path. A regenerated store of the
incoming x6 can look correct when the test firmware leaves x6 untouched.
Use an instruction-level comparison or a controlled stub that changes x6.
[Linux SMCCC wrappers](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/smccc-call.S)
Resolve the selector before requiring SMC/HVC inputs. Follow the direct
predecessors of both conduits when the caller sets a selector before
branching. Proved SMCCC architecture and PV-time services take their documented W
register inputs. Keep x0–x3 available as outputs and check a result register
outside the input prefix. Linux can patch in `__arm_smccc_sve_check` before
the instruction. Keep its runtime x0 result and use the service ID shared by
the direct and patched paths to recover arity. For private KVM calls, inspect the actual
`host_hcall` table and its named nVHE handlers. Resolve linked pointers or
relative relocations, then compare how the handlers read the saved host
registers. The Android 12 table belongs to 5.10. Android 13 on 5.10 and
5.15 shares a short setup prefix. Exercise a newer layout with the same
ordinal referring to a different handler. Include an untyped setup vector
with a zero first slot and a populated handler index. Reject misaligned
targets before lookup. `InvalidVA` is also a reserved LLVM DenseMap key,
so an unchecked lookup can change the result between builds. Keep the existing raw-call contract for an unproved
selector. Check declarations and callers of `cpu_idle_poll` for no
parameters. Select `do_idle` alone and compare the call's return contract
against the poll body. Follow x0 after the final trace and IRQ operations.

For a value live across a list check, compare the exact saves and restores
of x9 through x15 with `include/linux/list.h` in the matched build.
`CONFIG_DEBUG_LIST` can change the calling convention. Remove a restore
in the fixture and require the unknown-state diagnostic to return.

Check arity on the instruction stream and in the paired declarations,
including `tlb_remove_table`, `get_safe_page`, `move_huge_pmd` and the
distinct `fortify_panic` and `__fortify_panic` interfaces. After a clobber
verify every rewritten argument at the call. For a narrow result carried
through a PHI, compare a low mask and a mask observing an unknown upper
bit. Test each in HighC, LLVMC and LLVMC O0. A version-zero register
definition in a later block can dominate an earlier read of its W view.
Keep the incoming parameter path distinct from that local definition.

For a decode error just past an ELF function, check whether its last BL
targets kernel `panic` or a Rust runtime declaration returning `!`. Confirm
that flat kallsyms and ELF supply the same identity. Check a returning
near-name, and replay without the termination fact before accepting a
shorter CFG. Neither a final BL nor a following type word proves no return.

In `schedule_tail`, compare `preempt_schedule` and its `_notrace` variant.
Both take no arguments and return void. Check the conditional path after
the context switch with x0 undefined, including the flattened Image.

Compare `__schedule`, `finish_task_switch` and `rcu_note_context_switch`
at the same release. Check the 3.18/3.19 change in the
[run queue argument](https://github.com/torvalds/linux/blob/v3.19/kernel/sched/core.c),
then the preempt flag and mode transitions. Check signedness on declarations
as well as definitions. Inspect the actual calls as well: a declaration
and a compilable error expression can hide a missing side effect. Reject
`bad source call` and check that a masked byte passed from `__schedule` to
`rcu_note_context_switch` still reaches the helper exactly once. Compare
the byte before and after C's integer promotions, not just the type of the
printed arithmetic. On text-only builds, compare the numeric banner
to the release, version and machine in the UTS record; neither a string
literal nor the filename establishes the ABI. Keep decimal ThinLTO suffixes
distinct from arbitrary clones. Trace nested PHIs before counting a callback
argument: compare a clobbered arm with a real w2 write after the call.
For an exposed frame record verify the saved caller FP, not just the
address of the new frame. Include unoptimized LLVM C.

Trace the idle calls through both the main loop and split cold blocks.
The idle tick and deferred RCU wakeup helpers, `cpuhp_report_idle_dead`
and `default_idle_call` take no arguments and return void. Check
`kernel/smp.c` for the signature of `flush_smp_call_function_queue`. Its
private implementation through 5.18 takes `warn_cpu_offline`. The public
wrapper from [5.19](https://github.com/torvalds/linux/blob/v5.19/kernel/smp.c)
takes no arguments. Include decimal ThinLTO promotions of the private
helper in the symbol inventory and verify the boolean input before the
first call. Exercise both forms on flat and linked inputs, including LLVM C
at O0. Keep the dotted linker name when the C identifier is sanitized.
For the [older warning helpers](https://github.com/torvalds/linux/blob/v3.16/kernel/panic.c)
check the void variadic declaration, signed line number and format slot
with and without a taint argument. Vary the number of conversions down
to zero without changing the surrounding register writes. Do not
forward the WARN_ONCE page or flag as printf arguments. An unknown format
does not justify dropping a trailing argument.

For `cpuidle_select`, compare the two-argument
[4.16](https://github.com/torvalds/linux/blob/v4.16/drivers/cpuidle/cpuidle.c)
form with [4.17](https://github.com/torvalds/linux/blob/v4.17/drivers/cpuidle/cpuidle.c)
and later. In the latter, follow x2 from the stack byte initialized before
the call to the reload after it. A governor callback can change that byte.
Check all three arguments and the conditional call to
`tick_nohz_idle_retain_tick` in optimized LLVM C as well. With an omitted
output pointer the optimizer can fold the branch even when O0 retains it.

Clang and GCC can erase the unused source return. When a GCC clone joins
several exits, inspect each x0 input to the return PHI. A path that leaves
the current-task address from SP_EL0 or the operand of a tracepoint test
can reuse a value read inside the function. Establish an independent exit
where a void helper clobbers x0 or where x0 was never written. Exercise
an immediate duplicate PHI input and two intermediate PHIs that share the
same scratch SSA definition before a final return join. Distinguish an
active recurrence from a completed visit to a shared definition. Give the
same definition full-width and narrow views and check that the low-word
return remains visible. Exercise a real w0 result written before a split,
carried across a preserving call and returned through the shared exit.
Confirm the caller uses it. Add a loop whose zero-trip exit carries the
scratch value and whose backedge carries scratch or a void call clobber.
Verify that every forwarding PHI in the loop reaches an origin and that
the full set of original values proves the void contract. For the integer
literal case check the signed 32-bit result in the body and the omitted
caller's declaration. Widen just one of two return literals beyond w0:
the proof must not narrow that return. For a computed integer
control, make a void helper overwrite x0 and update a memory counter before
the poll rewrites w0. Exercise zero, one and several trips, and compare
the return value and call count with the original instructions.
`NeverDArm64LinuxAlternatives` checks the caller and poll body in HighC,
LLVMC and LLVMC O0 on raw Images and linked ELF. Verify the original Image
and newer kernels as well. For a GCC clone, check the recompiled call
relocation against the original dotted symbol.
After binding a void poll, check that the surrounding tick and scheduler
calls use their zero-argument declarations. Pack the helper name prefixes
into multi-character kallsyms tokens in the flat Image fixture to exercise
the compressed-name filter.
Compare the RCU and context-tracking forms of idle entry and exit. The
broadcast-expiry check returns an integer; the idle hooks return void.
When a disabled tracepoint leaves the poll's own frame in x0, prove the
frame offset on every return. For a tracepoint range check, distinguish a
relocated address used by the comparison from a scalar with the same bits.
Recheck with a subsequent w0 write. Inspect
both `cpu_idle_poll.isra.N` itself and its caller decompiled in isolation.
[Linux 6.12 idle loop](https://github.com/torvalds/linux/blob/v6.12/kernel/sched/idle.c) ·
[Linux idle trace declaration](https://github.com/torvalds/linux/blob/v6.12/include/trace/events/power.h)
[Arm SMCCC](https://developer.arm.com/documentation/den0028/latest) ·
[Linux 6.12 nVHE dispatch](https://github.com/torvalds/linux/blob/v6.12/arch/arm64/kvm/hyp/nvhe/hyp-main.c)

For a recompiled LLVMC O0 control, check the faulting instruction when
Unicorn reports `UC_ERR_EXCEPTION`. Clang targeting `-march=armv9.4-a+sme2`
can emit `XPACI x30` for `__builtin_return_address(0)`. In Unicorn 2.1.4,
select a Pointer Authentication-capable CPU model before mapping memory or
setting guest state.

```python
from unicorn import UC_ARCH_ARM64, UC_MODE_ARM, Uc
from unicorn.arm64_const import UC_CPU_ARM64_MAX

cpu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
cpu.ctl_set_cpu_model(UC_CPU_ARM64_MAX)
```

For the Armv8-A control, pair `-march=armv8-a` with `UC_CPU_ARM64_A57`.
Clang emitted the `XPACLRI` hint encoding for the return-address read in
that fixture.

When GCC shrink-wraps a register save, inspect the stack-check failure edge
for a second spill into the same frame slot immediately before the fatal
zero-argument call. Verify the saves and restores along the returning paths
before attributing a missing incoming register value to the function ABI.
Exercise a loop backedge as well as a straight-line path. A terminal
resave must match the slot, width and register, with no later reload or
edge back into the loop.
Also check a separate direct save on an optional path before the loop.
For each restore find a dominating save. Forward the entry register, not a
loop PHI that is out of scope on the optional path. Repeat with a different
register in the same slot and with an observable restored value. Neither
control may lose its stores.

Reassemble the physical source at O0 and O2. Check the original instruction
words, writeback forms, replacement bytes and capability in `.altinstructions`.
The physical body also needs patch records whose replacements change only
system registers or data. Keep the continuation when a patch changes a
terminal instruction to a fallthrough. Test a different entry address and
a conventional stack save. For bodies with ADR, ADRP, literal loads or
external branches, check the ELF relocations to the original mapped addresses.
The boot trampoline's literal pool begins after its tail transfer. A
standalone link supplies those labels at the corresponding mapped destinations.
[Linux context switch](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/entry.S) ·
[Linux suspend and resume](https://github.com/torvalds/linux/blob/v5.10/arch/arm64/kernel/sleep.S)

```sh
python3 scripts/build.py build-release --target neverd NeverDMedPrologueSavesTests
ctest --test-dir build-release -L '^(NeverDArm64LinuxAlternatives|NeverDArm64LinuxAddresses|NeverDAArch64ShadowCallStack|NeverDMedPrologueSavesTests)$' --output-on-failure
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
