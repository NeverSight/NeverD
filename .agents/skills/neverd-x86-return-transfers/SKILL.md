---
name: neverd-x86-return-transfers
description: >
  Diagnose and fix how NeverD lifts and prints an x86 or x86-64 RET that
  does not return to its caller: `push label; ret` and `mov [esp], label;
  ret` jumps, a 16-bit LEAVE before RET, a return address the function
  overwrote, and stack probes that move their return address. Use when a
  function built with return tricks (packers, obfuscators, hand-written
  assembly) decompiles as a plain `return`, loses the code after the RET,
  shows a `neverd.not-decompiled` note about a RET, or prints the RET as an
  inline-assembly jump.
---

# NeverD x86 return transfers

A near RET pops its target from the slot the stack pointer points at. Only
when that slot holds the caller's return address is the RET a C `return`.
Every other RET is a jump, and NeverD must show the function and say where
the jump goes. Never refuse the whole function for one odd RET: the user
reads the rest of its code, and obfuscated binaries use these tricks on
purpose.

## Who decides what

| Case | Owner | Result |
| --- | --- | --- |
| The slot holds a code address the RET's own block stored (`push label; ret`, `mov [esp], label; ret`, `lea reg, label; push reg; ret`) | `CFGBuilder::classifyX86PushedReturns` and `rewriteX86PushedReturn` in [CFGBuilderX86PushedReturn.cpp](../../../lib/ir/low/X86/CFGBuilderX86PushedReturn.cpp) | A branch, whose target code the CFG decodes with the function, or a tail call where the target starts another function and the RET leaves the caller's return address on top |
| The stack pointer at the RET lies part of a slot off the return address (a 16-bit LEAVE after a 32-bit push) | `lowerX86ReturnTransfers` in [X86ReturnSlot.cpp](../../../lib/ir/med/X86/X86ReturnSlot.cpp) | The `X86ReturnTransfer` intrinsic on the popped word, read as the two whole slots it straddles, with the word's offset from the entry stack pointer |
| The RET pops a whole slot its block stored with a value that is not a copy of the return address | `lowerX86ReturnTransfers` | The `X86ReturnTransfer` intrinsic on the stored value |
| The slot holds a copy of the return address (`pop ecx; sub esp, n; push ecx; ret`, stack probes) | nothing changes | A return with the moved stack pointer |
| The RET pops a slot above the return address that the function never wrote (`add esp, 4; ret`) | not modelled | Still a plain return: no proof tells it from a fragment entered by a jump |

The stack offsets come from the shared LowIR model in
[LowStackOffsets.h](../../../lib/ir/low/LowStackOffsets.h)
(`solveStackOffsets`, `transferStackOffsets`, `mayWriteOwnReturnSlot`) and,
in MedIR, from `EntryStackOffsetProof`. Act only on positive proof: an exact
offset, the store in the RET's own block, nothing between that may write the
slot.

## How C prints a transfer

Both routes print the body as usual and, where the RET is, NeverD's x86
inline-assembly form for a control transfer C cannot spell, the same form the
Linux boot jump and UD0 use:

```c
    /* x86 ret at 0x4010E4 pops its target 2 bytes below the caller's return address */
    __asm__ volatile("jmp {*%0|%0}" : : "r"((uintptr_t)(target)) : "memory");
    __builtin_unreachable();
```

- The intrinsic never returns (IntrinsicTermination.h) but, like a far
  return, may resume the caller (`terminalMayResumeCaller`): a transfer exit
  proves no caller's continuation dead, so callers keep the code after the
  call.
- HighC: the intrinsic's call statement, printed by
  `renderX86ReturnTransfer` in
  [X86ReturnTransfer.cpp](../../../lib/backend/c/render/X86/X86ReturnTransfer.cpp).
- LLVM route: `MedLLVMX86Sideeffect` emits an inline-assembly call whose
  assembly comment carries the note
  ([X86ReturnTransferAsm.h](../../../include/neverd/backend/llvm/X86/X86ReturnTransferAsm.h)).
  The call returns and the block ends in a return, so LLVM's attribute
  inference never marks the function no-return and truncates its callers;
  the LLVM C writer reads the call back with `renderX86ReturnTransferCall`,
  prints `__builtin_unreachable()` and drops that return.
- The target names its parts: `__builtin_return_address(0)` for return
  address bytes (MedIR `ReturnAddressRead`), the saved register's entry value
  for a pushed frame pointer.

Do not print `__builtin_trap()` for these sites: the jump and its target are
known, so the C says so.

## Pitfalls

- The CFG has one node per instruction, and a jump the rewrite adds can
  split the RET's own block. `call next; ret` stores the RET's own address:
  the RET jumps to itself and then runs again on the slot above, so it is
  lifted as the release of its slot followed by the RET, with no branch (a
  branch to itself would print an endless loop). Code decoded at a label can
  also jump back to the RET past the store. `CFGBuilder::build` proves every
  rewritten RET again on each round's graph, and one whose proof no longer
  holds is lifted as a RET again for good, for `lowerX86ReturnTransfers`.
  Never keep a rewrite proved on an earlier graph.
- Do not carry a transfer in a new HighStmt expression field. Several HighIR
  passes list a statement's expressions field by field (frame store
  forwarding writes its rewrites back that way), so a new field loses its
  forwarded value and dead-code elimination removes what it reads. A call
  expression, which every pass handles, carries it safely.
- A function with no `ret` in LLVM IR is inferred no-return, and the callers'
  code after the call is deleted. Keep a return after a transfer that may
  resume the caller.
- Number the temporaries a MedIR pass adds after SSA from the converter's
  variable counter (`allocVarId`), which every temporary and register shares;
  a separate counter repeats identities SSA already uses.

## Verify

1. Assemble a probe with each case and link it without text relocations
   (`ld.lld -shared -Bsymbolic` or a static executable): a text relocation
   names every call target after its own site and hides what you test.
2. Decompile it on both routes (`neverd decompile` and `--llvm`) and alone
   (`--func=NAME`, where a refusal would fail the run). Check:
   - no `neverd.not-decompiled` note for the function;
   - a visible effect before the RET (a store) is printed before the jump;
   - a pushed local label decodes the code after the RET; a pushed function
     entry prints as a tail call of it;
   - callers keep the calls after the call: a transfer exit is not a
     no-return proof;
   - a balanced 16-bit frame and a moved return address stay returns.
3. Tests: `ELFFunctionListingTest.ARetOffTheReturnAddressJumpsToTheWordItPops`,
   `ELFFunctionListingTest.ARetOfAPushedLabelIsTheJumpItMakes`,
   `AdjacentCalls.ARetOfAPushedLabelIsProvedInTheGraphItsJumpGives`,
   `RegistrationThrowObject.DirectCallCanShareTheFinalReturn` and
   `X86ReturnSlot.*` in MedStackAlignmentTests.cpp. Run the whole-corpus A/B:
   every changed function must be a RET trick, never an ordinary epilogue.
