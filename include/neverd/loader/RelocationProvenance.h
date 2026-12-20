//===- RelocationProvenance.h - Relocated slots in a byte range -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_RELOCATIONPROVENANCE_H
#define NEVERD_LOADER_RELOCATIONPROVENANCE_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/support/SortedSearch.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <set>
#include <vector>

namespace neverd {

/// The vector-backed slots of an immutable image. Range queries still read
/// the ordered slot maps and validate imports in their owning image. Keep
/// this index only while its relocation and runtime slot metadata is stable.
class RelocationProvenanceIndex {
  std::vector<va_t> Slots;
  // Runtime ownership alone is not evidence for a static target.
  std::vector<va_t> RuntimeSlots;

public:
  explicit RelocationProvenanceIndex(const BinaryImage &Img) {
    Slots.reserve(Img.BaseRelocations.size() + Img.Relocations.size());
    for (const auto &Reloc : Img.BaseRelocations)
      Slots.push_back(Reloc.Address);
    for (const auto &Reloc : Img.Relocations)
      Slots.push_back(Reloc.Address);
    std::sort(Slots.begin(), Slots.end());
    Slots.erase(std::unique(Slots.begin(), Slots.end()), Slots.end());
    RuntimeSlots.reserve(Img.RuntimeCallablePointerSlots.size());
    for (const auto &Slot : Img.RuntimeCallablePointerSlots)
      RuntimeSlots.push_back(Slot.SlotVA);
    std::sort(RuntimeSlots.begin(), RuntimeSlots.end());
  }

  bool contains(va_t First, va_t End) const {
    const auto It = sorted::lowerBound64(Slots.data(), Slots.size(), First);
    return It != Slots.size() && Slots[It] < End;
  }

  bool containsRuntimeSlot(va_t First, va_t End) const {
    const auto It =
        sorted::lowerBound64(RuntimeSlots.data(), RuntimeSlots.size(), First);
    return It != RuntimeSlots.size() && RuntimeSlots[It] < End;
  }
};

/// A file initializer of a runtime callable slot can be zero and carry no
/// relocation. Even part of that initializer can change at load time.
inline bool overlapsRuntimeCallablePointerSlot(
    const BinaryImage &Img, va_t Address, uint64_t Size,
    const RelocationProvenanceIndex *Index = nullptr) {
  if (Img.RuntimeCallablePointerSlots.empty() || !Size)
    return false;
  const auto Width = Img.getPointerSize();
  if (!Width || Size > InvalidVA - Address)
    return true;
  // A slot that starts before the read can supply its leading bytes.
  const va_t First = Address >= Width ? Address - (Width - 1) : 0;
  const va_t End = Address + Size;
  if (Index)
    return Index->containsRuntimeSlot(First, End);
  return llvm::any_of(Img.RuntimeCallablePointerSlots,
                      [&](const RuntimeCallablePointerSlot &Slot) {
                        return First <= Slot.SlotVA && Slot.SlotVA < End;
                      });
}

/// Whether a relocation or fixup slot begins at a byte of [\p First, \p End):
/// BinaryImage::hasRelocationProvenanceAt() of each byte, from one look at
/// each of its sources rather than a pass over its lists for every byte.
/// An optional index must have been built from this unchanged image.
inline bool
hasRelocationProvenanceIn(const BinaryImage &Img, va_t First, va_t End,
                          const RelocationProvenanceIndex *Index = nullptr) {
  if (First >= End)
    return false;
  if (const auto It = Img.MachOAuthenticatedPointers.lower_bound(First);
      It != Img.MachOAuthenticatedPointers.end() && It->first < End)
    return true;
  for (const std::set<uint64_t> *Slots :
       {&Img.CodePtrRelocSlots, &Img.DataPtrRelocSlots,
        &Img.RelDataPtrRelocSlots, &Img.RelCodeRelocSlots})
    if (const auto It = Slots->lower_bound(First);
        It != Slots->end() && *It < End)
      return true;
  for (auto It = Img.ImportStorageSlots.lower_bound(First);
       It != Img.ImportStorageSlots.end() && It->first < End; ++It)
    if (Img.isValidImportStorageSlot(It->first, It->second.Name))
      return true;
  for (auto It = Img.ImportPtrSlots.lower_bound(First);
       It != Img.ImportPtrSlots.end() && It->first < End; ++It)
    if (Img.isValidImportStorageSlot(It->first, It->second))
      return true;
  for (auto It = Img.DyldBindSlots.lower_bound(First);
       It != Img.DyldBindSlots.end() && It->first < End; ++It)
    if (Img.isValidImportStorageSlot(It->first, It->second.Name))
      return true;
  if (Index)
    return Index->contains(First, End);
  const auto Inside = [&](va_t Address) {
    return Address >= First && Address < End;
  };
  return llvm::any_of(Img.BaseRelocations,
                      [&](const BaseRelocation &Reloc) {
                        return Inside(Reloc.Address);
                      }) ||
         llvm::any_of(Img.Relocations, [&](const RelocationEntry &Reloc) {
           return Inside(Reloc.Address);
         });
}

} // namespace neverd

#endif // NEVERD_LOADER_RELOCATIONPROVENANCE_H
