//===- LinuxKernelSocketQueue.cpp - Guest skb queues ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// In linux/skbuff.h the first two pointers of sk_buff_head form a sentinel
/// with the same offsets as sk_buff.next and prev. The payload layout is
/// irrelevant. The single guest caller stays stopped for the entire critical
/// section, so the saved IRQ mask and unlocked qspinlock remain unchanged.

#include "LinuxKernelImage.h"
#include "LinuxKernelQueue.h"

namespace neverd::emulation::linux_supervisor {
llvm::Expected<uint64_t> KernelServices::socketQueueCall(ExecutionBackend &CPU,
                                                         llvm::StringRef Name,
                                                         uint64_t Head,
                                                         uint64_t Packet) {
  if (!QSpinlocks)
    return failure("sk_buff_head requires spinlock_layout");
  const bool Small = CPU.architecture() == GuestArchitecture::X86;
  const unsigned Width = Small ? 4 : 8;
  const uint64_t Max = Small ? UINT32_MAX : UINT64_MAX;
  const unsigned LengthOffset = 2 * Width, LockOffset = LengthOffset + 4;
  const unsigned HeaderSize = LockOffset + 4;
  auto Separate = [=](uint64_t A, uint64_t B) {
    return A + LengthOffset <= B || B + LengthOffset <= A;
  };
  if (!Head || Head % Width || Head > Max - HeaderSize)
    return failure("invalid sk_buff_head address");
  auto ValidPacket = [&](uint64_t P) {
    return P && P % Width == 0 && P <= Max - LengthOffset &&
           (P + LengthOffset <= Head || Head + HeaderSize <= P);
  };
  QueueMemory Memory{CPU, *this};
  auto ReadLinks = [&](uint64_t P) {
    return Memory.links(P, "skb.next", "skb.prev");
  };
  if (auto E = Memory.checkLock(Head + LockOffset, "sk_buff_head.lock"))
    return std::move(E);
  auto Length = readKernelWord<uint32_t>(CPU, Head + LengthOffset, Transferred,
                                         "sk_buff_head.qlen");
  if (!Length)
    return Length.takeError();
  auto Ends = ReadLinks(Head);
  if (!Ends)
    return Ends.takeError();
  const auto [First, Last] = *Ends;
  const bool Purge =
      Name == "skb_queue_purge" || Name == "skb_queue_purge_reason";
  const bool Insert = !Purge && Name.starts_with("skb_queue_");
  const bool Tail = Name.ends_with("_tail");
  const bool Unlink = Name == "skb_unlink";
  if (!*Length) {
    if (First != Head || Last != Head)
      return failure("inconsistent empty skb queue");
    if (Unlink)
      return failure("skb_unlink packet is not in the queue");
    if (!Insert)
      return 0;
  } else {
    if (!ValidPacket(First) || !ValidPacket(Last) ||
        (*Length == 1 ? First != Last : !Separate(First, Last)))
      return failure("inconsistent skb queue endpoints");
    auto Before =
        readKernelPointer(CPU, First + Width, Transferred, "first skb.prev");
    if (!Before)
      return Before.takeError();
    auto After = readKernelPointer(CPU, Last, Transferred, "last skb.next");
    if (!After)
      return After.takeError();
    if (*Before != Head || *After != Head)
      return failure("inconsistent skb queue sentinel");
  }
  if (Purge) {
    if (!SKBAllocator)
      return failure("nonempty skb queue purge requires skb_allocator");
    if (auto E = SKBAllocator->purge(*this, CPU, Head, First, Last, *Length))
      return std::move(E);
    return 0;
  }
  if (!Insert && !Unlink)
    Packet = Tail ? Last : First;
  if (!ValidPacket(Packet))
    return failure("invalid skb queue packet address");
  auto Node = ReadLinks(Packet);
  if (!Node)
    return Node.takeError();
  auto [Next, Prev] = *Node;
  if (Insert) {
    if (*Length == UINT32_MAX)
      return failure("skb queue length overflow");
    if (Next || Prev || !Separate(Packet, First) || !Separate(Packet, Last))
      return failure("skb queue insertion requires a detached packet");
    Next = Tail ? Head : First;
    Prev = Tail ? Last : Head;
  } else {
    // A valid local pair of links could belong to another queue. For an
    // explicit interior unlink, prove membership by following charged guest
    // reads from the sentinel. Both end operations remain constant time.
    if (Unlink && Packet != First && Packet != Last) {
      uint64_t At = First, Prior = Head;
      for (uint32_t I = 1; I < *Length && At != Packet && At != Last; ++I) {
        auto Step = ReadLinks(At);
        if (!Step)
          return Step.takeError();
        if (Step->Prev != Prior || !ValidPacket(Step->Next) ||
            !Separate(At, Step->Next))
          return failure("inconsistent skb queue chain");
        Prior = At;
        At = Step->Next;
      }
      if (At != Packet || Prev != Prior)
        return failure("skb_unlink packet is not in the queue");
    }
    auto Neighbour = [&](uint64_t P, bool End) {
      return End ? P == Head : ValidPacket(P) && Separate(P, Packet);
    };
    if (!Neighbour(Prev, Packet == First) || !Neighbour(Next, Packet == Last) ||
        (*Length > 1 && !Separate(Next, Prev)) ||
        (Packet == First && *Length > 1 && (Next == Last) != (*Length == 2)) ||
        (Packet == Last && *Length > 1 && (Prev == First) != (*Length == 2)))
      return failure("inconsistent skb queue neighbours");
    auto Forward =
        readKernelPointer(CPU, Prev, Transferred, "previous skb.next");
    if (!Forward)
      return Forward.takeError();
    auto Back =
        readKernelPointer(CPU, Next + Width, Transferred, "next skb.prev");
    if (!Back)
      return Back.takeError();
    if (*Forward != Packet || *Back != Packet)
      return failure("inconsistent skb queue backlinks");
  }

  if (auto E = Memory.update(
          {{Packet, Insert ? Next : 0, Width},
           {Packet + Width, Insert ? Prev : 0, Width},
           {Prev, Insert ? Packet : Next, Width},
           {Next + Width, Insert ? Packet : Prev, Width},
           {Head + LengthOffset, Insert ? *Length + 1 : *Length - 1, 4}}))
    return std::move(E);
  return Insert ? 0 : Packet;
}
} // namespace neverd::emulation::linux_supervisor
