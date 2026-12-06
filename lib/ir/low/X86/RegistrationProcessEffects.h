//===- RegistrationProcessEffects.h - Original PE32 import effects -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bound writes on both continuations of calls in the original process.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_IR_LOW_X86_REGISTRATIONPROCESSEFFECTS_H
#define NEVERD_IR_LOW_X86_REGISTRATIONPROCESSEFFECTS_H
#include "RegistrationStdioStartup.h"

namespace neverd::registration_state {
struct ProcessImportEffects {
  /// Physical E8 instructions in the established parent. These preserve its
  /// already live runtime imports on normal return and on entry to dispatch.
  std::map<va_t, va_t> Calls;
};
std::optional<ProcessImportEffects>
checkPE32ProcessImportEffects(const BinaryImage &Image,
                              const StdioProcessStart &Start, va_t Wrapper,
                              const StdioInvocation &First, size_t &Work);
} // namespace neverd::registration_state
#endif
