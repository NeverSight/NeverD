//===- LinuxTaskState.cpp - Addresses a task registers for exit ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// set_tid_address and set_robust_list, following kernel/fork.c and
/// kernel/futex/syscalls.c, and the mm_release effects of a task's exit.
///
//===----------------------------------------------------------------------===//

#include "LinuxTaskState.h"

#include "LinuxUserMemory.h"

#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

#include <array>

namespace neverd::emulation::linux_model {
uint64_t LinuxTaskState::setTidAddress(uint64_t Task, uint64_t Address) {
  ClearChildTid[Task] = Address;
  return Task;
}

uint64_t LinuxTaskState::setRobustList(uint64_t Task, uint64_t Head,
                                       uint64_t Size) {
  if (Size != RobustListHeadSize)
    return uint64_t(0) - InvalidArgument;
  RobustList[Task] = Head;
  return 0;
}

llvm::Expected<bool> LinuxTaskState::exit(ExecutionBackend &CPU,
                                          const MemoryLayout &Layout,
                                          uint64_t Task,
                                          ProcessResult &Result) {
  // exit_robust_list fetches the first entry, the futex offset and the
  // pending lock in that order and returns silently at the first fault. A
  // list whose entry is its own head with no pending lock holds no futex.
  // Entry words carry the PI flag in bit zero.
  auto Word = [&](uint64_t Address) -> llvm::Expected<std::optional<uint64_t>> {
    std::array<uint8_t, PointerSize64> Bytes{};
    if (!Layout.containsUserRange(Address, Bytes.size()))
      return std::nullopt;
    auto Readable = CPU.canAccess(Address, Bytes.size(), Read | UserAccessible);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return std::nullopt;
    if (auto E = CPU.read(Address, Bytes))
      return std::move(E);
    return llvm::support::endian::read64le(Bytes.data());
  };
  if (auto Head = RobustList.find(Task);
      Head != RobustList.end() && Head->second) {
    const uint64_t Address = Head->second;
    auto Entry = Word(Address);
    if (!Entry)
      return Entry.takeError();
    bool Held = *Entry && (**Entry & ~uint64_t(1)) != Address;
    if (*Entry && !Held && Address <= UINT64_MAX - RobustListHeadSize) {
      auto Offset = Word(Address + PointerSize64);
      if (!Offset)
        return Offset.takeError();
      if (*Offset) {
        auto Pending = Word(Address + 2 * PointerSize64);
        if (!Pending)
          return Pending.takeError();
        Held = *Pending && (**Pending & ~uint64_t(1)) != 0;
      }
    }
    if (Held) {
      Result.Stop = ProcessStopReason::UnsupportedService;
      Result.Diagnostic = RobustListExit;
      return false;
    }
  }
  RobustList.erase(Task);
  // mm_release clears the word with put_user and ignores its failure.
  if (auto Word = ClearChildTid.find(Task);
      Word != ClearChildTid.end() && Word->second) {
    const std::array<uint8_t, 4> Zero{};
    auto Stored = writeUserMemory(CPU, Layout, Word->second, Zero);
    if (!Stored)
      return Stored.takeError();
  }
  ClearChildTid.erase(Task);
  return true;
}
} // namespace neverd::emulation::linux_model
