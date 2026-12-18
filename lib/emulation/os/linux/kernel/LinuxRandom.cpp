//===- LinuxRandom.cpp - Deterministic getrandom stream ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// getrandom following drivers/char/random.c: flag validation, the
/// MAX_RW_COUNT clamp and access check of import_ubuf, and the copied prefix
/// a fault leaves. The model's entropy is always initialized, so no request
/// blocks or fails with EAGAIN.
///
//===----------------------------------------------------------------------===//

#include "LinuxRandom.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"
#include "llvm/Support/SHA256.h"

#include <algorithm>

namespace neverd::emulation::linux_model {
void LinuxRandom::block(uint64_t Index,
                        std::array<uint8_t, RandomBlockSize> &Bytes) const {
  uint8_t Counter[8];
  llvm::support::endian::write64le(Counter, Index);
  llvm::SHA256 Hash;
  Hash.update(llvm::ArrayRef<uint8_t>(*Source));
  Hash.update(llvm::ArrayRef<uint8_t>(Counter));
  const auto Digest = Hash.final();
  static_assert(sizeof(Digest) == RandomBlockSize);
  std::copy(Digest.begin(), Digest.end(), Bytes.begin());
}

llvm::Expected<std::optional<uint64_t>>
LinuxRandom::getRandom(ExecutionBackend &CPU, const MemoryLayout &Layout,
                       const ProcessServiceEvent &Event,
                       ProcessResult &Result) {
  const uint64_t Address = Event.Arguments[0];
  uint64_t Size = Event.Arguments[1];
  const uint32_t Flags = Event.Arguments[2];
  if (Flags & ~uint32_t(RandomNonBlock | RandomBlockingPool | RandomInsecure))
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  if ((Flags & (RandomInsecure | RandomBlockingPool)) ==
      (RandomInsecure | RandomBlockingPool))
    return std::optional<uint64_t>(uint64_t(0) - InvalidArgument);
  if (!Source) {
    Result.Stop = ProcessStopReason::UnsupportedService;
    Result.Diagnostic = RandomSource;
    return std::optional<uint64_t>();
  }
  Size = std::min(Size, Layout.maxReadWriteCount());
  if (!Layout.containsUserRange(Address, Size))
    return std::optional<uint64_t>(uint64_t(0) - BadAddress);
  std::array<uint8_t, RandomBlockSize> Bytes{};
  uint64_t Copied = 0;
  while (Copied < Size) {
    const uint64_t Position = Consumed + Copied;
    block(Position / RandomBlockSize, Bytes);
    const uint64_t Start = Address + Copied;
    const uint64_t Count =
        std::min({Size - Copied, RandomBlockSize - Position % RandomBlockSize,
                  Layout.PageSize - Start % Layout.PageSize});
    auto Access = CPU.canAccess(Start, Count, Write | UserAccessible);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      break;
    if (auto E = CPU.write(Start, llvm::ArrayRef<uint8_t>(Bytes).slice(
                                      Position % RandomBlockSize, Count)))
      return std::move(E);
    Copied += Count;
  }
  Consumed += Copied;
  if (!Copied && Size)
    return std::optional<uint64_t>(uint64_t(0) - BadAddress);
  return std::optional<uint64_t>(Copied);
}
} // namespace neverd::emulation::linux_model
