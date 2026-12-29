//===- CMemberCall.h - Calls through a member's function pointer ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the function type of a record's member tells of a call that goes
/// through it, for both C views.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CMEMBERCALL_H
#define NEVERD_LIB_BACKEND_C_CMEMBERCALL_H

#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cstdint>

namespace neverd {

/// Whether the first arguments of a call are the parameters \p Function
/// declares, each by itself, however many follow. A record travels in as many
/// registers as it needs or on the stack, a number wider than a register in
/// two, and a result in memory has its address passed first. \p Floating
/// tells, where the caller of this knows, which arguments travel in a floating
/// register. An ABI that counts those by themselves lists them behind the
/// others, so one the function only happened to leave set, of either kind, can
/// stand among the parameters.
inline bool passesParametersInTurn(const NdType &Function,
                                   uint16_t RegisterBytes,
                                   llvm::ArrayRef<bool> Floating = {}) {
  const TypeRef &Result = Function.RetType;
  if (!Result || (Result->Kind != NdTypeKind::Void &&
                  Result->accessClass() == NdAccessClass::Unknown))
    return false;
  int64_t Numbers = 0;
  for (const TypeRef &Type : Function.ParamTypes) {
    const NdAccessClass Class =
        Type ? Type->accessClass() : NdAccessClass::Unknown;
    if (Class == NdAccessClass::Unknown || !Type->Size ||
        Type->Size > RegisterBytes)
      return false;
    Numbers += Class == NdAccessClass::Floating;
  }
  const size_t First = std::min(Floating.size(), Function.ParamTypes.size());
  return !First || llvm::count(Floating.take_front(First), true) == Numbers;
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_CMEMBERCALL_H
