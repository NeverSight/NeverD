//===- PPC64FunctionDescriptor.h - Native descriptor identity -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resolve the linked PPC64 descriptors a native function value can represent.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_PPC64FUNCTIONDESCRIPTOR_H
#define NEVERD_LOADER_ELF_PPC64FUNCTIONDESCRIPTOR_H

#include "neverd/loader/BinaryImageModel.h"
#include "neverd/loader/ELF/PowerPCABI.h"

#include <optional>

namespace neverd {

/// A CellOS PPU descriptor contains the entry and r2 in two 32-bit
/// fields, even when those values will be consumed in 64-bit registers.
inline bool usesCellPPUDescriptors(const BinaryImage &Image) {
  return Image.Arch == Arch::PPC64ELFv1 && Image.ELFMetadata &&
         Image.ELFMetadata->OSABI == ppc_elf::CellOSABI;
}

inline std::optional<va_t> nativePPC64DescriptorEntry(const BinaryImage &Image,
                                                      va_t Address) {
  if (!isPowerPC64ELFv1(Image.Arch))
    return std::nullopt;
  const auto It = Image.PPC64Descriptors.find(Address);
  if (It == Image.PPC64Descriptors.end() ||
      It->second.Environment.value_or(0) ||
      Image.PPC64EntryContexts.at(It->second.Entry).Descriptor != Address)
    return std::nullopt;
  return It->second.Entry;
}

} // namespace neverd

#endif // NEVERD_LOADER_ELF_PPC64FUNCTIONDESCRIPTOR_H
