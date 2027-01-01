//===- LinuxKernelSocketQueue.cpp - LP64 guest skb queues ----------------===//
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
namespace {
constexpr uint64_t PrevOffset = 8;
constexpr uint64_t LengthOffset = 16;
constexpr uint64_t LockOffset = 20;
constexpr uint64_t HeaderSize = 24;

bool separate(uint64_t A, uint64_t B) {
  return A + LengthOffset <= B || B + LengthOffset <= A;
}
} // namespace

llvm::Expected<uint64_t> KernelServices::socketQueueCall(ExecutionBackend &CPU,
                                                         llvm::StringRef Name,
                                                         uint64_t Head,
                                                         uint64_t Packet) {
  if (!QSpinlocks)
    return failure("sk_buff_head requires spinlock_layout");
  if (!Head || Head % 8 || Head > UINT64_MAX - HeaderSize)
    return failure("invalid sk_buff_head address");
  auto ValidPacket = [&](uint64_t P) {
    return P && P % 8 == 0 && P <= UINT64_MAX - LengthOffset &&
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
  const bool Insert = Name.starts_with("skb_queue_");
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
        (*Length == 1 ? First != Last : !separate(First, Last)))
      return failure("inconsistent skb queue endpoints");
    auto Before =
        readKernelWord(CPU, First + PrevOffset, Transferred, "first skb.prev");
    if (!Before)
      return Before.takeError();
    auto After = readKernelWord(CPU, Last, Transferred, "last skb.next");
    if (!After)
      return After.takeError();
    if (*Before != Head || *After != Head)
      return failure("inconsistent skb queue sentinel");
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
    if (Next || Prev || !separate(Packet, First) || !separate(Packet, Last))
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
            !separate(At, Step->Next))
          return failure("inconsistent skb queue chain");
        Prior = At;
        At = Step->Next;
      }
      if (At != Packet || Prev != Prior)
        return failure("skb_unlink packet is not in the queue");
    }
    auto Neighbour = [&](uint64_t P, bool End) {
      return End ? P == Head : ValidPacket(P) && separate(P, Packet);
    };
    if (!Neighbour(Prev, Packet == First) || !Neighbour(Next, Packet == Last) ||
        (*Length > 1 && !separate(Next, Prev)) ||
        (Packet == First && *Length > 1 && (Next == Last) != (*Length == 2)) ||
        (Packet == Last && *Length > 1 && (Prev == First) != (*Length == 2)))
      return failure("inconsistent skb queue neighbours");
    auto Forward = readKernelWord(CPU, Prev, Transferred, "previous skb.next");
    if (!Forward)
      return Forward.takeError();
    auto Back =
        readKernelWord(CPU, Next + PrevOffset, Transferred, "next skb.prev");
    if (!Back)
      return Back.takeError();
    if (*Forward != Packet || *Back != Packet)
      return failure("inconsistent skb queue backlinks");
  }

  if (auto E = Memory.update(
          {{Packet, Insert ? Next : 0},
           {Packet + PrevOffset, Insert ? Prev : 0},
           {Prev, Insert ? Packet : Next},
           {Next + PrevOffset, Insert ? Packet : Prev},
           {Head + LengthOffset, Insert ? *Length + 1 : *Length - 1, 4}}))
    return std::move(E);
  return Insert ? 0 : Packet;
}
} // namespace neverd::emulation::linux_supervisor
