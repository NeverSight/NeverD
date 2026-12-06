//===- RegistrationStdioStartup.h - Initial formatter storage -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Observe the ordinary process entry reaching a formatter for the first time.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_REGISTRATIONSTDIOSTARTUP_H
#define NEVERD_IR_LOW_X86_REGISTRATIONSTDIOSTARTUP_H

#include "RegistrationSEHPrivateCall.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>

namespace neverd {
struct BinaryImage;

namespace registration_state {
struct StartupStdioStorage {
  uint64_t Options;
  std::string Format;
  bool operator==(const StartupStdioStorage &) const = default;
};

/// The two matched wrapper returns are reached from the PE's original entry.
/// Slot is still bound on that ordinary edge. An unwinding formatter never
/// reaches this return PC. No exact output count or exceptional edge is
/// implied.
struct StartupStdioReturn {
  va_t Address;
  va_t Slot;
  StartupStdioStorage Storage;
};

/// Conditions on the original ordinary return from executable startup. A
/// disjoint data interval still has its loader bytes. Later calls and writes
/// must separately preserve it.
struct StdioProcessStart {
  va_t Parent;
  va_t UnhandledFilter;
  std::set<va_t> WrittenBytes;
  va_t SecurityCookie = 0;
};

struct StartupStdioOccurrence {
  StdioInvocation Arguments;
  va_t ReturnPC;
  bool operator==(const StartupStdioOccurrence &) const = default;
};

/// The checked local filter returned without changing its establisher.
struct StartupFilterReturn {
  va_t Filter;
  int32_t Disposition;
  bool operator==(const StartupFilterReturn &) const = default;
};

/// The first continuing RaiseException invocation on ordinary execution after
/// the formatter, including the intervening matched calls in this parent.
struct StartupStdioPrefix {
  va_t Raise;
  va_t Slot;
  uint32_t Code;
  std::map<va_t, StartupStdioOccurrence> Calls;
  /// Active EH3 scope when the exception reaches the physical import.
  std::optional<int32_t> RaiseLevel;
  /// The first local filter which continued execution or selected a handler.
  /// Handler execution and an outer frame's search are separate transfers.
  std::optional<StartupFilterReturn> LocalFilter;
};

std::optional<StartupStdioStorage>
readStdioStorageAtFirstVisit(const BinaryImage &Image, va_t Call,
                             const StdioInvocation &Invocation, size_t &Work);
std::optional<StartupStdioReturn>
checkFirstStdioReturn(const BinaryImage &Image, va_t Call,
                      const StdioInvocation &Invocation, va_t Slot,
                      size_t &Work,
                      std::optional<StartupStdioPrefix> *Prefix = nullptr,
                      std::optional<StdioProcessStart> *Start = nullptr);
} // namespace registration_state
} // namespace neverd
#endif
