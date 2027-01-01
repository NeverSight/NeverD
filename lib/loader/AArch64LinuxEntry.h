//===- AArch64LinuxEntry.h - Boot and exception entries --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXENTRY_H
#define NEVERD_LOADER_AARCH64LINUXENTRY_H

#include "AArch64LinuxKallsyms.h"
#include "AArch64LinuxKernelInternal.h"

namespace neverd::linux_arm64 {

struct KernelEntryMatch {
  uint64_t Size;
  AArch64LinuxRoutineABI ABI;
};

// ELF preserves complete handler sizes but not the bounds of their
// local labels. Kallsyms instead splits a handler at each such label.
struct ExceptionLabels {
  std::optional<va_t> Invalid, Return;
  const Symbol *IRQ = nullptr, *Error = nullptr;
};

AArch64LinuxRoutineABI bootBlockABI(llvm::StringRef Name);

// Distinguish the assembly family's private register calls from ordinary
// C routines with the same public spelling.
void publishPoly1305Assembly(BinaryImage &Image,
                             AArch64LinuxKernelMetadata &Metadata,
                             llvm::MutableArrayRef<KernelRoutine> Candidates);

// The EFI stub calls a non-returning relocated kernel entry. In Images
// the stub's own symbols are absent from kallsyms.
std::optional<AArch64LinuxRoutineABI>
efiHandoffABI(const BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
              const PatchRanges &Patches, va_t Entry, uint64_t Size);
void publishEFIHandoff(BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
                       const KernelSymbols &Symbols,
                       const PatchRanges &Patches);
void publishEFICallbacks(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata,
                         const PatchRanges &Patches, va_t Handoff,
                         llvm::ArrayRef<const Symbol *> Linked = {});

// nVHE's identity-mapped vector and its linked boot continuations.
void publishHypInit(BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
                    const KernelSymbols *Flat, const PatchRanges &Patches,
                    va_t Begin, va_t End);

uint64_t userRestoreSize(const BinaryImage &Image,
                         const AArch64LinuxKernelMetadata &Metadata,
                         const PatchRanges &PatchWords, va_t Entry,
                         uint64_t Size);

uint64_t flatAssemblySize(const BinaryImage &Image,
                          const linux_arm64::KernelSymbols &Symbols,
                          const AArch64LinuxKernelMetadata &Metadata,
                          const linux_arm64::KernelRoutine &Routine,
                          uint64_t Size, const PatchRanges &PatchWords,
                          const FrameRanges &Frames);

uint64_t holdingPenSize(const BinaryImage &Image,
                        const AArch64LinuxKernelMetadata &Metadata,
                        const linux_arm64::KernelSymbols *Symbols,
                        std::optional<va_t> Release, const PatchRanges &Patches,
                        va_t Entry, uint64_t Size);

bool bootBlockName(llvm::StringRef Name);

bool hasBootBlock(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const uint8_t *Header, llvm::StringRef Name, va_t Entry,
                  uint64_t Size);

uint64_t dummyTrampolineSize(const BinaryImage &Image,
                             const AArch64LinuxKernelMetadata &Metadata,
                             const PatchRanges &PatchWords, va_t Entry,
                             uint64_t Limit);

std::optional<KernelEntryMatch>
kptiEntry(const BinaryImage &Image, const AArch64LinuxKernelMetadata &Metadata,
          const KernelSymbols *Flat, llvm::StringRef Name, va_t Entry,
          uint64_t Size);

std::optional<KernelEntryMatch>
switchPGDEntry(const BinaryImage &Image,
               const AArch64LinuxKernelMetadata &Metadata,
               const PatchRanges &PatchWords, va_t Entry, uint64_t Size,
               bool Anonymous = false);

void publishUnnamedSwitchPGD(BinaryImage &Image,
                             AArch64LinuxKernelMetadata &Metadata,
                             const linux_arm64::KernelSymbols &Symbols,
                             const PatchRanges &PatchWords, va_t Start,
                             uint64_t Size);

// Resolve the physical switch and its explicit continuation only after
// instruction patches, function owners and host entry points are known.
void publishPGDTransfer(BinaryImage &Image,
                        AArch64LinuxKernelMetadata &Metadata);

// head.S dispatches on CurrentEL and returns from either path through
// the link supplied by BL. Do not guess the calling convention from the
// release: some backports return flags in the top half of x0, and newer
// versions preserve incoming x0 for the EL2 MMU-on test.
std::optional<KernelEntryMatch> bootModeEntry(
    const BinaryImage &Image, const AArch64LinuxKernelMetadata &Metadata,
    const linux_arm64::KernelSymbols *Symbols, va_t Entry, uint64_t Size);

std::optional<uint64_t> userReturnWorkSize(const BinaryImage &Image,
                                           const Symbol &Start,
                                           const Symbol &Finish,
                                           const Symbol &Work);

bool flatExclusiveWord(const BinaryImage &Image,
                       const linux_arm64::KernelSymbols &Symbols,
                       const AArch64LinuxKernelMetadata &Metadata,
                       const PatchRanges &PatchWords, va_t Addr);

// hyp-entry.S saves X0/X1 in the vector itself. Its host call path
// saves the remaining caller-clobbered registers, then restores all pairs.
constexpr unsigned HypCallBytes = (9 + 1 + 10 + 1) * 4;
bool hypExceptionCall(const uint8_t *Code);

// __swpan_entry_el0 is both a BL target and an inner label of the
// EL1 helper. Only fallthrough in that proved pair shares the tail.
bool sharedPANFallthrough(const BinaryImage &Image, va_t Owner, va_t Target);

uint64_t sharedPANSize(const BinaryImage &Image,
                       const AArch64LinuxKernelMetadata &Metadata,
                       const PatchRanges &PatchWords, va_t Entry,
                       const KernelSymbols *Flat);

uint64_t vectorFrameSize(const BinaryImage &Image,
                         const AArch64LinuxKernelMetadata &Metadata,
                         const PatchRanges &PatchWords, llvm::StringRef Name,
                         va_t Entry, uint64_t Size,
                         const linux_arm64::KernelSymbols *Flat,
                         const ExceptionLabels *ELF);

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXENTRY_H
