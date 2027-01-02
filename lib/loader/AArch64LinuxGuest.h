//===- AArch64LinuxGuest.h - Guest and host continuations ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_AARCH64LINUXGUEST_H
#define NEVERD_LOADER_AARCH64LINUXGUEST_H

#include "AArch64LinuxKallsyms.h"
#include "AArch64LinuxKernelInternal.h"

namespace neverd::linux_arm64 {
struct HypVectorTables;

struct FlatGuest {
  const linux_arm64::KernelRoutine *Owner = nullptr, *Restore = nullptr,
                                   *Panic = nullptr, *Exit = nullptr;
  va_t Site = 0, End = 0;
  bool Complete = false;
};

bool hasHostRestore(const BinaryImage &Image,
                    const AArch64LinuxKernelMetadata &Metadata,
                    const PatchRanges &PatchWords,
                    const linux_arm64::KernelSymbols *Symbols, va_t Exit,
                    uint64_t Size, va_t Enter, uint64_t EnterSize);

uint64_t smcccBankSize(const BinaryImage &Image,
                       const AArch64LinuxKernelMetadata &Metadata,
                       const PatchRanges &PatchWords, va_t Entry,
                       uint64_t Limit, AArch64LinuxRoutineABI ABI,
                       bool HVC = false);

uint64_t hostPanicSize(const BinaryImage &Image,
                       const AArch64LinuxKernelMetadata &Metadata, va_t Enter,
                       va_t Entry, uint64_t Limit);

std::optional<va_t> guestFramePanic(const BinaryImage &Image,
                                    const AArch64LinuxKernelMetadata &Metadata,
                                    va_t Enter, va_t Restore, va_t Panic,
                                    va_t Exit, va_t End);

void publishUnnamedGuest(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata,
                         const KernelSymbols &Symbols, const FlatGuest &Named,
                         const HypVectorTables &Vectors,
                         const PatchRanges &PatchWords, va_t Begin, va_t Limit,
                         KernelExtentProofs &Proofs);

void publishDebugExchanges(BinaryImage &Image,
                           AArch64LinuxKernelMetadata &Metadata,
                           const KernelSymbols &Symbols, va_t Begin, va_t Limit,
                           va_t Enter, KernelExtentProofs &Proofs);

std::optional<va_t> splitHostHVCEnd(const BinaryImage &Image,
                                    const AArch64LinuxKernelMetadata &Metadata,
                                    const PatchRanges &PatchWords, va_t Begin,
                                    va_t Vector, va_t LinkText);

bool hostHVCDispatch(const BinaryImage &Image,
                     const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                     va_t End, va_t LinkText);

void readUnnamedPSCIRelay(const BinaryImage &Image,
                          AArch64LinuxKernelMetadata &Metadata,
                          const PatchRanges &PatchWords, va_t Begin, va_t End);

bool publishUnnamedHost(BinaryImage &Image,
                        AArch64LinuxKernelMetadata &Metadata, va_t Park,
                        va_t Linked, uint64_t Size,
                        const PatchRanges &PatchWords);

} // namespace neverd::linux_arm64

#endif // NEVERD_LOADER_AARCH64LINUXGUEST_H
