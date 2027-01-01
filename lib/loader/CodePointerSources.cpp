//===- CodePointerSources.cpp - Relocated code coordinates ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads only relocation-marked initial code coordinates. Entry admission and
/// current-function ownership remain the caller's separate decisions.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/CodePointerSources.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

namespace neverd {

static std::optional<va_t> readMarkedCodeTarget(const BinaryImage &Image,
                                                va_t Slot) {
  const bool Is64 = Image.is64Bit();
  const uint32_t Width = getPointerSize(Is64);
  if (Width != Image.getPointerSize())
    return {};
  const auto *Bytes = Image.readVA(Slot, Width);
  if (!Bytes)
    return {};
  return normalizeCodeAddress(
      readPtr(Bytes, Is64, archLittleEndian(Image.Arch)), Image.Arch,
      Image.Mode);
}

std::optional<va_t> normalizedRelocatedCodeTarget(const BinaryImage &Image,
                                                  va_t Slot) {
  if (!Image.CodePtrRelocSlots.count(Slot))
    return {};
  return readMarkedCodeTarget(Image, Slot);
}

void visitRelocatedCodeTargets(const BinaryImage &Image,
                               llvm::function_ref<void(va_t, va_t)> Visit) {
  // The iterator establishes membership without another search per slot.
  for (va_t Slot : Image.CodePtrRelocSlots)
    if (const auto Target = readMarkedCodeTarget(Image, Slot))
      Visit(Slot, *Target);
}

bool relocatesItsAddresses(const BinaryImage &Image) {
  // A module in a format of its own shows it by the relocations it brings,
  // which no plain binary does.
  return !Image.LoadsAtLinkAddress &&
         (Image.isELF() || Image.isCOFF() || Image.isMachO() ||
          !Image.BaseRelocations.empty());
}

} // namespace neverd
