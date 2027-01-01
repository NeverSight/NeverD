//===- AArch64LinuxBranchScan.h - Arm64 kernel word searches -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_AARCH64LINUXBRANCHSCAN_H
#define NEVERD_LIB_LOADER_AARCH64LINUXBRANCHSCAN_H

#include "neverd/support/BranchEncoding.h"
#include "neverd/support/InstructionFields.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace neverd::linux_arm64 {

inline constexpr uint32_t KCFICompare = 0x6b11021f; // cmp w16, w17

// The short compare-and-branch family uses a signed nine-bit offset.
// It is a possible incoming edge even on hosts with an older decoder.
inline constexpr InstructionForm ShortCompareGroup{0x7e000000, 0x74000000};

inline bool isShortCompareBranch(uint32_t Word) {
  if (!ShortCompareGroup.matches(Word) || (Word & 0x00c00000) == 0x00800000)
    return false; // cc == 100 or 101
  if (Word & 0x01000000)
    return !(Word & 0x4000); // immediate, bit 14 fixed
  const unsigned Size = (Word >> 14) & 3;
  return !Size || (!(Word >> 31) && Size >= 2); // W/X, or W byte/halfword
}

// The walk and both incoming-edge checks must use the same displacement.
inline std::optional<int64_t> kernelConditionalDisplacement(uint32_t Word) {
  if (!isShortCompareBranch(Word))
    return branch::a64ConditionalBranchDisplacement(Word);
  constexpr BitField Field{5, 9};
  return llvm::SignExtend64(Field.extract(Word), Field.Width) *
         branch::A64InstructionBytes;
}

/// Visit byte offsets of the comparison word in a stream of A64 words.
/// The caller still validates the whole inline check.
void visitKCFIComparisons(llvm::ArrayRef<uint8_t> Bytes,
                          llvm::function_ref<void(size_t)> Visit);

/// A rejection filter for direct branches to a small set of instruction
/// addresses. An immediate displacement is signed and measured in words.
/// Its low bits give the same target bucket before and after sign extension.
/// The short compare group only supplies nine bits, so it bypasses the
/// bucket check. Report (site, destination) for each hit. The caller
/// checks the full destination and can verify the source instruction.
class BranchTargetFilter {
  std::vector<uint32_t> Buckets;

public:
  void include(uint64_t Address);
  void visit(llvm::ArrayRef<uint8_t> Bytes, uint64_t Base,
             llvm::function_ref<void(uint64_t, uint64_t)> Visit) const;
};

} // namespace neverd::linux_arm64

#endif
