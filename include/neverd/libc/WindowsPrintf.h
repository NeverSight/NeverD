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

#include "neverd/Common.h"
#include "neverd/support/StringScan.h"

#include <optional>
#include <string_view>
#include <vector>

namespace neverd {
struct BinaryImage;
namespace libc {

struct LibCVariadicForward;

/// Only output routines taking separate variadic arguments, never scanf,
/// va_list consumers or the ambiguous Windows swprintf.
const LibCVariadicForward *windowsPrintfRoutine(std::string_view Name);

/// Read the typed format through its terminator from immutable storage.
/// A code comment can require a format embedded in executable bytes.
std::optional<strings::FoundString>
windowsFormatText(const BinaryImage &Image, va_t Addr,
                  const LibCVariadicForward &Routine, bool CodeOnly);

struct WindowsPrintfArgument {
  std::string_view Type;
  unsigned Bytes;
  /// A single l on an integer still reads four bytes on Windows,
  /// but va_arg expects long or unsigned long, even on Win64.
  bool IsLong = false;
};

/// Promoted arguments in format order. PointerBytes selects the target
/// CRT. A malformed or unsupported conversion invalidates the entire list.
std::optional<std::vector<WindowsPrintfArgument>>
windowsPrintfArguments(std::string_view Format, bool Wide,
                       unsigned PointerBytes);

/// The Win64 contract for callers that do not select another target.
std::optional<std::vector<WindowsPrintfArgument>>
windowsPrintfArguments(std::string_view Format, bool Wide);

} // namespace libc
} // namespace neverd

#endif // NEVERD_LIBC_WINDOWSPRINTF_H
