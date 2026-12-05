//===- FastPowerPCLinkage.h - Context-sensitive ELFv1 imports -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_POWERPC_FASTPOWERPCLINKAGE_H
#define NEVERD_LIB_FAST_POWERPC_FASTPOWERPCLINKAGE_H

#include "neverd/ArchSupport.h"
#include "neverd/loader/BinaryImage.h"

#include <optional>

namespace neverd::fast {

/// The veneer names its import only with this incoming r2. The dynamic
/// relocation binds an inline descriptor, whose address is not a code target.
inline std::optional<va_t> descriptorImportTOC(const BinaryImage &Image,
                                               va_t Address) {
  if (!isPowerPC64ELFv1(Image.Arch))
    return std::nullopt;
  const auto It = Image.PPC64LinkageStubs.find(Address);
  if (It == Image.PPC64LinkageStubs.end() || It->second.Target != Address ||
      It->second.IncomingTOC == InvalidVA || !Image.findImportStubAt(Address))
    return std::nullopt;
  return It->second.IncomingTOC;
}

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_POWERPC_FASTPOWERPCLINKAGE_H
