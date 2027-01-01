//===- WindowsPrintf.h - Windows CRT argument types -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Windows printf consumers and the types read by their conversions.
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

/// Promoted arguments in format order. PointerBytes selects the target
/// CRT. A malformed or unsupported conversion invalidates the entire list.
std::optional<std::vector<WindowsPrintfArgument>>
windowsPrintfArguments(std::string_view Format, bool Wide,
                       unsigned PointerBytes);

/// The Win64 contract for callers that do not select another target.
std::optional<std::vector<WindowsPrintfArgument>>
windowsPrintfArguments(std::string_view Format, bool Wide);

} // namespace neverd::libc

#endif // NEVERD_LIBC_WINDOWSPRINTF_H
