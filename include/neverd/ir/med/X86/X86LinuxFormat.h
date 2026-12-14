//===- X86LinuxFormat.h - Linked Linux variadic calls --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86LINUXFORMAT_H
#define NEVERD_IR_MED_X86_X86LINUXFORMAT_H

#include "neverd/ir/NdTypes.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include <utility>
#include <vector>

namespace neverd {

/// Only a stated, unchanged target owns this prefix. Do not infer one from
/// the number of operands at an individual call.
inline const X86LinuxPatchSites::Logger *
x86LinuxLogger(const BinaryImage *Image, va_t Target) {
  if (!Image || !Image->X86LinuxSites)
    return nullptr;
  const auto &Loggers = Image->X86LinuxSites->Loggers;
  const auto It = Loggers.find(Target);
  return It != Loggers.end() && !Image->functionHasBytePatch(Target)
             ? &It->second
             : nullptr;
}

/// Context pointers precede the format. The caller supplies the variable
/// arguments, not the save area of the linked callee.
inline TypeRef x86LinuxLoggerType(const X86LinuxPatchSites::Logger &Logger,
                                  unsigned PointerBytes) {
  std::vector<TypeRef> Params(Logger.FixedCount,
                              NdType::makePtr(NdType::makeVoid()));
  Params.back() = NdType::makePtr(NdType::makeInt(1, true));
  auto Result =
      Logger.ReturnsValue ? NdType::makeInt(4, true) : NdType::makeVoid();
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  if (Logger.Form == Prefix::Bounded)
    Params[Logger.FixedCount - 2] = NdType::makeInt(PointerBytes, false);
  else if (Logger.Form == Prefix::Allocating) {
    Params[Logger.FixedCount - 2] = NdType::makeInt(4, false);
    Result = Params.back();
  }
  return NdType::makeFunc(std::move(Result), std::move(Params),
                          types::CallingConvention::Unspecified,
                          /*Variadic=*/true);
}

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86LINUXFORMAT_H
