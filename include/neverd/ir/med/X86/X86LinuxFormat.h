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

/// The carrier planner and both C routes use the same fixed parameter
/// types. Do not classify a status word as a pointer based on its value.
inline TypeRef x86LinuxLoggerParameter(const X86LinuxPatchSites::Logger &Logger,
                                       unsigned Index, unsigned PointerBytes) {
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  if (Index + 1 == Logger.FixedCount ||
      (Logger.Form == Prefix::ModuleLine && !Index))
    return NdType::makePtr(NdType::makeInt(1, true));
  switch (Logger.Form) {
  case Prefix::ModuleLine:
    return NdType::makeInt(4, false);
  case Prefix::ContextInt:
    if (Index == 1)
      return NdType::makeInt(4, true);
    break;
  case Prefix::WaitFlag:
    return NdType::makeInt(1, false);
  case Prefix::Bounded:
    if (Index == 1)
      return NdType::makeInt(PointerBytes, false);
    break;
  case Prefix::Allocating:
    if (Index + 2 == Logger.FixedCount)
      return NdType::makeInt(4, false);
    break;
  case Prefix::Context:
    break;
  }
  return NdType::makePtr(NdType::makeVoid());
}

inline TypeRef x86LinuxLoggerResult(const X86LinuxPatchSites::Logger &Logger) {
  if (Logger.Form == X86LinuxPatchSites::Logger::Prefix::Allocating)
    return NdType::makePtr(NdType::makeInt(1, true));
  return Logger.ReturnsValue ? NdType::makeInt(4, true) : NdType::makeVoid();
}

inline TypeRef x86LinuxLoggerType(const X86LinuxPatchSites::Logger &Logger,
                                  unsigned PointerBytes) {
  std::vector<TypeRef> Params;
  Params.reserve(Logger.FixedCount);
  for (unsigned I = 0; I < Logger.FixedCount; ++I)
    Params.push_back(x86LinuxLoggerParameter(Logger, I, PointerBytes));
  return NdType::makeFunc(x86LinuxLoggerResult(Logger), std::move(Params),
                          types::CallingConvention::Unspecified,
                          /*Variadic=*/true);
}

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86LINUXFORMAT_H
