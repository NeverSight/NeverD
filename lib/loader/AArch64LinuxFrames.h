//===- AArch64LinuxFrames.h - Kernel frames and CFI bounds --------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXFRAMES_H
#define NEVERD_LOADER_AARCH64LINUXFRAMES_H

#include "AArch64LinuxKallsyms.h"
#include "AArch64LinuxKernelInternal.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

namespace neverd::linux_arm64 {

struct CFIJumpSlots {
  va_t Start = 0, End = 0;
  unsigned Width = 0;
  llvm::DenseSet<va_t> Targets;

  bool contains(va_t Address) const {
    return Address >= Start && Address < End && (Address - Start) % Width == 0;
  }

  void bindCallback(const BinaryImage &Image,
                    AArch64LinuxKernelMetadata &Kernel, va_t Slot,
                    llvm::StringRef Name) const;
};

// Keep the evidence in the linked .hyp.text interval, not in all executable
// pages (which can contain arbitrary constants on a flat Image).
struct HypText {
  va_t Start = InvalidVA, End = 0;
  enum Reference : uint8_t { Branch = 1, Entry = 2, MoreBranches = 4 };
  std::vector<uint8_t> Refs;
  bool Typed = false;

  bool contains(va_t PC) const { return PC >= Start && PC < End; }
  uint8_t at(va_t PC) const {
    return contains(PC) ? Refs[(PC - Start) / 4] : 0;
  }
  void mark(va_t PC, Reference Kind) {
    if (contains(PC) && PC % 4 == 0) {
      auto &Ref = Refs[(PC - Start) / 4];
      if (Kind == Branch && (Ref & Branch))
        Ref |= MoreBranches;
      Ref |= Kind;
    }
  }
};

CFIJumpSlots readCFIJumpSlots(const BinaryImage &Image,
                              const AArch64LinuxKernelMetadata &Metadata,
                              va_t Start, va_t End);

void publishELFCFIJumpSlots(BinaryImage &Image,
                            AArch64LinuxKernelMetadata &Kernel,
                            const CFIJumpSlots &Slots);

std::optional<va_t> staticKeyExit(const BinaryImage &Image,
                                  const AArch64LinuxJumpLabel &Jump, va_t Begin,
                                  va_t Limit);

FrameRanges readKernelFrames(BinaryImage &Image,
                             const linux_arm64::KernelSymbols &Symbols);

bool nvheBranchEntry(const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                     va_t End);

std::optional<va_t> closedReturnEnd(const BinaryImage &Image,
                                    const AArch64LinuxKernelMetadata &Metadata,
                                    const PatchRanges &PatchWords, va_t Begin,
                                    va_t Limit, bool Hyp,
                                    llvm::function_ref<bool()> HasTypeSuffix);

llvm::DenseSet<uint64_t>
recordFrameTypes(BinaryImage &Image, const linux_arm64::KernelSymbols &Symbols,
                 const AArch64LinuxKernelMetadata &Metadata,
                 const PatchRanges &PatchWords, const FrameRanges &Frames);

void publishTypedFrames(BinaryImage &Image,
                        const linux_arm64::KernelSymbols &Symbols,
                        const AArch64LinuxKernelMetadata &Metadata,
                        const PatchRanges &PatchWords,
                        const llvm::DenseSet<uint64_t> &Types,
                        FrameRanges::const_iterator Left,
                        FrameRanges::const_iterator Last, va_t End);

HypText readHypText(const BinaryImage &Image,
                    const linux_arm64::KernelSymbols &Symbols,
                    const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                    va_t End);

std::optional<va_t> hypEntryEnd(const BinaryImage &Image,
                                const AArch64LinuxKernelMetadata &Metadata,
                                const PatchRanges &PatchWords,
                                const HypText &Text, bool Local, va_t Begin,
                                va_t Limit,
                                llvm::function_ref<bool()> HasTypeSuffix);

std::optional<va_t> piEntryEnd(const BinaryImage &Image,
                               const linux_arm64::KernelSymbols &Symbols,
                               const AArch64LinuxKernelMetadata &Metadata,
                               const llvm::DenseSet<uint64_t> &TypeWords,
                               const PatchRanges &PatchWords,
                               llvm::ArrayRef<uint8_t> Group, va_t Begin,
                               va_t End, bool Mapping);

bool guardedHypEnd(const BinaryImage &Image, const KernelSymbols &Symbols,
                   const AArch64LinuxKernelMetadata &Metadata,
                   const HypText &Hyp, const FrameRanges &Frames,
                   const llvm::DenseSet<uint64_t> &TypeWords,
                   const Symbol &Owner, va_t End);

bool kernelTypeWord(const BinaryImage &Image,
                    const linux_arm64::KernelSymbols &Symbols,
                    const AArch64LinuxKernelMetadata &Metadata,
                    const llvm::DenseSet<uint64_t> &TypeWords,
                    const PatchRanges &PatchWords, const HypText &Hyp,
                    bool NVHE, bool FollowingFrame, va_t Begin, va_t End);

void publishAlternativeEntries(
    BinaryImage &Image, const linux_arm64::KernelSymbols &Symbols,
    const AArch64LinuxKernelMetadata &Metadata,
    llvm::DenseMap<va_t, size_t> &Published,
    llvm::SmallVectorImpl<std::pair<size_t, size_t>> &Aliases);

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXFRAMES_H
