//===- ResourceLimits.h - Shared source reading limits -----------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_READING_RESOURCELIMITS_H
#define NEVERD_TOOLS_COMMON_READING_RESOURCELIMITS_H

#include <cstddef>

namespace neverd::limits::reading {

/// Maximum width when joining adjacent generated C members. A single
/// declaration is never wrapped or truncated.
inline constexpr std::size_t kStackDeclarationColumns = 96;

} // namespace neverd::limits::reading

#endif // NEVERD_TOOLS_COMMON_READING_RESOURCELIMITS_H
