//===- LinuxRandom.h - Deterministic getrandom stream -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// getrandom over a reproducible model entropy stream derived from the input
/// identity, like AT_RANDOM. It is a declared model policy, not
/// cryptographic entropy.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXRANDOM_H
#define NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXRANDOM_H

#include "LinuxKernel.h"

#include <array>

namespace neverd::emulation::linux_model {
class LinuxRandom {
public:
  using Seed = std::array<uint8_t, 32>;
  /// Without a seed every getrandom request stops as unsupported.
  explicit LinuxRandom(std::optional<Seed> Source) : Source(Source) {}
  llvm::Expected<std::optional<uint64_t>>
  getRandom(ExecutionBackend &CPU, const MemoryLayout &Layout,
            const ProcessServiceEvent &Event, ProcessResult &Result);

private:
  /// Block N of the stream is SHA-256 of the seed then N as a little-endian
  /// 64-bit integer.
  void block(uint64_t Index, std::array<uint8_t, RandomBlockSize> &Bytes) const;
  std::optional<Seed> Source;
  uint64_t Consumed = 0;
};
} // namespace neverd::emulation::linux_model

#endif // NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXRANDOM_H
