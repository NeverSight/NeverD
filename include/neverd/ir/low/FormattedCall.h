//===- FormattedCall.h - Calls whose format names their arguments -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A call to a printf-family routine whose constant format names the
/// arguments it reads after its fixed parameters.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_FORMATTEDCALL_H
#define NEVERD_IR_LOW_FORMATTEDCALL_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

/// One argument of a formatted call, in source order. A floating argument
/// is the low lane of its vector register. An amd64 argument past its
/// register bank occupies a stack word above the return address, a double
/// as that word's bits.
struct FormattedCallArgument {
  uint64_t Register = 0;
  uint16_t Bytes = 0;
  bool Floating = false;
  bool Pointer = false;
  /// Zero for registers, otherwise the byte offset at callee entry.
  uint32_t EntryStackOffset = 0;
};

/// Every argument a formatted call reads, its fixed parameters first and then
/// the ones its format's conversions name, in order.
struct FormattedCall {
  std::vector<FormattedCallArgument> Arguments;
};

/// A formatted call that paths whose formats name different arguments
/// share, as a compiler merges the equal ends of `printf("%s", a)` and
/// `printf("%s %s", a, b)`: no one argument list is the call's.  Each path
/// of its own jumps to the block that ends with the call, and makes the call
/// the format it set describes.
struct SharedFormattedCall {
  /// The call instruction.
  va_t Call = InvalidVA;
  /// The call the paths that stay with it make, where they agree on one.
  std::optional<FormattedCall> Kept;
  /// The jumps that lead to a call of their own, by address, and that call.
  std::vector<std::pair<va_t, FormattedCall>> Copies;
};

} // namespace neverd

#endif // NEVERD_IR_LOW_FORMATTEDCALL_H
