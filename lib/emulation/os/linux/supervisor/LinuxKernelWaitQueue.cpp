//===- LinuxKernelWaitQueue.cpp - Guest wait queues      ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux kernel/sched/{wait,swait}.c, with one stopped caller, a 4-byte
/// qspinlock and guest-width lists. A non-empty wake would invoke guest
/// callbacks and potentially schedule tasks, neither of which this gate does.

#include "LinuxKernelImage.h"
#include "LinuxKernelQueue.h"

#include "llvm/ADT/SmallVector.h"

namespace neverd::emulation::linux_supervisor {
namespace {
constexpr uint32_t Exclusive = 1;
} // namespace

llvm::Expected<uint64_t>
KernelServices::waitQueueCall(ExecutionBackend &CPU, llvm::StringRef Name,
                              uint64_t Head, uint64_t Entry, uint32_t State,
                              const KernelDelay *Timeout) {
  if (!QSpinlocks)
    return failure("wait queue requires spinlock_layout");
  const bool Prepare = Name == "prepare_to_wait_event";
  const bool Schedule = Name == "schedule" || Timeout;
  const bool FinishOrSchedule = Name == "finish_wait" || Schedule;
  if ((Prepare || FinishOrSchedule || Name == "init_wait_entry") && !WaitEvent)
    return failure(Name + " requires wait_event");
  if (Schedule) {
    if (!WaitEvent->ActiveEntry || !WaitEvent->ActiveState)
      return failure("schedule requires an active wait_event");
    if (Timeout && Timeout->State != WaitEvent->ActiveState)
      return failure("schedule_timeout state disagrees with active wait_event");
    Head = WaitEvent->ActiveHead;
    Entry = WaitEvent->ActiveEntry;
  }
  if (Name == "init_wait_entry") {
    if (auto E = WaitEvent->initialize(CPU, *this, Head, uint32_t(Entry)))
      return std::move(E);
    return 0;
  }
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned Width = I386 ? 4 : 8;
  const uint64_t Max = I386 ? UINT32_MAX : UINT64_MAX;
  // The head holds a padded lock and a list. Each entry holds padded flags,
  // a private pointer and a callback followed by its embedded list.
  const unsigned HeadSize = 3 * Width;
  const unsigned EntryLinks = 3 * Width, EntrySize = 5 * Width;
  // LIST_POISON1/2 use a zero POISON_POINTER_DELTA on x86-32.
  const uint64_t Delta = I386 ? 0 : 0xdead000000000000;
  const uint64_t PoisonNext = Delta + 0x100, PoisonPrev = Delta + 0x122;
  auto Overlap = [&](uint64_t A, uint64_t B) {
    return (A < B ? B - A : A - B) < EntrySize;
  };
  if (!Head || Head % Width || Head > Max - (HeadSize - 1))
    return failure("invalid wait queue head address");
  QueueMemory Memory{CPU, *this};
  const uint64_t Sentinel = Head + Width;
  if (Name == "__init_waitqueue_head" || Name == "__init_swait_queue_head") {
    if (WaitEvent && Head == WaitEvent->ActiveHead)
      return failure("cannot reset an active wait_event queue");
    if (auto E = Memory.update({{Head, 0, 4},
                                {Sentinel, Sentinel, Width},
                                {Sentinel + Width, Sentinel, Width}}))
      return std::move(E);
    return 0;
  }
  if (auto E = Memory.checkLock(Head, "wait queue lock"))
    return std::move(E);
  auto Ends =
      Memory.links(Sentinel, "wait queue head.next", "wait queue head.prev");
  if (!Ends)
    return Ends.takeError();
  if ((Ends->Next == Sentinel) != (Ends->Prev == Sentinel))
    return failure("inconsistent empty wait queue");
  if (Name.starts_with("__wake_up")) {
    if (Ends->Next != Sentinel)
      return failure(
          "non-empty wait queue wake requires callbacks and scheduling");
    if (Name == "__wake_up" && !WaitQueue)
      return failure(
          "__wake_up requires gki or waitqueue_abi for its return type");
    return 0;
  }

  const bool Remove = Name == "remove_wait_queue";
  if (Remove && WaitEvent && WaitEvent->ActiveEntry &&
      Entry == WaitEvent->ActiveEntry)
    return failure("active wait_event requires finish_wait");
  const bool Tail = Name == "add_wait_queue_exclusive";
  const bool Single = Name == "add_wait_queue_priority_exclusive";
  const bool Priority = Single || Name == "add_wait_queue_priority";
  if (Priority && (!WaitQueue || !WaitQueue->PriorityFlag ||
                   (Single && !WaitQueue->SeparateExclusive)))
    return failure(Name + " requires a compatible gki or waitqueue_abi");
  auto ValidEntry = [&](uint64_t P) {
    return P && P % Width == 0 && P <= Max - (EntrySize - 1) &&
           (P + (EntrySize - 1) < Head || Head + (HeadSize - 1) < P);
  };
  if (!ValidEntry(Entry))
    return failure("invalid wait queue entry address");
  const uint64_t Node = Entry + EntryLinks;
  auto ReadFlags = [&](uint64_t P) {
    return readKernelWord<uint32_t>(CPU, P, Transferred, "wait queue flags");
  };
  auto Links = [&](uint64_t P) {
    return Memory.links(P, "wait queue entry.next", "wait queue entry.prev");
  };
  uint64_t Next = Ends->Next, Prev = Sentinel;
  bool Member = false;
  llvm::SmallVector<uint64_t, 8> Nodes;
  // Verify ownership and backlinks. Each step is charged to the service
  // budget. A cycle that omits the sentinel cannot keep its prev links valid.
  uint64_t Prior = Sentinel;
  for (uint64_t At = Ends->Next; At != Sentinel;) {
    if (At <= EntryLinks || !ValidEntry(At - EntryLinks))
      return failure("invalid wait queue link");
    if ((Prepare || FinishOrSchedule) &&
        At - EntryLinks <=
            WaitEvent->Task + WaitEvent->Offset + WaitEvent->StateSize - 1 &&
        WaitEvent->Task <= At - EntryLinks + (EntrySize - 1))
      return failure("wait_event queue overlaps task");
    auto L = Links(At);
    if (!L)
      return L.takeError();
    if (L->Prev != Prior)
      return failure("inconsistent wait queue backlinks");
    if (At == Node) {
      if (!Remove && !Prepare && !FinishOrSchedule)
        return failure("wait queue insertion requires a detached entry");
      Member = true;
      Next = L->Next;
      Prev = Prior;
    } else if (Overlap(At, Node)) {
      return failure("overlapping wait queue entries");
    }
    Nodes.push_back(At);
    // Ordinary and priority additions follow the leading priority entries.
    // Old kernels without WQ_FLAG_PRIORITY always insert at the front.
    if (!Remove && !FinishOrSchedule && !Member && !Tail && At == Next &&
        (!WaitQueue || WaitQueue->PriorityFlag)) {
      auto Flags = ReadFlags(At - EntryLinks);
      if (!Flags)
        return Flags.takeError();
      if (!WaitQueue && (*Flags & (0x10 | 0x20)))
        return failure("ambiguous priority flags require gki or waitqueue_abi");
      if (WaitQueue && (*Flags & WaitQueue->PriorityFlag)) {
        Next = L->Next;
        Prev = At;
      }
    }
    Prior = At;
    At = L->Next;
  }
  if (Prior != Ends->Prev)
    return failure("inconsistent wait queue tail");
  if (Tail) {
    Next = Sentinel;
    Prev = Ends->Prev;
  }
  // A different embedded list node must not alias either neighbour we update.
  for (uint64_t At : Nodes)
    for (uint64_t P : {Next, Prev, Prepare ? Ends->Prev : Sentinel})
      if (P != Sentinel && P != At && Overlap(At, P))
        return failure("overlapping wait queue neighbours");
  if (Prepare || FinishOrSchedule) {
    using Step = KernelWaitEvent::Step;
    auto Call = Prepare    ? Step::Prepare
                : Schedule ? Step::Schedule
                           : Step::Finish;
    return WaitEvent->transition(CPU, *this, Head, Entry, State, Call, Member,
                                 Prev, Next, Ends->Prev, Timeout);
  }
  if (Remove) {
    if (!Member)
      return failure("wait queue entry is not in the queue");
    if (auto E = Memory.update({{Prev, Next, Width},
                                {Next + Width, Prev, Width},
                                {Node, PoisonNext, Width},
                                {Node + Width, PoisonPrev, Width}}))
      return std::move(E);
    return 0;
  }
  auto Old = Links(Node);
  if (!Old)
    return Old.takeError();
  if (!((!Old->Next && !Old->Prev) ||
        (Old->Next == Node && Old->Prev == Node) ||
        (Old->Next == PoisonNext && Old->Prev == PoisonPrev)))
    return failure("wait queue insertion requires a detached entry");
  auto Flags = ReadFlags(Entry);
  if (!Flags)
    return Flags.takeError();
  if (Priority)
    *Flags |= WaitQueue->PriorityFlag;
  if (Tail || Single || (Priority && !WaitQueue->SeparateExclusive))
    *Flags |= Exclusive;
  else if (!Priority)
    *Flags &= ~Exclusive;
  // The separate helper sets both flags even when the leading waiter wins.
  if (Single && Prev != Sentinel) {
    if (auto E = Memory.update({{Entry, *Flags, 4}}))
      return std::move(E);
    return uint32_t(-16); // -EBUSY
  }
  if (auto E = Memory.update({{Entry, *Flags, 4},
                              {Node, Next, Width},
                              {Node + Width, Prev, Width},
                              {Prev, Node, Width},
                              {Next + Width, Node, Width}}))
    return std::move(E);
  return 0;
}
} // namespace neverd::emulation::linux_supervisor
