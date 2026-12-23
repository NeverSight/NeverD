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

/// Clock lookup permits an absent device name; kobject_set_name_vargs
/// can retain the existing name with a null format. BTF detail loggers still
/// log the type, member or section without a message. Only an explicit
/// null in these interfaces proves there are no format operands.
inline bool x86LinuxNullMessage(const X86LinuxPatchSites::Logger *Logger,
                                va_t Format) {
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  return !Format && Logger &&
         (Logger->Form == Prefix::TypeDetail ||
          Logger->Form == Prefix::MemberDetail ||
          Logger->Form == Prefix::Clock || Logger->Form == Prefix::Kobject);
}

/// The carrier planner and both C routes use the same fixed parameter
/// types. Do not classify a status word as a pointer based on its value.
inline TypeRef x86LinuxLoggerParameter(const X86LinuxPatchSites::Logger &Logger,
                                       unsigned Index, unsigned PointerBytes) {
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  if (Index == Logger.formatIndex() ||
      (Logger.Form == Prefix::ModuleLine && !Index) ||
      (Logger.Form == Prefix::Predefined && (Index == 0 || Index == 2)) ||
      (Logger.Form == Prefix::Clock && Index == 1) ||
      (Logger.Form == Prefix::DynamicName && !Index))
    return NdType::makePtr(NdType::makeInt(1, true));
  switch (Logger.Form) {
  case Prefix::ModuleLine:
    return NdType::makeInt(4, false);
  case Prefix::Predefined:
    return NdType::makeInt(Index == 1 ? 4 : 2, false);
  case Prefix::Worker:
    return NdType::makeInt(4, Index + 2 != Logger.FixedCount);
  case Prefix::FacilityLevel:
    return NdType::makeInt(4, true);
  case Prefix::ContextInts:
  case Prefix::Audit:
    if (Index)
      return NdType::makeInt(4,
                             Logger.Form == Prefix::ContextInts || Index == 2);
    break;
  case Prefix::DynamicName:
  case Prefix::ContextInt:
    if (Index == 1)
      return NdType::makeInt(4, true);
    break;
  case Prefix::WaitFlag:
    return NdType::makeInt(1, false);
  case Prefix::Workqueue:
    return NdType::makeInt(4, Index == 2);
  case Prefix::Thread:
    if (Index == 2)
      return NdType::makeInt(4, true);
    break;
  case Prefix::LogLevel:
  case Prefix::TypeDetail:
    if (Index == 2)
      return NdType::makeInt(1, Logger.Form == Prefix::LogLevel);
    break;
  case Prefix::LeadingWord:
    // struct xenbus_transaction contains only an unsigned 32-bit id.
    if (!Index)
      return NdType::makeInt(4, false);
    break;
  case Prefix::ContextOffset:
    if (Index == 1)
      return NdType::makeInt(4, false);
    break;
  case Prefix::Device:
    if (Index == 2)
      return NdType::makeInt(4, false);
    break;
  case Prefix::SignedBounded:
  case Prefix::Bounded:
    if (Index == 1)
      return NdType::makeInt(PointerBytes,
                             Logger.Form == Prefix::SignedBounded);
    break;
  case Prefix::Allocating:
    if (Index + 2 == Logger.FixedCount)
      return NdType::makeInt(4, false);
    break;
  case Prefix::Clock:
  case Prefix::Factory:
  case Prefix::Kobject:
  case Prefix::MemberDetail:
  case Prefix::CursorReader:
  case Prefix::Context:
    break;
  }
  return NdType::makePtr(NdType::makeVoid());
}

inline TypeRef x86LinuxLoggerResult(const X86LinuxPatchSites::Logger &Logger) {
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  if (Logger.Form == Prefix::Thread || Logger.Form == Prefix::Workqueue ||
      Logger.Form == Prefix::Device || Logger.Form == Prefix::Factory ||
      Logger.Form == Prefix::Clock || Logger.Form == Prefix::Worker)
    return NdType::makePtr(NdType::makeVoid());
  if (Logger.Form == Prefix::Allocating || Logger.Form == Prefix::DynamicName)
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
