//===- AArch64LinuxKernel.h - arm64 Linux Image metadata -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Describes the verified arm64 Linux patch sites and cache routine contracts.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXKERNEL_H
#define NEVERD_LOADER_AARCH64LINUXKERNEL_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

#include <map>
#include <vector>

namespace neverd {

struct BinaryImage;

/// Bit 15 selects a callback record instead of a CPU capability.
constexpr bool isAArch64LinuxAlternativeCapability(uint64_t Value) {
  return Value < (1u << 15);
}

struct AArch64LinuxAlternativeBranch {
  va_t Site;
  va_t Target;
  va_t Replacement;
  uint16_t Capability;
  bool BranchWhenApplied;
};

/// Source contracts of named arm64 Linux cache and CRC routines.
enum class AArch64LinuxRoutineABI {
  AddressAndSize,
  StartAndEnd,
  DMAWithDirection,
  CRC32
};

struct AArch64LinuxKernelMetadata {
  va_t TableStart = 0;
  uint64_t TableSize = 0;
  /// Sorted by patch site. Only alternatives that change a direct edge.
  std::vector<AArch64LinuxAlternativeBranch> Branches;
  /// Kernel-declared source ABIs, keyed by entry.
  std::map<va_t, AArch64LinuxRoutineABI> RoutineABIs;
};

bool isAArch64LinuxKernelImage(const BinaryImage &Image);

/// Read linked ELF alternatives or the embedded symbols in a flat Linux Image.
/// ImageBytes starts at the boot header for raw and EFI Image inputs.
void readAArch64LinuxKernelMetadata(BinaryImage &Image,
                                    llvm::ArrayRef<uint8_t> ImageBytes = {});

} // namespace neverd

#endif // NEVERD_LOADER_AARCH64LINUXKERNEL_H
