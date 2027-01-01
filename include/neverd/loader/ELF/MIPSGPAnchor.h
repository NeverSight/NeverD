//===- MIPSGPAnchor.h - Linked MIPS global pointer storage -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_MIPSGPANCHOR_H
#define NEVERD_LOADER_ELF_MIPSGPANCHOR_H

#include "neverd/loader/BinaryImageModel.h"
#include "neverd/object/SectionNames.h"

#include <cstdint>
#include <optional>

namespace neverd {

class RelocationProvenanceIndex;

/// The primary GOT's local address words, excluding the runtime resolver,
/// module tag and symbol lookups. Each word still needs relocation evidence.
struct MIPSLocalGOT {
  va_t Begin, End;

  /// The initial data address of a complete, independently relocated word.
  /// A writable word can change at runtime.
  std::optional<va_t> initialDataAddress(
      const BinaryImage &Image, va_t Slot,
      const RelocationProvenanceIndex *Relocations = nullptr) const;
};

std::optional<MIPSLocalGOT> mipsLocalGOT(const BinaryImage &Image);

/// A rounded local page whose entire signed displacement range intersects
/// only its own writable data mapping. Keep the leading data section together
/// and initialize the GOT word to Base + Addend. The word stays mutable.
struct MIPSGOTPageBinding {
  va_t Base;
  uint64_t Size;
  int64_t Addend;
};

std::optional<MIPSGOTPageBinding> mipsGOTPageBinding(const BinaryImage &Image,
                                                     va_t Slot);

/// GP may lie beyond the last mapped byte. Its signed GOT displacements
/// still address the same table after the linked image moves.
inline std::optional<va_t> mipsPICGPAnchor(const BinaryImage &Image,
                                           uint64_t Value) {
  if (!Image.MIPS || Image.MIPS->PICGP != Value)
    return std::nullopt;
  if (Image.DynInfo.PltGotAddr)
    return Image.DynInfo.PltGotAddr;
  if (const auto *GOT = Image.getSectionByName(section_names::elf::Got);
      GOT && GOT->isReadable() && !GOT->isExecutable() &&
      GOT->Size >= Image.getPointerSize())
    return GOT->VA;
  return std::nullopt;
}

} // namespace neverd

#endif // NEVERD_LOADER_ELF_MIPSGPANCHOR_H
