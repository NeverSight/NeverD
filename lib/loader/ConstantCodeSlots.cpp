//===- ConstantCodeSlots.cpp - Pointers no run changes --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/ConstantCodeSlots.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"

#include <cstdint>

namespace neverd {

std::optional<va_t> constantCodeSlotTarget(const BinaryImage &Image,
                                           va_t Slot) {
  const uint32_t Width = Image.getPointerSize();
  const va_t Last = Width == sizeof(uint32_t) ? UINT32_MAX : UINT64_MAX;
  if (Image.IsRelocatable || Image.HybridMachine ||
      (Width != sizeof(uint32_t) && Width != sizeof(uint64_t)) ||
      Slot > Last - (Width - 1) || Image.IndirectFunctionSlots.count(Slot) ||
      overlapsRuntimeCallablePointerSlot(Image, Slot, Width))
    return std::nullopt;
  if (const auto Known = Image.ConstantCodeSlots.find(Slot);
      Known != Image.ConstantCodeSlots.end())
    return Known->second;
  const bool Relocated = Image.CodePtrRelocSlots.count(Slot);
  // The loader lists an ELF image's relocated slots itself
  // (elf_loader::recordConstantCodeSlots): what is left has a relocation by
  // symbol, which the dynamic linker binds.  It writes slots of its own
  // choice in a hybrid PE image.
  if ((Relocated ? Image.isELF() || Image.DataPtrRelocSlots.count(Slot)
                 : !Image.LoadsAtLinkAddress) ||
      !Image.readOnlyAfterRelocations(Slot, Width))
    return std::nullopt;
  const ImportStorageSlotCollection Imports =
      Image.collectImportStorageSlot(Slot);
  if (!Imports.Slots.empty() || !Imports.Conflicts.empty())
    return std::nullopt;
  const std::optional<uint64_t> Word =
      Relocated ? normalizedRelocatedCodeTarget(Image, Slot)
                : readImmutableBranchScalar(Image, Slot, Width);
  if (!Word)
    return std::nullopt;
  const va_t Target = normalizeCodeAddress(*Word, Image.Arch, Image.Mode);
  return Target && Image.hasAuthenticatedFunctionEntryAt(Target)
             ? std::optional(Target)
             : std::nullopt;
}

} // namespace neverd
