//===- I386Onexit.h - Win32 CRT onexit initializer -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bindings for a complete x86 Windows CRT initializer and its resume path.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_I386ONEXIT_H
#define NEVERD_IR_MED_X86_I386ONEXIT_H

#include "neverd/Common.h"

#include <optional>

namespace neverd {

struct BinaryImage;

/// The initializer and the code a continued breakpoint reaches. The query
/// and report are image functions. The two CRT calls are verified imports.
struct I386Onexit {
  va_t End;
  va_t Flag;
  va_t Table;
  va_t Query;
  va_t Report;
};

std::optional<I386Onexit> readI386Onexit(const BinaryImage &Image, va_t Entry);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_I386ONEXIT_H
