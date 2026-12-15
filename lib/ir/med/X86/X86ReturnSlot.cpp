//===- X86ReturnSlot.cpp - The slot an x86 RET pops -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Refuse a return whose RET pops a slot that straddles the caller's return
/// address.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86ReturnSlot.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedStackAlignment.h"

#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>

namespace neverd {

void requireX86ReturnSlots(const MedFunc &Func, Arch Architecture,
                           BinaryFormat Format) {
  if (Architecture != Arch::X86 && Architecture != Arch::X64)
    return;
  const TargetRegInfo &TRI = getTargetRegInfo(Architecture);
  const auto StackPointer = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.RegOff == TRI.StackPointer &&
           Value.Size == TRI.PointerSize;
  };
  std::optional<EntryStackOffsetProof> Proof;
  for (const MedBlock &Block : Func.Blocks) {
    const auto Return =
        std::find_if(Block.Ops.rbegin(), Block.Ops.rend(), [](const MedOp &Op) {
          return !Op.Dead && Op.Opcode == NdOp::RETURN;
        });
    if (Return == Block.Ops.rend())
      continue;
    // The stack pointer the RET pops at: the block's last definition of it
    // before the return, else the block's PHI of it.
    std::optional<MedVar> At;
    for (auto It = std::next(Return); It != Block.Ops.rend() && !At; ++It)
      if (!It->Dead && StackPointer(It->Output))
        At = It->Output;
    for (const PhiNode &Phi : Block.Phis)
      if (!At && StackPointer(Phi.Output))
        At = Phi.Output;
    if (!At)
      continue;
    if (!Proof)
      Proof.emplace(Func, Architecture, Format);
    const std::optional<int64_t> Offset = Proof->offset(*At);
    if (!Offset || *Offset % int64_t(TRI.PointerSize) == 0)
      continue;
    throw LowToMedConversionError(
        "x86 return at 0x" + llvm::utohexstr(Return->Addr) +
        " pops its target " + std::to_string(*Offset < 0 ? -*Offset : *Offset) +
        (*Offset < 0 ? " bytes below" : " bytes above") +
        " the caller's return address");
  }
}

} // namespace neverd
