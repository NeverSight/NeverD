//===- SEHScalarFormat.h - Win32 scalar argument sizes ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Counts stack words for integer conversions using the Windows SEH grammar.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_WINDOWS_SEHSCALARFORMAT_H
#define NEVERD_IR_LOW_WINDOWS_SEHSCALARFORMAT_H

#include "llvm/ADT/StringRef.h"

#include <optional>

namespace neverd::seh_frame {

/// The variadic arguments only. The caller supplies the format separately.
std::optional<unsigned> x86IntegerArgumentWords(llvm::StringRef Format);

} // namespace neverd::seh_frame

#endif // NEVERD_IR_LOW_WINDOWS_SEHSCALARFORMAT_H
