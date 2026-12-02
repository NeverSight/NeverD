//===- DarwinThreadLocal.cpp - Darwin thread-local descriptors ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The descriptors through which Darwin code reaches its thread-local
/// variables.
///
//===----------------------------------------------------------------------===//

#include "neverd/loader/MachO/DarwinThreadLocal.h"

#include "neverd/loader/BinaryImage.h"

#include "llvm/BinaryFormat/MachO.h"

namespace neverd {

bool isDarwinThreadLocalThunkSlot(const BinaryImage &Img, va_t Slot) {
  if (Img.Format != BinaryFormat::MachO ||
      (Img.Arch != Arch::X64 && Img.Arch != Arch::AArch64))
    return false;
  const Section *Sec = Img.getSectionFor(Slot);
  if (!Sec || (Sec->Type & llvm::MachO::SECTION_TYPE) !=
                  llvm::MachO::S_THREAD_LOCAL_VARIABLES)
    return false;
  // dyld's TLVDescriptor: the thunk, the key and the variable's offset.
  const uint64_t DescriptorBytes = 3 * uint64_t(Img.getPointerSize());
  const uint64_t Offset = Slot - Sec->VA;
  if (Offset % DescriptorBytes != 0 || Sec->Size - Offset < DescriptorBytes)
    return false;
  if (Img.ConflictingImportStorageSlots.count(Slot))
    return false;
  const auto Bind = Img.DyldBindSlots.find(Slot);
  return Bind != Img.DyldBindSlots.end() &&
         Bind->second.Name == "__tlv_bootstrap" && Bind->second.Addend == 0;
}

} // namespace neverd
