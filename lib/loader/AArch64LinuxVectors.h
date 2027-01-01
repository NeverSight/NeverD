//===- AArch64LinuxVectors.h - Linux exception vector ranges ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXVECTORS_H
#define NEVERD_LOADER_AARCH64LINUXVECTORS_H

#include "AArch64LinuxKernelInternal.h"

namespace neverd::linux_arm64 {

struct KernelSymbols;

// The ordinary KVM slots select five distinct handlers. The shared trap
// path inside the synchronous handler is not another hardware vector.
struct HypHandlers {
  va_t Sync = InvalidVA, Trap = InvalidVA, IRQ = InvalidVA, Error = InvalidVA;
  va_t EL2Sync = InvalidVA, EL2Error = InvalidVA, End = InvalidVA;

  uint64_t size(llvm::StringRef Name, va_t Address) const;
  void publishNVHE(BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
                   const KernelSymbols *Symbols) const;
};

bool hasForeignSite(const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                    va_t End);

bool isHostSyncSlot(const uint8_t *Slot);

void publishUnnamedHostVector(BinaryImage &Image,
                              AArch64LinuxKernelMetadata &Metadata,
                              const PatchRanges &PatchWords, va_t Entry,
                              va_t Limit);

// hyp-stub.S and hibernate-asm.S park in one-instruction handlers. KVM's
// invalid vectors instead push x0/x1 and reach a B to __guest_exit_panic.
// A label or a B . elsewhere in the image is not an independent entry.
struct HypVectorTables {
  static constexpr unsigned Stride = AArch64LinuxKernelMetadata::VectorStride;
  static constexpr unsigned Bytes = AArch64LinuxKernelMetadata::VectorAlignment;
  va_t Slide = 0;
  va_t Stub = InvalidVA, Hibernate = InvalidVA, EnterVHE = InvalidVA;
  va_t KVM[2] = {InvalidVA, InvalidVA}, Panic[2] = {InvalidVA, InvalidVA};

  void record(llvm::StringRef Name, va_t Address);

  HypHandlers handlers(const BinaryImage &Image,
                       const AArch64LinuxKernelMetadata &Metadata,
                       const PatchRanges &PatchWords, bool NVHE) const;

  bool stubContinuation(const BinaryImage &Image,
                        const AArch64LinuxKernelMetadata &Metadata,
                        const PatchRanges &PatchWords, llvm::StringRef Name,
                        va_t Entry, uint64_t Size) const;

  uint64_t extent(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const PatchRanges &PatchWords, llvm::StringRef Name,
                  va_t Entry, uint64_t Limit,
                  const KernelSymbols *Flat = nullptr) const;

  bool reaches(const BinaryImage &Image,
               const AArch64LinuxKernelMetadata &Metadata, llvm::StringRef Name,
               va_t Entry) const;

  void publishUnnamed(BinaryImage &Image, AArch64LinuxKernelMetadata &Metadata,
                      const PatchRanges &PatchWords, va_t Begin, va_t Limit,
                      va_t GuestPanic) const;

private:
  std::optional<va_t> slot(const BinaryImage &Image,
                           const AArch64LinuxKernelMetadata &Metadata,
                           va_t Table, unsigned Index,
                           std::optional<va_t> GuestPanic = std::nullopt) const;
};

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXVECTORS_H
