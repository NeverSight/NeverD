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
#include "llvm/ADT/DenseMap.h"

#include <map>
#include <vector>

namespace neverd {

struct BinaryImage;

/// Bit 15 selects a callback record instead of a CPU capability.
constexpr bool isAArch64LinuxAlternativeCapability(uint64_t Value) {
  return Value < (1u << 15);
}

struct AArch64LinuxAlternative {
  va_t Site;
  va_t Replacement;
  va_t DirectTarget = InvalidVA;
  size_t CodeOffset = 0;
  uint16_t Capability;
  uint8_t Size;
  bool BranchWhenApplied = false;
  bool ReplacementNops = false;

  va_t continuation() const { return Site + Size; }
  bool containsReplacement(va_t Address) const {
    return Address - Replacement < Size;
  }
};

struct AArch64LinuxAlternativeTransfer {
  va_t Site;
  va_t Instruction;
  va_t Target;
  bool IsCall;
};

/// Source contracts of named arm64 Linux routines.
enum class AArch64LinuxRoutineABI {
  AddressAndSize,
  StartAndEnd,
  DMAWithDirection,
  CRC32,
  RangeReturnsInt,
  RangeReturnsLong,
  PageTableEntry,
  CopyToUserPage,
  ClearPage,
  CopyPage,
  CopyHighPage,
  CopyUserHighPage,
  SwitchMemoryContext,
  ApplyAlternatives
};

struct AArch64LinuxKernelMetadata {
  va_t TableStart = 0;
  uint64_t TableSize = 0;
  /// Sorted by patch site. Records contain a control transfer in either arm.
  std::vector<AArch64LinuxAlternative> Alternatives;
  /// Replacement instructions encoded for their runtime PCs in the Image.
  std::vector<uint8_t> ReplacementCode;
  /// Replacement transfers to addresses outside the selected byte range.
  std::vector<AArch64LinuxAlternativeTransfer> ReplacementTransfers;
  /// Sorted disjoint file locations used to store replacement instructions.
  std::vector<std::pair<va_t, va_t>> ReplacementRanges;

  bool isReplacementStorage(va_t Address) const;
  /// Ordinary edges from stored replacement ends rejoin the runtime stream.
  llvm::DenseMap<va_t, va_t> ReplacementContinuations;

  llvm::ArrayRef<AArch64LinuxAlternativeTransfer>
  replacementTransfersAt(va_t Site) const;

  llvm::ArrayRef<uint8_t>
  replacementBytes(const AArch64LinuxAlternative &Alt) const {
    return llvm::ArrayRef(ReplacementCode).slice(Alt.CodeOffset, Alt.Size);
  }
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
