//===- ELFCalls.h - M68K object import calls -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bind System V pointer results and recognize a relocated import cell.
/// The loaded function can move between registers before the call.
/// Reading a linked image alone cannot supply its runtime address.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_M68K_ELFCALLS_H
#define NEVERD_LIB_IR_MED_LOWER_M68K_ELFCALLS_H

#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/lift/M68K/M68KRegisters.h"
#include "neverd/loader/BinaryImage.h"

#include <cstddef>
#include <cstdint>

namespace neverd::m68k {
/// The lifter names the integer result before a declaration is available.
/// A pointer signature selects A0 at both ends of the call. It does not
/// promise that the callee also copied the pointer to D0.
inline NdVar pointerResult(Arch A, BinaryFormat Format, uint64_t Register,
                           NdVar Operand) {
  const auto Carrier = NdVar::reg(PointerResult, sizeof(uint32_t));
  if (A != Arch::M68K || Format != BinaryFormat::ELF ||
      Register != PointerResult ||
      (Operand != NdVar::reg(data(0), sizeof(uint32_t)) && Operand != Carrier))
    throw LowToMedConversionError("inconsistent M68K pointer result carrier");
  return Carrier;
}

inline bool immutableImportSlot(const BinaryImage &Image,
                                const MedCallTarget &Target) {
  if (Image.Arch != Arch::M68K || Image.Format != BinaryFormat::ELF ||
      !Image.IsRelocatable || !Target.ThroughSlot ||
      !Target.addressesImage(Image.IsRelocatable) || (Target.Address & 1))
    return false;
  const auto It = Image.ImportStorageSlots.find(Target.Address);
  return It != Image.ImportStorageSlots.end() &&
         It->second.Evidence == ImportStorageEvidence::LoaderBind &&
         !It->second.Addend &&
         Image.readOnlyAfterRelocations(Target.Address, sizeof(uint32_t)) &&
         !importCalleeName(Image, Target.Address).empty();
}

// requireEven widens a 32-bit EA to the common intrinsic's 64-bit input.
// Return the original operand only for this exact producer and consumer.
inline const NdVar *checkedAddress(const LowBlock &Block, size_t Index) {
  if (!Index || Index >= Block.Ops.size())
    return nullptr;
  const auto &Check = Block.Ops[Index];
  if (Check.Opcode != NdOp::INTRINSIC || Check.NumInputs != 3 ||
      Check.Output.Size ||
      Check.Inputs[0] != NdVar::cst(uint64_t(Intrinsic::RequireAligned), 2) ||
      Check.MemoryOrdering != NdMemoryOrdering::None ||
      Check.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Check.Inputs[2].isConst() || Check.Inputs[2].Size != 8 ||
      Check.Inputs[2].Offset != sizeof(uint16_t))
    return nullptr;
  const auto &Extend = Block.Ops[Index - 1];
  if (Extend.Addr != Check.Addr || Extend.Opcode != NdOp::INT_ZEXT ||
      Extend.NumInputs != 1 || Extend.Inputs[0].Size != 4 ||
      !Extend.Output.isTemp() || Extend.Output.Size != 8 ||
      Extend.Output != Check.Inputs[1])
    return nullptr;
  return &Extend.Inputs[0];
}
} // namespace neverd::m68k

#endif // NEVERD_LIB_IR_MED_LOWER_M68K_ELFCALLS_H
