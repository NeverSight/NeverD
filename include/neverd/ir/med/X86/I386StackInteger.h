//===- I386StackInteger.h - Low bytes of cdecl inputs -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// An integer view local to an i386 function. It never changes a parameter's
/// physical width or promises any extension from its callers.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_I386STACKINTEGER_H
#define NEVERD_IR_MED_X86_I386STACKINTEGER_H

#include "neverd/Common.h"

#include <cstddef>
#include <cstdint>
#include <map>

namespace neverd {
struct MedFunc;

struct I386StackInteger {
  uint8_t Bytes = 0;
  bool Signed = false;

  bool operator==(const I386StackInteger &) const = default;
};

/// The low part of each ordinary cdecl word whose every observation has
/// the same width and extension. Indexed by physical parameter position.
std::map<size_t, I386StackInteger>
i386StackIntegerViews(const MedFunc &Func, Arch TheArch, BinaryFormat Format);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_I386STACKINTEGER_H
