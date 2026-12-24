//===- WindowsPrintf.h - Win64 printf argument types -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Win64 printf consumers and the types read by their conversions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIBC_WINDOWSPRINTF_H
#define NEVERD_LIBC_WINDOWSPRINTF_H

#include <optional>
#include <string_view>
#include <vector>

namespace neverd::libc {

struct LibCVariadicForward;

/// Only output routines taking separate variadic arguments, never scanf,
/// va_list consumers or the ambiguous Windows swprintf.
const LibCVariadicForward *windowsPrintfRoutine(std::string_view Name);

struct WindowsPrintfArgument {
  std::string_view Type;
  unsigned Bytes;
};

/// Promoted integer and pointer arguments read by a complete Win64 CRT
/// format, in order. No partial contract if any conversion is unsupported.
std::optional<std::vector<WindowsPrintfArgument>>
windowsPrintfArguments(std::string_view Format, bool Wide);

} // namespace neverd::libc

#endif // NEVERD_LIBC_WINDOWSPRINTF_H
