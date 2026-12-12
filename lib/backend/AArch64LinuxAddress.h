//===- AArch64LinuxAddress.h - Kernel linker addresses --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Binds address-producing occurrences to verified kernel linker symbols.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_AARCH64LINUXADDRESS_H
#define NEVERD_LIB_BACKEND_AARCH64LINUXADDRESS_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"

namespace neverd {

/// ADRP may stand alone or fold with ADD into a complete address in a flat
/// Image. The linked symbol has the same meaning in either representation.
inline const AArch64LinuxKernelMetadata::LinkerAddress *
linuxLinkerAddress(const BinaryImage *Image, va_t Address, unsigned Size,
                   ConstantAddressProvenance Provenance, va_t Owner) {
  if (!Image || !Image->AArch64LinuxKernel || Size != 8 || Owner != InvalidVA ||
      (Provenance != ConstantAddressProvenance::AddressFragment &&
       Provenance != ConstantAddressProvenance::Address))
    return nullptr;
  const auto &Pages = Image->AArch64LinuxKernel->LinkerAddresses;
  const auto It = Pages.find(Address);
  return It == Pages.end() ? nullptr : &It->second;
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_AARCH64LINUXADDRESS_H
