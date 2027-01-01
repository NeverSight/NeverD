//===- ConstantSlotCalls.cpp - Calls through constant pointers ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ConstantSlotCalls.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/MIPS/MIPSControlTarget.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ConstantCodeSlots.h"

#include <cstddef>
#include <optional>

namespace neverd {

void callConstantSlotsDirectly(const BinaryImage &Img, LowFunc &Func) {
  // A pointer of the first PowerPC64 ELF ABI names a descriptor, and the call
  // loads its other words too.  The calls of Apple's ARM64 code have their own
  // proof, whose receipt names the indirect call (immutableNativeCallTargets).
  // Canonical function addresses lose the mode tag of a Thumb or
  // compressed MIPS pointer. Keep the physical transfer in those modes.
  if (Img.IsRelocatable || !Func.hasCompleteInstructionLift() ||
      isPowerPC64ELFv1(Img.Arch) || hasCompressedMIPSCode(Img.Mode) ||
      (Img.Arch == Arch::ARM && Img.Mode != InstructionMode::Default) ||
      (Img.isMachO() && Img.Arch == Arch::AArch64))
    return;
  size_t Work = limits::kCallTargetSlotWork;
  LoadedCallSlotProof Proof;
  Proof.WorkRemaining = &Work;
  Proof.DirectCallBody = &Func;
  for (LowBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const LowOp &Call = Block.Ops[I];
      // A constant memory operand on x86 was handled at decode. A
      // constant input on other architectures need not name a slot.
      if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
          Call.Inputs[0].isConst() ||
          Call.Inputs[0].Size != Img.getPointerSize() ||
          Call.MemoryOrdering != NdMemoryOrdering::None ||
          Call.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      if (!Work)
        return;
      const auto Slot = loadedCallSlot(Func, Block, I, Call.Inputs[0], &Proof);
      const std::optional<va_t> Held =
          Slot ? constantCodeSlotTarget(Img, *Slot) : std::nullopt;
      const std::optional<va_t> Target =
          Held ? qualifiedMIPSCallTarget(Img, Block, I, *Held) : std::nullopt;
      if (!Target)
        continue;
      LowOp &Op = Block.Ops[I];
      Op.Opcode = NdOp::CALL;
      Op.Inputs[0] = NdVar::cst(*Target, Op.Inputs[0].Size);
    }
}

} // namespace neverd
