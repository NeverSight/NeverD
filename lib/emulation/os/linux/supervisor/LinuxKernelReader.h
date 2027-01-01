//===- LinuxKernelReader.h - Page-bounded supervisor reads ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_EMULATION_LINUXKERNELREADER_H
#define NEVERD_EMULATION_LINUXKERNELREADER_H

#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

#include <algorithm>

// The kernel's lib/ctype.c uses a fixed byte table, independent of the
// locale of the machine running NeverD.
inline bool kernelSpace(uint8_t C) {
  return C == ' ' || (C >= '\t' && C <= '\r') || C == 0xa0;
}

namespace neverd::emulation::linux_supervisor {
/// Charge only complete guest reads.
inline llvm::Error readKernelBytes(ExecutionBackend &CPU, uint64_t Address,
                                   llvm::MutableArrayRef<uint8_t> Bytes,
                                   uint64_t &Transferred,
                                   llvm::StringRef Field) {
  if (Bytes.size() >
      limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  auto Readable = CPU.canAccess(Address, Bytes.size(), Read);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return failure("kernel " + Field + " is not readable");
  if (auto E = CPU.read(Address, Bytes))
    return E;
  Transferred += Bytes.size();
  return llvm::Error::success();
}

template <typename T = uint64_t>
inline llvm::Expected<T> readKernelWord(ExecutionBackend &CPU, uint64_t Address,
                                        uint64_t &Transferred,
                                        llvm::StringRef Field) {
  uint8_t Bytes[sizeof(T)];
  if (auto E = readKernelBytes(CPU, Address, Bytes, Transferred, Field))
    return std::move(E);
  return llvm::support::endian::read<T, llvm::endianness::little>(Bytes);
}

/// Read exactly one guest pointer, including a trailing ILP32 field.
inline llvm::Expected<uint64_t> readKernelPointer(ExecutionBackend &CPU,
                                                  uint64_t Address,
                                                  uint64_t &Transferred,
                                                  llvm::StringRef Field) {
  if (CPU.architecture() != GuestArchitecture::X86)
    return readKernelWord(CPU, Address, Transferred, Field);
  auto Word = readKernelWord<uint32_t>(CPU, Address, Transferred, Field);
  if (!Word)
    return Word.takeError();
  return *Word;
}

/// A terminator or first differing byte can end a scan at a page boundary.
/// Only ordinary guest RAM is visible. Callers charge the bytes consumed.
class Reader {
public:
  Reader(ExecutionBackend &CPU, uint64_t Address)
      : CPU(CPU), Address(Address) {}

  llvm::Expected<llvm::ArrayRef<uint8_t>> peek(uint64_t Limit) {
    const auto Count = std::min<uint64_t>(Limit, PageSize - Address % PageSize);
    if (Count > UINT64_MAX - Address)
      return failure("kernel string range overflow");
    auto Allowed = CPU.canAccess(Address, Count, Read);
    if (!Allowed)
      return Allowed.takeError();
    if (!*Allowed)
      return failure("kernel string is not readable");
    auto Part = llvm::MutableArrayRef(Bytes).take_front(Count);
    if (auto E = CPU.read(Address, Part))
      return std::move(E);
    return llvm::ArrayRef<uint8_t>(Part);
  }
  void advance(uint64_t N) { Address += N; }

  /// Read through the first NUL or delimiter, without touching a following
  /// page. The byte budget includes the terminator. The returned text excludes
  /// it.
  llvm::Expected<std::string> text(uint64_t Count, uint64_t &Transferred,
                                   uint8_t Delimiter = 0) {
    std::string Result;
    while (Count) {
      const auto Limit = std::min(
          Count, limits::emulation::kLinuxKernelMaxServiceBytes - Transferred);
      if (!Limit)
        return failure("kernel string read budget exhausted");
      auto Chunk = peek(Limit);
      if (!Chunk)
        return Chunk.takeError();
      const auto End =
          std::find_if(Chunk->begin(), Chunk->end(),
                       [=](uint8_t C) { return !C || C == Delimiter; });
      const size_t N = End - Chunk->begin();
      Result.append(reinterpret_cast<const char *>(Chunk->data()), N);
      Transferred += N + (End != Chunk->end());
      if (End != Chunk->end())
        break;
      Count -= N;
      advance(N);
    }
    return Result;
  }

private:
  ExecutionBackend &CPU;
  uint64_t Address;
  uint8_t Bytes[PageSize];
};
} // namespace neverd::emulation::linux_supervisor
#endif
