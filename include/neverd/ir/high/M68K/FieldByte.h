//===- FieldByte.h - M68K conditional field bytes ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the inputs of a conditional byte read or write in HighIR.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_M68K_FIELDBYTE_H
#define NEVERD_IR_HIGH_M68K_FIELDBYTE_H

#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/intrinsics/M68K/Memory.h"

namespace neverd::m68k {

inline bool validFieldByte(const HighExpr &E, Arch Target) {
  const auto Count = E.Operands.size();
  if (E.Kind != ExprKind::Call || (Count != 2 && Count != 3) ||
      !E.IntrinsicOutputs.empty())
    return false;
  for (unsigned I = 0; I < Count; ++I) {
    const auto &V = E.Operands[I];
    if (!V || !V->Type || (I && V->Type->Kind != NdTypeKind::Int))
      return false;
    if (V->Kind != ExprKind::Const)
      continue;
    if (I == 0
            ? !validConstantAddress(
                  V->ConstVal, V->ConstProvenance ==
                                   ConstantAddressProvenance::AddressFragment)
            : (isAddressProvenance(V->ConstProvenance) ||
               V->ConstVal > UINT8_MAX))
      return false;
  }
  const auto &Active = *E.Operands[1];
  FieldByteShape Shape{unsigned(Count),
                       E.Type ? unsigned(E.Type->Size) : 0,
                       E.Operands[0]->Type->Size,
                       Active.Type->Size,
                       Count == 3 ? unsigned(E.Operands[2]->Type->Size) : 0,
                       E.MemoryOrdering,
                       E.MemoryAddressSpace,
                       Active.Kind == ExprKind::Const
                           ? std::optional<uint64_t>(Active.ConstVal)
                           : std::nullopt};
  return Shape.valid(Target, E.IntrinsicId);
}

} // namespace neverd::m68k

#endif // NEVERD_IR_HIGH_M68K_FIELDBYTE_H
