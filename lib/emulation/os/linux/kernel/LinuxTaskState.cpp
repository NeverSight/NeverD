//===- LinuxTaskState.cpp - Per-thread Linux task state ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Per-thread names, placement, clear_child_tid and robust futex list heads,
/// following kernel/sys.c, kernel/sched/syscalls.c, kernel/fork.c and
/// kernel/futex/syscalls.c.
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

uint64_t LinuxTaskState::robustHead(uint64_t Task) const {
  auto It = RobustList.find(Task);
  return It == RobustList.end() ? 0 : It->second;
}

std::optional<llvm::StringRef>
LinuxTaskState::name(uint64_t Task,
                     const std::optional<LinuxFileOptions> &Files) const {
  if (auto It = Names.find(Task); It != Names.end())
    return It->second;
  if (Files && Files->DynamicProc)
    return Files->DynamicProc->Name;
  return std::nullopt;
}

const LinuxTaskState::Placement *
LinuxTaskState::placement(uint64_t Task) const {
  auto It = Placements.find(Task);
  return It == Placements.end() ? nullptr : &It->second;
}

std::array<uint32_t, 2>
LinuxTaskState::cpuAndNode(uint64_t Task,
                           const LinuxCPUObservation &Initial) const {
  if (const auto *P = placement(Task))
    return {P->Current, P->Node};
  return {Initial.Current, Initial.Node};
}

uint64_t LinuxTaskState::setAffinity(uint64_t Task,
                                     const LinuxCPUObservation &Initial,
                                     llvm::ArrayRef<uint8_t> Requested) {
  const uint32_t Current = cpuAndNode(Task, Initial)[0];
  Placement Next{Initial.NRCPUIds, 0, std::vector<uint8_t>(Initial.MaskBytes)};
  // Model a stable active cpuset. Retain a permitted current CPU and
  // otherwise use the lowest permitted ID, without consulting the host.
  for (auto [ID, Node] : Initial.AllowedCPUs) {
    const uint8_t Bit = 1U << (ID % 8);
    if (ID / 8 >= Requested.size() || !(Requested[ID / 8] & Bit))
      continue;
    Next.Mask[ID / 8] |= Bit;
    if (Next.Current == Initial.NRCPUIds || ID == Current) {
      Next.Current = ID;
      Next.Node = Node;
    }
  }
  if (Next.Current == Initial.NRCPUIds)
    return uint64_t(0) - InvalidArgument;
  Placements.insert_or_assign(Task, std::move(Next));
  return 0;
}

void LinuxTaskState::inherit(uint64_t Parent, uint64_t Child) {
  if (auto It = Names.find(Parent); It != Names.end())
    Names[Child] = It->second;
  else
    Names.erase(Child);
  if (const auto *P = placement(Parent))
    Placements.insert_or_assign(Child, *P);
  else
    Placements.erase(Child);
}

void LinuxTaskState::reap(uint64_t Task) {
  Names.erase(Task);
  Placements.erase(Task);
  RseqAreas.erase(Task);
}

llvm::Expected<std::optional<uint64_t>>
LinuxTaskState::setName(ExecutionBackend &CPU, const MemoryLayout &Layout,
                        uint64_t Task, uint64_t Address) {
  // PR_SET_NAME copies at most TASK_COMM_LEN - 1 bytes. Never require the
  // next page to be accessible after a terminator or the last copied byte.
  std::string Name;
  for (unsigned I = 0; I < TaskCommLength - 1; ++I) {
    if (!Layout.containsUserRange(Address, 1))
      return std::optional<uint64_t>(uint64_t(0) - BadAddress);
    auto Readable = CPU.canAccess(Address, 1, Read | UserAccessible);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return std::optional<uint64_t>(uint64_t(0) - BadAddress);
    uint8_t Byte;
    if (auto E = CPU.read(Address, {&Byte, 1}))
      return std::move(E);
    if (!Byte)
      break;
    Name.push_back(char(Byte));
    ++Address;
  }
  Names[Task] = std::move(Name);
  return std::optional<uint64_t>(0);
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
