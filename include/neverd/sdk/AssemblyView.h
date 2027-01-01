//===- AssemblyView.h - Read-only native instruction views ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_ASSEMBLYVIEW_H
#define NEVERD_SDK_ASSEMBLYVIEW_H

#include <string_view>

namespace neverd::sdk {

/// Separate page identities keep assembly out of editable source snapshots.
/// "asm" follows the function language, while "asm-c" follows the C selector.
inline constexpr bool isAssemblyView(std::string_view Stage) {
  return Stage == "asm" || Stage == "asm-att" || Stage == "asm-c" ||
         Stage == "asm-c-att";
}

} // namespace neverd::sdk

#endif // NEVERD_SDK_ASSEMBLYVIEW_H
