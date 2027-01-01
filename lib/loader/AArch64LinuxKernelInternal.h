//===- AArch64LinuxKernelInternal.h - Linked kernel ranges ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXKERNELINTERNAL_H
#define NEVERD_LOADER_AARCH64LINUXKERNELINTERNAL_H

#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/AArch64LinuxBug.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::linux_arm64 {

constexpr unsigned RecordSize = 12;
constexpr uint32_t BugInstruction =
    0xd4200000 | (uint32_t(kAArch64LinuxBugBreakCode) << 5);

using PatchRanges = std::vector<std::pair<va_t, va_t>>;
using FrameRanges = std::vector<std::pair<va_t, va_t>>;

/// Bytes in a single file-backed mapping of the loaded Image.
inline const uint8_t *fileBytes(const BinaryImage &Image, va_t Address,
                                uint64_t Size, bool Code = false) {
  const Segment *Segment = Image.getSegmentFor(Address);
  if (!Segment || (Code && !Segment->isExecutable()))
    return nullptr;
  const uint64_t Offset = Address - Segment->VA;
  if (!rangeInBounds(Offset, Size,
                     std::min<uint64_t>(Segment->FileSz, Segment->Data.size())))
    return nullptr;
  return Segment->Data.data() + Offset;
}

inline std::optional<va_t> relativeAddress(va_t Field, int64_t Offset) {
  const auto Bits = static_cast<uint64_t>(Offset);
  if (Offset < 0 ? Field < uint64_t(0) - Bits : Field > InvalidVA - Bits)
    return std::nullopt;
  return Field + Bits;
}

inline std::optional<int64_t> branchDisplacement(uint32_t Word) {
  if (branch::A64BranchOrLink.matches(Word))
    return branch::a64BranchDisplacement(Word);
  return branch::a64ConditionalBranchDisplacement(Word);
}

inline bool hasControlTransfer(uint32_t Word) {
  return isAArch64BlockEndWord(Word) || branchDisplacement(Word).has_value() ||
         aarch64::isBranchRegisterGroup(Word);
}

inline bool hasPatch(const PatchRanges &PatchWords, va_t Begin, va_t End) {
  const auto It =
      llvm::upper_bound(PatchWords, Begin, [](va_t At, const auto &Span) {
        return At < Span.second;
      });
  return It != PatchWords.end() && It->first < End;
}

inline uint64_t kernelTextSize(const AArch64LinuxKernelMetadata &Metadata,
                               va_t Entry, uint64_t Size) {
  const auto &Ranges = Metadata.ReplacementRanges;
  const auto First = std::lower_bound(
      Ranges.begin(), Ranges.end(), Entry,
      [](const auto &Range, va_t VA) { return Range.first < VA; });
  if (First != Ranges.begin() && Entry < std::prev(First)->second)
    return 0;
  return First == Ranges.end() ? Size : std::min(Size, First->first - Entry);
}

std::optional<std::vector<AArch64LinuxPhysicalPatch>>
physicalPatches(const BinaryImage &Image,
                const AArch64LinuxKernelMetadata *Kernel, va_t Begin, va_t End);

std::optional<AArch64LinuxRoutineABI>
firmwareEntryABI(const BinaryImage &Image,
                 const AArch64LinuxKernelMetadata &Metadata,
                 const PatchRanges &PatchWords, llvm::StringRef Name,
                 va_t Entry, uint64_t Size);

struct KernelSymbols;

std::optional<va_t> localLabelEnd(const linux_arm64::KernelSymbols &Symbols,
                                  va_t At, llvm::StringRef Name);

bool hasTailReference(const AArch64LinuxKernelMetadata &Metadata,
                      const uint8_t *Code, va_t Entry, va_t End, va_t Limit,
                      bool LocalJumpSitesVerified = false);

void readExceptionTables(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata,
                         std::pair<va_t, va_t> Linux,
                         std::pair<va_t, va_t> Hyp);

uint64_t userAccessSize(const BinaryImage &Image,
                        AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                        uint64_t Size, AArch64LinuxRoutineABI ABI,
                        const PatchRanges &PatchWords = {});

void publishUnnamedPanic(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                         va_t Limit);

void publishUnnamedTranslations(BinaryImage &Image,
                                AArch64LinuxKernelMetadata &Metadata,
                                va_t Start, va_t Limit);

std::optional<AArch64LinuxKernelMetadata::GuestExitWindow>
guestExitWindow(const BinaryImage &Image,
                const AArch64LinuxKernelMetadata &Metadata, va_t Entry,
                va_t Site, va_t Limit);

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXKERNELINTERNAL_H
