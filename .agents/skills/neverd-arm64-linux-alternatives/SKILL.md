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

Compare the complete entry sets, not just the old entries. For each new
unlabelled frame after a return, check the paired ELF size, direct callers
and prefix guards. Include the EFI stub outside kallsyms. As a negative,
branch over a BRK into a shared PACIASP after BTI and check that only the
landing pad owns the common path.

For KVM guest exits compare `arch/arm64/kvm/hyp/entry.S` and the
`_kvm_extable` macro to both signed displacements in each record. The two
local PCs straddle a single ISB. Neither is a C function, and the first RET
is not the end of the fixup. Check that both relocated PCs reach the same
exception handler, that ELR/ESR/SPSR and the saved exit code survive, and
that RAS bytes remain in the replacement subsection. Keep the following
FPSIMD functions separate even without BTI. Test VHE and nVHE separately;
a stripped namespace is not evidence for borrowing the other's symbols.

For `idmap_kpti_install_ng_mappings`, compare `arch/arm64/mm/proc.S` with
the C caller's `kpti_remap_fn`. The CPU that updates the page tables returns
after clearing the rendezvous word. The remaining walk labels and the
CBNZ W0 secondary path can still belong to the same routine. Check the
exclusive increment, WFE backedge and saved TTBR1 restore. A B into
`wait_linear_map_split_to_ptes` shares the loop, not the intervening type
word or the second entry's prologue. Compare physical sizes and reachable
PCs separately. Both remap ABIs return void: check whether X3 survives
the TTBR1 read via X5 and becomes the temporary PTE cursor in X0. Test
both ABIs with the same banner, including an aliased label, a displaced
branch and a patch in the shared loop as negative controls.

For VGIC calls compare each receiver, result and optional argument with
this build's BTF. The v2/v3 and v4 changes need not be backported together.
Recheck the same caller with and without selecting the callee. When an
int return is spilled through X0, inspect the last definition on every
normal exit. A W0 write zeros its high word; a C prototype does not.
Keep a mixed W0/X0 negative test and a true 64-bit guest exit code.
For a wrapper forwarding a typed W0 result, separate the source type
from the zero-extended X0 carrier. Check every return against the same
call-bound extension. Recheck with a later W0 replacement and an ORR
setting bit 32. Compile the three C outputs both unoptimized and optimized
and include a callee result with bit 31 set.

For a wider range audit, first enumerate every exception and alternatives
row independently. Compare sites and merged replacement intervals, then
the instruction PCs owned by each CFG. Do not count a callback target as
storage. Even an unmodelled callback invalidates a proof of fixed bytes at
its site. Empty macro expansions do not reserve a word. Account for
physical replay separately from ordinary reachability: padding, an SB
after ERET, and a fault-only continuation are three different cases.

* Walk the exception records again at each reached fixup. Older kernels
  can fault a second time in `.fixup`. Check the graph from each physical
  fault PC, not just the set of possible destinations: two PCs may share
  a landing pad. Keep disconnected fixups out of the main byte extent.
  Verify the C API, CLI JSON and DOT edges as well as the emitted C;
  replay of assembly alone does not prove the graph contains these blocks.
  A nearby cold fragment or the end label of a protected interval is not
  an independent entry without additional evidence.
* Match `hyp-stub.S`, `hyp-entry.S`, `host.S` and `entry.S` against the
  **same build**. Check the active VBAR slot's transfer as well as the
  symbol spelling. A 128-byte slot need not use all its bytes. Compare the
  final transfer to the symbol size before assuming a whole page. A short
  unwind record must not erase the rest of a proved array.
* For KPTI exclude the empty half of **each** table, retain BL's LR write
  without a synthetic call and check each EL0 cleanup root at slot + 4.
  Check the page operand of ADRP separately from the resolved address;
  a rebased first page can start outside the mapped input.
* On kernels using `entry_handler`, check all 16 branches out of
  `vectors`, not just the slot array. A local STT_NOTYPE save frame
  calls the corresponding `*_handler` with SP and branches to
  `ret_to_kernel` or `ret_to_user`. Check the GPR pairs, compat W0
  normalization and any DIT prefix. A different callee, swapped slot or
  patched transfer must not establish this contract. Reassemble the
  original callback records even when their fallthrough is not part of
  the static path. Count the post-ERET barrier separately.
* For an exception window inside `__guest_enter`, select the inner
  `__guest_exit` separately. Neither endpoint of the ISB window is a
  function. Resolve each signed table field from its **own** address and
  check that both PCs reach the same fixup after the ordinary RET. A
  correct extent and emitted table do not prove the fixup is in the CFG.
  Check the two exceptional predecessors, the normal return and the last
  instruction of the fixup independently. Exercise the RAS alternative
  with zero and nonzero status and compare where it writes the result.
* Test the outer guest entry, inner exit, run and debug-switch functions
  both alone and in a single unit. Compare the register actually passed
  with the registers saved for a later host restore. Check the low and
  high parts of the exit code separately. Verify the PAC/SCS frame and
  both debug-switch field accesses before naming an anonymous pair.
* For a masked switch followed by a branch to the next function, try
  both guard orientations. For each, vary the mask, comparison, alternative
  and a second path into the default. Proving one edge infeasible does
  not authorize removing another entry. In the VGIC pair, count all
  indexed system-register accesses and preserve the genuine helper call.
* Match an EFI callback to the BLR that consumes the argument on every
  incoming path. Check references, not just raw pointer values, at a
  different load base. A direct optimized BL can pass fewer live words
  than an indirect callback; do not manufacture operands to match the
  indirect prototype. Distinguish separately addressed stack outputs
  from real zero-valued stack arguments.
* On CPU resume, distinguish PC-relative constants from the block ending
  in the register branch. Check `enter_vhe` against its last real transfer,
  not the padding before the next entry. Keep a fallthrough case as a
  negative control. For EFI, relocate the image and its transfer target
  independently; `_text` at address zero is not a null pointer.
* Compare displaced instructions in stripped Image and unstripped ELF.
  LLD can put STT_FUNC on an erratum fragment. Require a local label, a
  matching ADRP and access register, and the exact B out / B back to the
  next instruction. Preserve independent aliases. A BL or a different
  rejoin is not this pattern. Check the enclosing function's instruction
  set, not just disappearance of a synthetic entry.
* BTI c after an indirect jump may start an executable switch slot.
  Confirm the bounded selector and both joins before classifying it.
  Compare the individual target addresses, not just the table length.
  Include an out-of-range lane, an alternate predecessor and a late
  clobber as negatives; never turn an unproved path into a default edge.
* For a host exit, follow the context save through X29, the X18 single
  transfer, the restore starting at X8 on panic, and the context-free
  branch to ERET. Check the end of the speculation barrier in both
  forms. A forward SMC that saves its context in X18 can transfer X0–X17
  in both directions. It does not have the ordinary SMCCC return shape.
* For LDTR/STTR, exclusives and AT, force both outcomes. Check the
  effective address, width, loaded value, error register, writes and
  resumption PC. A missing switch case can drop an entire set of rows.
  In a split copy helper, verify ownership through the actual rejoin;
  do not fill the gap up to the next symbol.
* Check the instructions at the rejoin even if neither arm branches.
  A single NOP can be replaced by an immediate PAN, UAO, TCO or DIT write.
  Preserve the original path and the capability choice on both normal and
  fault completion. Check both PREL32 fields after relinking. Assemble TCO
  with `+memtag` (for example `-march=armv8.5-a+memtag`); newer architecture
  levels alone need not enable that extension. Keep wrong-width, non-NOP
  and reserved-immediate cases as negative controls.
* Check non-branching maintenance records too. A second TLBI after a DSB
  can repeat the *same* invalidation and register. Compare the ordered
  stream (including the operand), not a set of unique instructions.
  Exercise both versions of DC and IC and both barrier forms. A NOP arm
  still has a continuation; replacement bytes are not an extra entry.
  Compile with `-Werror=asm-operand-widths`: constant propagation to zero
  must not turn an Xt operand into a W register. Patch **every** compiled
  selector for the capability, including copies made by optimization.
  When the optimized route retains fewer sites, verify the original
  comparison and both linked symbol addresses before accepting the fold.
  A replay of the system instruction stream does not prove hardware
  TLB or cache behavior.
* A change in ordering alone is not a branch. For LDR to LDAR and LDAR
  to LDAPR, check the zero offset, access width, Rn and Rt on **both**
  words. Require unique ownership of site and storage. Try a duplicate
  owner, an overlapping range and a byte edit of each word or the table.
  Include a second valid copy whose instructions have no patch model.
  It still owns the overlapping bytes. An adjacent copy remains independent.
  Keep one read, even if its result is discarded. Compare the two linked
  instructions and both PREL32 relocations after compiling each C route.
  Exercise all four scalar widths, with the patch enabled and disabled.
  A value replay verifies access and data flow, not hardware ordering.
* In optimized LLVMC, freeze the captured load and a comparison derived
  from it. Keep one read on each path. Invalid capability, result width,
  side effects or an undefined address must still fail. Run
  `LLVMCVoidAnalysis.FreezeOfLinuxAlternativeLoadCapturesOneRead`.
  If raw and emitted site counts differ, compare paths first: LLVM can
  move identical reads from two exclusive arms before their branch, and
  HighC can print the same shared tail on both arms of a returning WARN.
* Inspect the first call after a patched load. Verify its source arity
  **and** the incoming argument registers on execution. A missing argument
  can still reach the callee by accident if the compiler leaves that
  register untouched. Check an unmodified x1 through x3, a redefined
  argument and a call whose result is used. Keep register-only forwarding
  separate from proof about a stack slot.
* Test DAIF and ICC_PMR_EL1 on the save, condition and restore paths,
  including the Xt used by the replacement for an immediate MSR.
  A straight-line patch inside a leaf must not erase the boundary
  between two typed frames. Move the patch onto the hash or exit, or
  introduce a replacement RET, as negative controls.
* For boot paths check the width of the mode read, CurrentEL register,
  high flags, and the MMU-on arm in the actual build. Check the end of
  `__primary_switched` before accepting linker alignment as code.
  Treat KCFI words, CFI dispatch slots and executable aliases separately.
  An internal PACIASP on its own is not an independent entry.
* A CFI slot's B can target the same address as a linker boundary. Check
  the slot width and the independent callable alias or FDE, then compare
  standalone and batch CFGs. Never transfer the destination body into the
  slot. In typed hyp text compare the raw size with the linked function
  even if a known ABI already published an owner. Check the word before
  the next entry, branches to it, and alternate and exception records.
  A matched host body may differ in ADRP/ADD relocation fields only.
  Keep a targeted prefix executable until the guard is proved by LowIR.
* For a stackless `mov Xn, lr; ... bl ...; ret Xn` check the instruction
  bytes, every intervening call and each possible incoming edge. Test a
  Wn or W30 overwrite on just one path, an SP reference, another entry,
  a patched byte and a BR instead of RET. Compare the caller's argument
  setup too: a correct private body alone does not prove an ordinary C ABI.

Run the full `NeverDArm64LinuxAlternatives` CTest label, including Ranges,
KVM, EL1Vectors, HypInit and EFIHandoff. For real Image/vmlinux pairs,
record the input digests,
the entry list, PC coverage and per-route C failures. Relink the three
projections at O0 and O2 before comparing bytes and PREL fields. Keep
the original address, relocated symbol address and offset distinct.
Report projection coverage, reassembly and execution as separate counts.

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
For the two allocation attempts in `__page_frag_cache_refill`, keep the
nodemask in X3. A non-NUMA kernel can omit preferred_nid in X2. Check the
whole allocator CFG, including calls to `gfp_zone`, 5.10's
`current_alloc_flags` and `static_key_count`. A known helper's parameter
list bounds what it can read, not what it overwrites. Retain a supplied
node and test both an unknown helper and a later read of X2.
Override the inner helper's inputs at a single call site and by callee
address. Neither case may reuse its ordinary input bound to discard X2.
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

Audit unresolved `BR` instructions even in zero-sized raw symbols. Compare
the reachable instruction PCs and the **ordered** table slots with the
paired ELF. Correct start and end addresses can still conceal missing
cases. For `CCMP`, check both flags on the fallback (C=1, Z=0 excludes
LS). For a W copy reached by LS-taken and HI-fallthrough paths, prove the
same bound on both and exclude a third predecessor. A repeated extraction
must read the same unchanged field, not merely the same register number.
For a private entry, check the entire entry-to-dispatch interval and every
caller, including the nonzero condition before a masked RBIT/CLZ.
Check incoming edges to the **middle** of the caller proof as well. A
branch to the caller entry still executes the mask; a branch past it does
not. Inspect replacement words on non-branch definitions. A comparison of
Wn cannot bound a later Xn load unless all reaching definitions prove the
high half. When the value comes from a spill, test a write to just the high
half and the final byte of the largest indexed write. Keep unknown or
escaping destinations conservative.

For a rotated loop inspect all preheaders, the initial branch that skips
the step, every latch and the last case. For a second switch on `i - k`,
require `IndexDomainAuthenticated` on the first table and reconstruct the
exact suffix that can fall through. Check dynamic patches over the selector
definitions, not just branches. Recompile all three C outputs and compare
ordered effects for each selector, including the final slot.

Repeat a single-entry test in a multi-function module with writable table
storage. If only the batch loses edges, compare the recovered slots before
and after module arbitration. A dense slot list must not spend one physical
index record per byte. Inspect the branch register on the normal case edge
separately from exception edges, later address calculations, independent
pointer arguments and one-past global references. Do not mark the whole
section immutable or raise the proof budget to make a batch pass.

When an unrelated callback store vetoes the dispatch, inspect both lanes
of STP on every predecessor. Compare relaxed ADR against unrelaxed
ADRP/ADD and verify each target in the flat text index and the linked
module's entries. Test a missing low half, a clobber, a new entry between
the two instructions, incoming patch and exception edges, and overlap
with either lane's target. For calls, distinguish uncertainty in a
rootless frame argument from uncertainty in the pointer itself. Both
controls are in `ModuleJumpTableBudget.CallbackAddressesStaySeparateFromUnknownArguments`.

If slots may change, test the **loaded offset** not just the original
selector. Include a caller that writes the table before dispatch, repeated
offsets, high-bit byte and halfword values, signed word offsets, and a
changed value outside the proven set. The last must still fail visibly.
Verify the exact load occurrence after conversion and the stored bytes
after relinking. Compare a legitimate default trap separately from an
unconditional trap that replaced every case.

For a shared printk exit verify the selected body's BTF definition and
every return path. A later W0/X0 assignment is not a residual call result.
Check co-located aliases and duplicate names in the original compressed
labels, including labels not published as functions. For format pointers
check %s versus %p, a second reader or explicit owner, overlapping string
suffixes and relocation at another base. Do not shrink the owner based
only on printable initial bytes.

For an indexed `%s` table, compare the linker-delimited RELR words with
the paired ELF section. Validate every selected slot at the linked base;
repeat at a second load address and relink the C at a third. Include an
orphan bitmap, repeated anchor, missing bit, scalar consumer and a later
stack reload as negative tests. A shared outgoing store address in two
branches is not proof that there were two stack allocations. Check for
reads or escapes before counting a spill as a copy of the call argument.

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

Run `check_kvm_range_calls` against both encodings. Include separate BTF
IDs for the same opaque first parameter. Change a member offset and then
a different pointer parameter: neither change can justify a shorter call.
Do not infer member types from this receiver exception.

Run `check_btf_call_joins` when changing shared-exit result inference.
Compare Image and ELF in HighC, LLVMC and LLVMC-O0. Check both status and
cleanup paths, explicit W0 rewrites, indirect calls, input width conflicts
and missing or duplicate BTF. For anonymous Image entries, vary PAC keys,
aliases, homonyms and interior labels. Assert that no new function name
appears and that all calls and stores survive.

For KCFI resumes, compare each entry's decoded PC set and table targets,
not just exit counts. Run
`AArch64GuardCoverage.CheckedBreakKeepsOnlyAPrivateDispatchSpill`.
Trace both the type and target as possible escaping pointers. Perturb the
upper word of the spill, each guard instruction and the destination of a
VHE per-CPU read. Keep unrelated cases, the actual BRK, and the original
call. Inspect O0 for hidden state traps inside the type argument itself.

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

In the verified PE stub compare each missing start **and its end** with
the matching ELF, including gaps between reachable calls. Exercise both
an unmarked framed helper and a leaf with multiple exits. Corrupt a frame
spill through a copy of FP, add an incoming edge or a page-relative data
reference, and move the only call to the following entry inside the gap.
None may justify a new split. Test a lone RET with and without a real call
separately. If an equivalent RET has no independent reference in the raw
image, keep it unclassified rather than importing another build's symbol.
Run `scripts/tests/test_arm64_linux_efi.py` and compare plain HighC and
both LLVMC optimization levels at a second load base as well.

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
With and without `__split_text_start/end`, check incoming edges to the
interior too. A second owner, a BL or a callable alias can invalidate the
entire fragment. Distinguish CBZ Xn from BL, and a type word between frames
from a branch. Attribute alternative edges to their installed instruction,
not to the storage address. Include a static key initially encoded as NOP.
Verify both `funcs` and explicit selection: declining a naked continuation
does not by itself prove a new callable entry.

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

## Machine accesses at absolute zero

If the original code selects a null base and then dereferences it, check
the address operand before C emission. Do not substitute a return or trap
based on a null constant. Compare both mapped and unmapped page zero with
the original instruction, including write bytes and the faulting path, in
HighC, LLVMC and LLVMC O0 recompiled at O0 and O2. Retain ordinary
accesses through a register, including stores of the value zero. Check the
negative controls for image aliases and non-default address spaces before
widening the rule. Run the `check_kernel_absolute_zero` regression in
`scripts/tests/test_arm64_linux_alternatives.py`.

## Call contracts and return registers

When a callback appears to consume or return X0, compare a single-entry
export with an export including its callers. For the DMA rebalance observer
check the source contract, the lack of a result consumer and unrelated
residual helper returns. A known prototype does not prove a function extent.
Keep the unnamed, non-kernel and actual return cases as controls.
Run `check_dma_rebalance` and `check_hoisted_kernel_pointer` in
`scripts/tests/test_arm64_linux_alternatives.py`.

A loop may keep a mask pointer in a callee-saved register even if only the
callee reads the object. Check the address at the first and subsequent calls
after moving the image data. Follow whole-word copies and selects, not
arithmetic inputs, narrow values, fragments or same-bit integers. Reuse the
image owner's extent instead of manufacturing a separate cell for every
suffix. Run `CImageObjects.KernelRODataArgumentsKeepTheirImageOwner` and
`CImageObjects.KernelCallEscapesAnAnonymousLinkedDataRecord`. Compare both
loaders and all three exports, at O0 and O2, with empty and nonempty masks;
check call arguments and per-CPU stores, not just the final return.

For list validation, separate the controller's C type from the machine
definition it consumes. A byte result does not define the rest of W0.
For an X0 spill, prove the W0 write (and thus X0 zero extension) on all
returning paths of the actual callee. Test a partial or missing definition,
a patched callee and a conflicting alias. Never widen other narrow results
by analogy. An observer called after the update need not consume the flag.

For an early exit before the first scalar use (for example,
`__audit_uring_entry`), check the unique void prototype in **this** image
and the exact W0 mask on the single-entry work arm. The bypass and the
last helper's register are not results. A wider live-in, an unmasked
read or forwarding W0 to an unknown call invalidates narrowing. Keep the
negative cases in `check_guarded_scalar_observer` and the separate clock
and syscall prototypes in `check_split_void_exits`. A known signature
does not certify a function extent. For execution, derive the task
register from the actual MRS and the context layout from matching types;
poison the other register and upper bytes, compare the timestamp
destination, context writes and bypass on all three outputs.

Run `check_narrow_result_spill`, `check_btf_checked_record`,
`check_btf_record_cleanup` and `check_legacy_list_release` on both loaders.
Distinguish no BTF from a contradictory definition. Check an unused owner
in X0 with a record in X1, and a single saved receiver whose list field and
release callback use that same receiver. Change each origin separately.
Exercise both validation outcomes, the bypass and last reference, and
null and non-null release callbacks in all three C modes. Compare callback
arguments and list bytes at each call as well as on return. Check automatic
`funcs` ownership independently of the name printed for an explicit query.

Run `check_loop_call_entry` for entry words whose only first-use is a
loop call. Check the first invocation and the carried value separately.
Replace the initial word with a constant, then with a clobbering call.
Only the untouched path can add a parameter. In all three C exports
check the argument count and the backedge, not just absence of a trap.

For raw images, check the complete compressed kallsyms token, even when
it extends past a common prefix (for example `Trandom_init_` or
`Tsynchronize_`). Compare the bound call with the ELF body. For
`kvm_hyp_init_protection`, check whether the incoming W0 is read or
definitely overwritten before use; do not select a prototype by release.
When adding a named routine, test a first dictionary token extending well
past the initial letter. A one-byte prefix may pass a different name's
filter by accident. Compare a flat Image against its paired ELF with the
same function selected alone and as a callee. Include both an unrelated
LL/SC retry or LSE operation and one that replaces an argument register.
Check the width and the actual use of the replaced value, not just arity.

For CFI, distinguish the two-pointer check from the three-pointer
callback. Only give a jump slot the callback contract after verifying
the branch destination. Test the same slot aimed at an unrelated body.
For local callbacks, check full dot and dollar linkage hashes and a short
lookalike. Do not infer a return from the final X0 in a void callback, or
confuse an older tasklet's unsigned-long data with a new tasklet pointer.

Check the dispatcher `__cfi_check(uint64_t, void *, void *)` separately
from `__cfi_check_fail(void *, void *)`. A handler can return in permissive
builds. Compare a proved terminal call and a returning call with an
observable store. Retain the call itself, and do not promote termination
at one site to a declaration for all sites. Compile HighC with
`-Wuninitialized -Wsometimes-uninitialized`; a new fallthrough into a
shared label can expose a value defined only on another path.

Repeat the caller alone, with its slot and target, and after enough unrelated
wrappers to exhaust the normal transitive reads. Check plain B and BTI+B,
a caller that passes X0 through BL, and another that adjusts X0 before calling
the same consumer. Include unused leading registers, an explicit X1 setup,
an overwritten next word, an indirect call and a constant-returning target.
Inspect both the actual arguments and uses of any out-pointers, not just the
prototype. Recompile all three C views. Bind declared external original-image
storage to its actual bytes; never use a function stub for a data symbol.
For a faultable load, compare normal execution and the fixup reached through
each binary's own exception table, including the call after the join.

A large C result can leave a helper's count, a pointer into the caller's
frame, or a consumed scalar in X0. Compare the result bytes at the incoming
X8, not the value of that scratch register. Check the same function as a
root and as an omitted callee. For a BTF result, follow typedefs and
qualifiers but never a pointer. A wide FP aggregate is not sufficient:
corroborate the result with actual writes or forwarding to a constructor.
For a nested call, distinguish a local temporary from the real result
slot. Exercise an intervening MRS to X9 **and** one that overwrites X8.
Retain negative controls for missing or ambiguous names, changing a real
W0 status after the call, and a caller consuming that status. Compare all
three views with `-Wreturn-stack-address` enabled.

Test the last direct writer both alone and under its constructor. A W0
scratch definition used in arithmetic is not necessarily a status. Check
the second argument against the actual store intervals and the declared
writable struct size. Mutate a gap, overlap, base writeback, extra live-in,
const pointee and genuine status. Run the same inputs with distinct X8 and
X1 destinations and check all bytes, including the guards on both sides.

For an early return on a narrow status, test the original load on the
returning arm even if no later expression uses it. A volatile pointee is
not a volatile pointer. Bind the access to the particular load and to
this image's own BTF, not a matching numeric type ID in another file.
At an intervening call, a proven unary receiver does not read W1, but
that does not prove a later use is dead. Check a second argument, a
forwarded W1, a delayed receiver save, and aliases of either definition.
At O0 and O2 compare every externally visible access, call arguments,
and written bytes. Report reordering of independent ordinary operations
separately from a missing volatile event; don't add barriers to fit a trace.

For traced MMIO, compare the image's BTF with `include/asm-generic/io.h`.
The pre-read has no value argument; the other hooks take the value before
the width in **bits**. The access site and the caller's return address are
distinct; an older hook may take only the site. Test with unselected hooks
and poison the caller-saved registers on return. A void post-write does not
define a C result, and a later W0 definition must still reach the caller.
Match a store by its SSA pointer, width and stored bits, not proximity to
the trace. Try a different address, high half, width and an intervening call.
Exercise both trace keys independently and apply the actual load replacement
from the alternatives table. Compare the access count, size, bytes, hook
arguments and order in HighC, LLVMC and LLVMC O0 after recompilation.

For a private register call, distinguish a read of W8 from an X8
aggregate-result address. Check incoming SIMD values, not just register
names: a definition of an alias can kill an input. A caller must prepare
the required values along the same path to the BL. Test a split setup,
an intervening call, a true result buffer and a noncontiguous leaf.
Compare separate selection with caller and target selected together.
Check a leaf that updates Q0 and Q1 in place with high-Q inputs. Recompile
all three views at O0 and O2 and compare the machine words, including the
setup and the live results. For a detached dispatch, verify each relocated
target and its distance from the ADR anchor. Drop the target proof or move
a patch from a gap onto an emitted instruction as negative controls. Never
copy an unproved indirect edge or discard its continuation.
For Android HVC dispatch, verify the slot order against the **matching**
host table and handler sources. Do not import a neighbouring release's
arity or assume that every load between MOVZ and MOVK writes W0.

For no-argument RCU and printk helpers, keep caller arguments and result
widths separate from temporaries live across the call. Test a common
logging call with several incoming formats. Only fixed read-only formats
prove an argument count; retain real extra conversions. Check that
`ftrace_dump` receives the 32-bit mode, while a similarly named function
can still have an unrelated signature.

Inspect each predecessor's outgoing stack bytes at a call join, including
partial W stores into an earlier X slot. An initialized low lane is not
proof of the high lane's value. Check the complete format, table slot
and pointee against `__ro_after_init` before using image bytes as fixed
evidence. Recompile the resulting prototypes and bodies together: in
`ext4_compat_ioctl`, for example, a parameter named `file` must not hide a
typedef needed in a later cast. Check both debug and source prototypes.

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

Check a suspected missing function both alone and with the same neighbours
as the failing export. Compare the requested entry list with the three
emission manifests, including skipped entries and diagnostics. For an
imprecise VBAR source at a join, inspect *both* predecessors and the
installed alternative. A B/NOP selector can precede a scheduled stack
guard load. Change the load to clobber the vector register (including its
W view), add an independent entry, or change the replacement to write a
register: none of those cases proves a vector-table bound. Recheck the
other jump tables in the batch, not just the vector installer.

If selecting a KVM initializer changes a different routine's recovered
arity, compare the pre- and post-arbitration jump tables. Check the link
address, linear mapping and `kern_hyp_va` callback as *aliases of storage*,
not as equal pointer values. Validate both translation words, the tied
register, the x4 move and any intervening SMCCC hint. A shifted argument,
another entry or a second unbounded publication must not inherit that
proof. Re-run the same selection on both Image and vmlinux: a separate
ELF relocation can still point at the first byte after a table.

Compare the normalized instruction sets for each paired Image and ELF
entry, not just the number of functions or recovered tables. A switch
may lose an entire subgraph without losing its entry. For dense tables
compare the physical slot order, repeated targets, and unresolved branches
before and after adding unrelated sized symbols. Charge indexed work only
when the entry and whole-instruction checks use that image's owner index.
Never combine two neighboring extents into one instruction owner or raise
the proof budget to conceal a full inventory scan.

For VGIC dispatch check the latch, bias and suffix against the **whole**
lifted instruction. A non-flag-setting ADD/SUB need not copy its inputs;
do not use the old flag-copy count or a fixed sequence number as proof.
Check W-to-X zero extension and its actual use sequence, and reject a
flag update or mismatched width. Compare the reachable PC set and unsafe
exits even when lift coverage says complete. On arithmetic lifter changes
also run the counter-read / self-XOR / SP-add / XZR-load dependency case.

When only the paired ELF still rejects the table, follow the relocation
back to its field. For trace eval maps verify both linker bounds, the
pointer and row symbols, both field relocations, the system string and
the independently linked event probe. `TRACE_DEFINE_ENUM` uses the bare
token; `TRACE_DEFINE_SIZEOF` uses the same symbol suffix but the full
`sizeof(type)` spelling. Change the type, size, terminator and provenance
in separate negative tests. Never exempt arbitrary one-past pointers.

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
so an unchecked lookup can change the result between builds. Keep the
existing raw-call contract for an unproved selector.

Check the three signatures separately for the nVHE PSCI relay: a boolean
host handler (context, optionally a u32 ID), a word-returning 0.2 handler
and a signed CPU_ON result. Each can issue a four-input SMC. On a reset
path, firmware cleanup takes no arguments even if X1 is live. Run the
host alone and with both callees. A replacement before the relay bounds
the preceding vector, not the rest of nVHE. In a raw Image without names
compare the paired ELF call targets, context transfers, guarded CPU table
loads and return slots. Redirect one call or put its selector in replacement
storage: the proof must fail without creating a function or a symbol.
For the corresponding ticket lock, rebase the containing data and check
both the exclusive loop and the LSE alternative use the relocated address.

Check declarations and callers of `cpu_idle_poll` for no
parameters. Select `do_idle` alone and compare the call's return contract
against the poll body. Follow x0 after the final trace and IRQ operations.

When a KVM SMCCC result appears uninitialized in emitted C, check **both**
the definition and every incoming edge. In particular an invented X5–X7
input may have introduced a non-returning diagnostic ahead of the real
definition. Never initialize the result to zero or remove that diagnostic
instead of proving the input contract. Check guest UID and KVM feature
queries with both conduits, including an unrelated vendor as a negative
control. For a version-dependent private service, compare `DECLARE_REG`
in the matching `arch/arm64/kvm/hyp/nvhe/hyp-main.c` with the linked
handler's saved-context LDR/LDPs, not its name, release or ordinal alone.
Keep the actual selector including its SVE hint. Require a complete input
prefix and reject holes, stale base registers and out-of-body guards.
Check the result separately: an isolated wrapper that tests X0 and then
moves W1 to W0 must return the low word of the second output on both the
normal and WARN-resume paths. Also check X2/X3 and leave an unobserved
X0 alone as a negative control. A void function with correct HVC inputs
does not satisfy the secondary-output test.
Run `check_kvm_guest_queries`, `check_kvm_handler_inputs` and
`check_kvm_call_context` in the arm64 Linux alternatives suite. Verify
HighC, LLVMC and LLVMC O0, including use of X3 as a result when it was
not an input.

For a split HVC selector, decompile the caller alone, then alongside the
wrapper and its callee. Compare the register operands at the original BL,
the wrapper's MedIR parameters and the tied HVC inputs separately. For
example, a memslot flush can call a range helper with three arguments and
a full flush with one. Eight arguments or a missing-state trap only when
the helper is omitted points to signature recovery, not function bounds.
Use the same service proof for both source views; verify that the memo
does not reuse it in a machine conversion or vice versa. Keep a wrapper
that reads X7 to prepare a lower HVC register as a negative control.

For a value live across a list check, compare the exact saves and restores
of x9 through x15 with `include/linux/list.h` in the matched build.
`CONFIG_DEBUG_LIST` can change the calling convention. Remove a restore
in the fixture and require the unknown-state diagnostic to return.

Do not classify a KVM service by its immediate alone. The guest-facing
`ARM_SMCCC_KVM_FUNC_*` numbers in `include/linux/arm-smccc.h` overlap
the host's private nVHE slots. A guest mapping call still supplies the
physical address and attributes when the same Image contains a private
table with a shorter entry. Compare HVC and SMC, including reserved zero
arguments and input-only X4-X6. Test an unknown guest selector overlapping
a known private slot. For private handlers, match saved-register reads
against the corresponding `hyp-main.c` and leave variable widths untyped.
Track the saved host context through copies, paired loads and base
writeback. A following LDUR may use a negative offset from the updated
base. Do not count stores by `hyp_reqs_smccc_encode` or `errno_to_smccc` as
incoming registers. Compare KMI variants separately: the same handler
name can gain a parameter even within a major.minor release. Verify the
caller's caller too. In particular, a selector-only sync must not give
`handle_exit` six extra parameters when exported with the vCPU run loop.

When a work item finishes with a call on a stack-resident context, check
the callee's declaration even if it compiled down to RET. Recompile all
three outputs with return-stack-address diagnostics enabled. A returned
pointer into that frame must not be hidden by changing the return type
without confirming the incoming context, last call and consuming code.

For an outlined page-table setter, compare the original four-argument
form with a build retaining only the slot and descriptor. Require the body
to consume the incoming words before any opaque call. The upper bound on
tag synchronization inputs is not a fixed prototype. Include callers both
with and without the stage-2 memory attribute wrapper selected. Use a
nonzero high half and a noncanonical low byte for its second argument;
the actual transfer into X2, not the source-level boolean, decides whether
to retain the whole word or zero-extend a W register.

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

For the device loggers in `drivers/base/core.c`, X0 is a device pointer
and X1 is the format. Do not use the integer prefix of `binder_debug`.
Check every incoming literal, including both arms of a CSEL before a
common block. Keep the widest needed suffix and retain unknown inputs
if an arm is dynamic or mutable. Verify the declaration and call in all
three projections, not just the disappearance of a missing-state trap.

A void device logger clobbers X0; it cannot supply the next call's
first argument. Check the cleanup routine's actual reads on every path
before allowing an empty first slot. Keep X1 in its own slot. A real
write to X0 after the logger wins. When X0 is read and no value is
available, check the diagnostic even at LLVMC -O0: lowering an unknown
to a frozen undef can silently supply a constant. Keep an integer
logger such as printk as the negative control.

Check kernel calls both alone and alongside their definitions. A libc
homonym is not ABI evidence in a kernel image. For example, the native
and compat getrusage wrappers pass current, who and the address of the
kernel buffer. Inspect the third argument, the kernel declaration and
the copy to userspace; a header for the two-argument libc function is
not a substitute. Run the same checks against the matching ELF.

For a GKI trace hook, compare the hook declaration, the actual call and
the wrapper's first use of X0. A wrapper specialized for a NULL payload
can set up *both* iterator arguments internally. Do not forward the
caller's stale X0 in that case. Require the existing all-path unread
proof and an exact hook contract: other hooks with the same prefix can
take different arguments. Vary the enabled CPU bit, the preemption
count and the incoming X0 independently; check the iterator arguments
and the counter writes, including when preemption is requested.

For a missing value near a replacement boundary, first compare the PCs in
the owning function. If they agree, inspect the next call and its ABI.
For example, `kvm_init_vector_slots(void)` needs neither the previous
status nor the high half of X0. In `drm_gtf_mode_complex` the two trailing
ints occupy separate slots, not two 64-bit values. For `mgmt_device_found`
check the halfword, pointer and byte in the incoming stack area against
`hci_core.h` and check for the extra timestamp in newer declarations.
Do not fill uninitialized padding or extend the caller to make it pass.

Compare source declarations with the actual live-ins and result writes.
With key notifications compiled out, `__key_link` can leave X0 unread.
Only an all-path unread proof and an undetermined SSA operand allow an
empty placeholder. X1 and X2 stay in place. Inspect the typed operation
before ABI recovery copies the operands into its summary. Test a supplied
X0 and a conditional X0 read as controls.

For a specialized `add_sibling_node_sorted`, require a W0 input and proof
that X1 is not forwarded. The source returns false on allocation failure;
an untested print count surviving to RET instead proves the boolean was
discarded. Never infer that from the symbol or a printk call alone. Check
an explicit W0 assignment, a retained list pointer and the alternate
acquire-load path. Relink the C at two bases and compare helper arguments,
non-frame writes and final list bytes for insertion, duplicate and failure.

For `cpuidle_select`, compare the two-argument
[4.16](https://github.com/torvalds/linux/blob/v4.16/drivers/cpuidle/cpuidle.c)
form with [4.17](https://github.com/torvalds/linux/blob/v4.17/drivers/cpuidle/cpuidle.c)
and later. In the latter, follow x2 from the stack byte initialized before
the call to the reload after it. A governor callback can change that byte.
Check all three arguments and the conditional call to
`tick_nohz_idle_retain_tick` in optimized LLVM C as well. With an omitted
output pointer the optimizer can fold the branch even when O0 retains it.

For an unknown X0 at an init-section join, check the actual callee
before changing function bounds. In `mm/sparse.c`, `sparse_init_nid`
takes the node ID and three word-sized values; `sparse_buffer_fini`
takes no parameters. Neither returns a value. Test both the empty and
nonempty buffer paths, including the final pointer clear. In a build
with an out-of-line `sparse_buffer_free`, the call takes the byte count;
in a build that calls `memblock_free` directly, check the address and
size against that build. Don't carry an older version's physical address
prototype across the change to the pointer API.

For a local buffer passed in x0, check whether the direct helper actually
preserves that register. A pointer to the caller's own temporary can then
reach RET without being a result (for example, a time conversion through
`set_normalized_timespec64`). Check the exact argument definition and the
entry-SP offset on every exit. Test the body alone and together with a
forwarding thunk. A consumer beyond the thunk, a fresh w0 after the call,
or an address in the outer frame must still have a value. Compare the
stores through the buffer and the final destination, not only the prototype.
At a shared exit, prove each incoming register independently. For a list
cursor, only equality to the local head at pointer width on the actual exit
edge establishes the address. Keep the load on the backedge. Invert the
condition, narrow the comparison to w0, and try a slot at entry SP as
negative controls. Check the call that consumes the result through a thunk.

When a one-byte helper result (for example a list check in
`__purge_vmap_area_lazy`) produces an LLVMC-O0 trap, follow the remaining
seven bytes from the call clobber through every PHI. A closed cycle is not
a read. Verify that a full-width return or other real user beyond that
cycle still fails on missing state. Run the emitted C at O0 and O2 and
check the helper's side effects and call count.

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
For `rcu_eqs_enter` and `rcu_eqs_exit`, a source boolean can disappear
in idle-only builds. Require the unread-register proof before omitting
it; repeat with a real read on just one path. Do not extend that rule to
clock PMU callbacks: an unused flags slot still belongs to their fixed
callback ABI, and only add returns a status. Compare the setup chain
both alone and in the same unit as its callees. Check lock sites on
both sides of the key update for accidentally forwarded X0 values.
For PCI fixups compare each pass with `drivers/pci/quirks.c`. Rebase
the table with its hook targets. Check the signed displacement from
each hook field, the shared end/start labels, an empty pass and the
disabled final pass. Compare hook order and device arguments, not just
the dispatcher's void result. Exercise both a slowpath guard and a
KCFI check with a negative type control. Keep timing calls and traps.
For the debug-register dispatchers compare all four banks, both ends of
each bank and the default path. The read returns a full word; the write
issues ISB even on the warning path. In the EFI runtime worker check the
zero-argument SIMD and map hooks in isolation and in a shared unit. The
flags save has a real result; the check does not.

For `cpuidle_reflect` and `efi_reboot`, check the actual guarded BLR.
The governor gets a pointer and a signed W1; the EFI reset callback gets
W0 and X1–X3. Neither defines X0 on return. Check the fast path, the CFI
slow path (including a W-only spill), ordinary and normalized KCFI, and
one mismatched type. Keep the original guard and BRK. A callback type is
not a symbol: emit both functions in one module as well as individually.
Check the call count and arguments after recompilation; a missing call
with a `bad source call` diagnostic can still compile without a warning.
For `update_process_times`, check the path that skips IRQ work and the
one that runs it. Preserve user mode across the calls and do not forward
X0 through a void scheduler or timer hook.

For a breakpoint or system instruction hook, derive the ESR width from
the exact checked prototype. Kernel backports can use either a word or
a long. The breakpoint hook takes the register frame first; the system
instruction hook takes it second. At an IRQ chip dispatch, distinguish
the incoming IRQ number from the full descriptor member pointer passed
to the chip, and distinguish a byte setter from a pointer getter. Exercise
a fast dispatch, the slow spill/reload, a missing method, a nonzero high
word and a mismatched KCFI ID. Keep the original exceptional edge.

For TProxy time-wait lookups, test a unit containing both caller and
callee as well as a standalone caller. Check the actual call, not just
the prototype or a successful compile. Preserve an unmodified transport
offset, a word-sized IPv4 address and the final stack argument. Exercise
both zero and nonzero redirect ports. Vary the upper half of a W register
carrying a logical 16-bit port through MOV, REV16 and paired spills.
For the inet lookup functions the optional hash table shifts later
arguments, including the stack boundary. Require an unambiguous matching
BTF declaration, including record identities, not a version or widths
alone. At relink, compare the address of a static hash table against the
matched symbol, even if the zero-filled storage extends past the file.

Recompile a batch **without a symbol listing** as well as a single entry.
A CSEL can choose between writable list heads before the first LDAR or
LDAPR. Rebase both heads, including the sentinel comparison; do not turn
the predicate into an address. Compare empty, nonmatching and matching
lists under both runtime choices. The listing alone can otherwise hide a
literal image address in C.

For `__efi_rt_asm_wrapper`, distinguish the two named arguments (target
and stringified service) from the five registers shifted by the assembly.
Use a service prototype only for an unchanged direct target and a complete
immutable name. At a shared BL, prove the same arity on **every** incoming
edge and recover X2 onward from the incoming definitions. Test different
arities, boot-writable names, and two equal-arity arms with no local setup
at the join. Never count the name as a printf format or pad to the largest
caller. Compare the worker alone and with the physical wrapper in HighC,
LLVMC and LLVMC-O0. Include the pointer-to-arguments and inline-arguments
layouts, a nonzero status, completion and the invalid-service path. In the
joint unit verify the real stack handoff, X18 restoration and the error
helper with a simulated firmware call; do not invoke host firmware.
In HighC put an unused literal **between** two anonymous, read-only
service names. The join must retain the two names, not the surrounding
data. Test actual storage bounds, not just the number of arguments.
Do not substitute a string for a named object, mutable storage, or
an address that also escapes to a non-text consumer.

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
For early relocation, distinguish the private `__relocate_kernel` in
`head.S` (X23 slide, sometimes X24 read **and written** across invocations)
from the C `__pi_relocate_kernel` (X0 slide). Match each body to its own
symbol extent. Execute the same RELA and RELR tables with fresh, unchanged
and changed prior slides as applicable. Compare register state, every
target word and unchanged bytes, not just the number of stores.
In the PI relocator, an empty-range check and the loop can materialize
the same linker address twice. Put the recompiled object both below and
above the mapped Image. Check the guard, cursor and end together: do not
iterate from an external symbol towards an unrelated local array. The
same boundary may also be one past the preceding table. An isolated
address with no walk must still resolve to the linker symbol.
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
