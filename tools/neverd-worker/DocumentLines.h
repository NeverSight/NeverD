//===- DocumentLines.h - Physical lines in source documents ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Paging preserves the original UTF-8 bytes. Counting and slicing use
/// the same line boundaries as the workbench's normalized display.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_WORKER_DOCUMENTLINES_H
#define NEVERD_TOOLS_WORKER_DOCUMENTLINES_H

#include <cstddef>
#include <string_view>

namespace neverd::worker {

/// Does byte i finish a line? CRLF counts once, and a page must not split
/// either Unicode line separator permitted in a JavaScript source file.
inline bool endsDocumentLine(std::string_view text, std::size_t i, bool web) {
  if (text[i] == '\n')
    return true;
  if (text[i] == '\r')
    return i + 1 == text.size() || text[i + 1] != '\n';
  return web && (text[i] == '\xa8' || text[i] == '\xa9') && i >= 2 &&
         text[i - 1] == '\x80' && text[i - 2] == '\xe2';
}

} // namespace neverd::worker

#endif // NEVERD_TOOLS_WORKER_DOCUMENTLINES_H
