---
name: neverd-aarch64-sve-brk
description: "Diagnose AArch64 SVE call-preservation ABI errors, lost physical Z/P/FFR writes or incorrect predicate counts in NeverD HighC and LLVMC. Use also for BRK immediates left in trap comments or lost continuations after BRK #0x800."
---

# AArch64 SVE and BRK in generated C

Start with the original instruction words and the function's owned extent.
Run `neverd decompile "$image" --func="$va"` for HighC, then add `--llvm` for
LLVMC. Use `--llvm --llvm-opt=O3` when checking an effect that optimization
could discard or merge. Save each output with `-o` in a scratch directory.
When looking for siblings in a raw image, limit opcode matches to executable
ranges and confirm function boundaries before counting a hit.

Run the matching commands below from the repository root with `build_dir`
set to an existing Release test build, for example `build_dir=build-release`.

## SVE register state and counts

On `SVE state has no supported call-preservation ABI`, inspect the original
calls, returns and register writes. Kernel helpers such as
`sve_load_from_fpsimd_state` and `sve_flush_live` expose physical register
state to their callers. A leaf can return through LR with a new value in Z8.
An ordinary C prologue and epilogue can save and restore D8 over the low
64 bits of that result. A self-move such as
`mov v8.16b, v8.16b` also clears the part of Z8 above bit 127.

Trace local scalable values and call clobbers through MedIR state admission.
For a physical register transfer, reuse the existing leaf proof. Both C routes
emit the verified body as a naked function to preserve its physical return.
The proof checks instruction coverage, position independence, internal
branch targets and the original return. A real call, a PC-relative literal,
a relocation in the body or an unproved return invalidates that proof. Keep
the ABI diagnostic for unsupported state crossing a call. Gate inspection of
original bytes on the existing vector candidates so ordinary scalar functions
skip the scan. If that gate changes, compare MedIR output and conversion CPU
time on the same scalar corpus. [SVE state admission](../../../lib/ir/med/AArch64/AArch64SVEState.cpp) · [Physical leaf recovery](../../../lib/ir/med/AArch64/AArch64SVEContextRestore.cpp) · [Candidate selection](../../../lib/ir/med/lower/LowToMed.cpp)

For a conditional upper-vector reset, trace each guard independently. A
branch can skip the Z clears without skipping the predicate clears. A
second guard may go straight to RET, preserving FFR on that edge only.
On every edge that reaches WRFFR, prove that its actual source predicate
was cleared locally after the last join. Move the first guard past that
clear as a negative control, leaving another predicate clear in place.
Exercise both arms, including a nonzero even flag, with several vector
lengths above 128 bits. Compare the untouched low lanes as well as the
upper lanes, P registers and old or new FFR.

For a preserved leaf, compile both emitted sources at `-O0` and `-O2` and
compare every byte of the function's machine code with the input. For an
execution check, seed the destination and upper lanes with distinct nonzero
values. Observe the affected Z/P registers, first-fault register (FFR) or
memory after return. Use more than one
vector length when the result depends on VL. For `CNTP`, choose predicates
whose intersection has three active lanes and check for three. When changing
count decoding, cover the governing and counted predicates, the SME2 PN form
and the encoded element width. For scalar saturating adjustments, exercise
the tied input at the limits of its W/X register view. [Count decoder](../../../include/neverd/ir/intrinsics/AArch64/AArch64SVECount.h) · [Register and count fixtures](../../../unittests/lift/aarch64/AArch64SVEVectorTests.cpp)

```sh
python3 scripts/build.py "$build_dir" --target NeverDAArch64SVEPredicateTests
ctest --test-dir "$build_dir" -C Release --no-tests=error --output-on-failure \
  -L '^NeverDAArch64SVEPredicateTests$' \
  -R 'CompleteRegisterFileRestore|PartialRegisterTransfers|UpperVectorClears|ConditionalUpperReset|CountsObserveLocalPredicates|SharedStateAdmissionRejectsCalls|BankTransfer'
```

For a full register-bank save or restore, inspect conditional FFR operations
after the last transfer. Preserve the tested register and bit in CBZ/TBZ
families; relocate only the branch target. A branch past the bank, an
external target or a skipped register invalidates the complete-bank proof.
Compare both FFR choices, including the predicate used as scratch and its
final value, at several vector lengths. The result of reassembling the body
is an independent check from the execution test.

### Linux vector-state declarations

Compare `arch/arm64/include/asm/{fpsimd,kvm_hyp}.h` with both
`kernel/entry-fpsimd.S` and `kvm/hyp/fpsimd.S` under `arch/arm64`.
Check the caller, not just the last write to X0:

- An FPCR comparison or a writeback cursor is not an integer return.
  Keep the real unsigned result of RDVL and RDSVL queries.
- Distinguish a VQ value merged into ZCR from an FFR guard. Check the
  encoded LEN mask and skip an unchanged register write. Two 5.15 builds
  can disagree on the mask, argument count and positions.
- For a guest helper that writes one to X2 before testing it, check the
  caller's W2 definition and the release's prototype. Linux 6.10 added an
  FFR argument without requiring the macro to use the incoming register.
  Check the nVHE symbol separately. Do not strip the prefix indiscriminately.
- Check the size in `neverd funcs --json` as well as the emitted body. In a
  raw Image the next kallsyms entry can be a page away. Reuse the length
  proved by the complete register-bank match, including its branch targets
  and final RET. Do not scan for the first RET or trim a patched or
  exception-bearing path. Compare the paired ELF's explicit function size
  independently. A missing name in the Image is not a zero-length function.
- For unnamed nVHE copies, verify both guest exits and the replacement
  storage after each exit before comparing the adjacent state macros. Keep
  the copy anonymous. A changed transfer or a patched instruction breaks
  the chain. Round-trip each generated save with the original restore and
  vice versa; using two generated helpers can hide a matching pair of bugs.

Run `scripts/tests/test_arm64_linux_kvm.py` on the Release CLI for both
raw and ELF fixtures. Compare the declaration and every reassembled
physical word for HighC, LLVMC and LLVMC-O0. Count a modeled system-register
trace separately from execution on a CPU with the required extensions.

## SME array-vector and lookup-table state

Trace ZA and ZT0 separately. A save/restore loop can use RDSVL, a W12-W15
selector and a backward branch. A second input can guard a single ZT0
transfer at the final pointer. Check the original instructions, not the
helper name or a particular ABI register. The ZA immediate contributes to
both the selected row and the scaled address. ZT0 has no row selector.
Neither instruction writes back its own base.

Keep the original transfer word and the register live-ins in LowIR.
Verify physical leaf admission in both projections; do not clear the
general rejection of unknown SME operands. Compile HighC and LLVMC
(including O0) and compare the complete text against the ELF function
size, not the gap to the next label, which may include CFI data. Exercise
the load/save pair with several streaming vector lengths, distinguishable
row contents, and a canary at the buffer end. Test the table path both
taken and skipped on an emulator with SME2 support. A working ZA path alone
does not demonstrate ZT0 support.

For inlined matrix transfers around calls, check the kernel's declared
`void (void)` entry, all decoded boundaries, both paths of each alternative
and the last branch (which can jump back into the body). Reject static keys,
byte patches and unowned gaps. Relink the physical frame at its original VA
and compare the full ELF extent plus each normalized alternatives record.
Count this as physical replay, not as a recovered portable C matrix ABI.

```sh
python3 scripts/build.py "$build_dir" --target NeverDAArch64DecodeValidityTests NeverDAArch64SVEPredicateTests
ctest --test-dir "$build_dir" -C Release --no-tests=error --output-on-failure \
  -R 'MatrixTransfersRetainTheirOperandClass|MatrixStateTransfersPreserveSelectorsAndTable|ZAOperandsRefuseSemantics'
```

## BRK payload and continuation

Track the unsigned imm16 and the control-flow edge separately. Linux uses
`#0x800` for both BUG and WARN. A WARN handler can resume. NeverD also admits
resumption for the debugger code `#0xf000`. Keep a successor when it belongs
to the function. An adjacent entry alone cannot establish that edge. Reuse
the same termination policy in decode, IR, no-return inference and ARM64 COFF
GS-wrapper recovery. [Termination policy](../../../include/neverd/ir/intrinsics/IntrinsicTermination.h) · [Linux arm64 handler](https://android.googlesource.com/kernel/common/+/0f531c5b36fd871903d976e41671594503801ffd/arch/arm64/kernel/traps.c)

For a resumable site, `__asm__ volatile("brk #0x800" ::: "memory");` keeps the
payload in the instruction and makes handler writes visible to later loads.
A comment on a generic trap loses the immediate on recompilation. Clang's
`__builtin_arm_trap` terminates the path. For a fatal site, carry the payload
in `llvm.aarch64.break` and retain the unreachable edge. Distinct constants
must survive optimization on distinct branches. When reading older LLVM IR,
honor the original trap contract and validated instruction annotation. Keep
synthetic failure diagnostics intact. [LLVM lowering](../../../lib/backend/llvm/AArch64/MedLLVMAArch64Sideeffect.cpp) · [C spelling](../../../include/neverd/backend/c/render/AArch64/AArch64BreakC.h) · [Legacy LLVM input](../../../lib/backend/c/LLVMC/LLVMCStmtWriter.cpp) · [Clang trap builtin](https://clang.llvm.org/docs/LanguageExtensions.html#builtin-arm-trap)

Use a resumed call to expose lost register state. Set W0 to 29 before
`brk #0x800`, then call a leaf that adds one. The observed result should be
30. Register argument setup survives the break, while outgoing stack slots
need fresh evidence. A returning handler that changes a memory word between
two loads tests the memory clobber. For a fatal control, compare the two
emitted BRK words on branches with different immediates after LLVM O3. [Call argument setup](../../../include/neverd/ir/med/IntrinsicShapes.h)

For a Linux KCFI break, check the comparison, skip edge and matching
indirect branch or call, not just the immediate. A handler can consume
both the target and the low word of the expected type. Decode their
registers from the BRK, verify both at the generated instruction, and
separately exercise success, a returning handler and a fatal handler.
Do not replace the breakpoint with a call, remove the comparison, or
classify all BRKs in that range as resumable. The two paths may share
argument setup only if the handler arm does nothing else and there is
no other predecessor. Run `check_cfi_breaks` and
`check_cfi_restored_argument` in the [arm64 Linux CLI suite](../../../scripts/tests/test_arm64_linux_alternatives.py)
against raw and ELF inputs. Include a clobbering call before an argument
restore and a negative control using the same register only for dispatch.

For a switch selector reloaded after a Linux warning, run
`check_warning_spill` in the arm64 Linux ranges test. Require a unique
unmodified warning record and an intact instruction, plus proof that the
spill stays private inside the live stack frame on the resumed path. Do
not treat the immediate alone as that proof or make the handler memory
transparent. Check duplicate records, a changed instruction, an escaped
slot and a spill below the interrupted SP as negative controls.

When changing payload decoding or encoding, exercise all 65,536 words of
the form `0xd4200000 | (imm16 << 5)`. Assemble the recovered BRK instructions
with an independent AArch64 assembler and compare the words.

```sh
python3 scripts/build.py "$build_dir" --target NeverDAArch64SystemCallSetupTests \
  NeverDResumableTrapBoundaryTests NeverDMachineInstructionTextTests
ctest --test-dir "$build_dir" -C Release --no-tests=error --output-on-failure \
  -R 'HighCPrintsTheInstruction|TypedAndLegacyBreakPayloads|DistinctFatalBreak|BothSourceRoutesPreserveLiveValues|ResumableBreakKeeps|SystemInstructionsKeepRegisterArguments'
```
