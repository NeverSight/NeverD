//===- LinuxBootEFI.h - Linux EFI storage wrappers ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_LINUXBOOTEFI_H
#define NEVERD_LIB_LOADER_LINUXBOOTEFI_H

#include "neverd/loader/LinuxBoot.h"

namespace neverd::linux_boot {

struct EFIPayload {
  llvm::ArrayRef<uint8_t> Bytes;
  Arch Machine;
};

bool isEFIWrapper(llvm::ArrayRef<uint8_t> Input);

/// Follow at most one UKI .linux section and one EFI zboot header.
/// A non-gzip zboot stream is returned with the trailing LE32 size for
/// the bounded decoder. PayloadSize excludes it, as in the zboot header.
llvm::Expected<EFIPayload> efiPayload(llvm::ArrayRef<uint8_t> Input,
                                      LinuxKernelContainer &Info);

} // namespace neverd::linux_boot

#endif // NEVERD_LIB_LOADER_LINUXBOOTEFI_H
