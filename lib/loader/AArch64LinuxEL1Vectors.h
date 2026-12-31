//===- AArch64LinuxEL1Vectors.h - EL1 exception slot arrays ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXEL1VECTORS_H
#define NEVERD_LOADER_AARCH64LINUXEL1VECTORS_H

#include "AArch64LinuxKernelInternal.h"

#include <array>

namespace neverd::linux_arm64 {

struct KernelSymbols;

std::optional<unsigned> el1HandlerSlot(llvm::StringRef Name);

struct EL1VectorTables {
  va_t Slide = 0, Vectors = InvalidVA;
  va_t TrampData = InvalidVA, BadStack = InvalidVA;
  va_t ReturnKernel = InvalidVA, ReturnUser = InvalidVA;
  std::array<std::optional<va_t>, 16> Handlers{};

  void record(llvm::StringRef Name, va_t Address);

  void indexDispatch(const BinaryImage &Image,
                     const AArch64LinuxKernelMetadata &Metadata);

  bool isFrame(const BinaryImage &Image,
               const AArch64LinuxKernelMetadata &Metadata,
               const PatchRanges &PatchWords, llvm::StringRef Name, va_t Entry,
               uint64_t Size, const KernelSymbols *Flat) const;

  uint64_t extent(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const PatchRanges &PatchWords, llvm::StringRef Name,
                  va_t Entry, uint64_t Limit) const;

private:
  std::optional<std::array<va_t, 16>> Dispatch;
};

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXEL1VECTORS_H
