//===- AArch64LinuxEFI.h - arm64 boot image file extents -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXEFI_H
#define NEVERD_LOADER_AARCH64LINUXEFI_H

#include "neverd/object/PELayout.h"

#include <cstdint>

namespace neverd::linux_arm64 {

// The PE certificate directory uses a file offset, not an RVA. A signed
// Image can end in this file-only table immediately after the payload.
inline bool hasCertificateSuffix(const PEHeaderPtrs &PE, uint64_t DataEnd,
                                 uint64_t FileSize) {
  if (DataEnd >= FileSize || DataEnd % 8)
    return false;
  const auto *Table = getPEDataDirectory(PE, llvm::COFF::CERTIFICATE_TABLE);
  return Table && Table->RelativeVirtualAddress == DataEnd &&
         Table->Size == FileSize - DataEnd;
}

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXEFI_H
