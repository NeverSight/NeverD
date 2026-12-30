//===- LinuxKernelTimers.cpp - Frozen guest timer wheel -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxKernelTimers.h"

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/ExecutionLimits.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

// include/linux/timer.h and kernel/time/timer.c. Use only levels present
// at every supported HZ. The base clock is fixed at the supplied jiffies.
constexpr unsigned ArrayShift = 22;
constexpr unsigned LevelBits = 6, LevelSize = 1 << LevelBits;
constexpr unsigned LevelShift = 3, LastLevel = 6;
constexpr uint64_t ListPoison2 = 0x122;
static_assert((LastLevel + 1) * LevelSize * 8 <= PageSize);

llvm::Expected<unsigned> bucket(uint64_t Expires, uint64_t Now, unsigned Word) {
  const uint64_t Delta =
      (Expires - Now) & (Word == 4 ? UINT32_MAX : UINT64_MAX);
  for (unsigned Level = 0; Level <= LastLevel; ++Level) {
    unsigned Shift = Level * LevelShift;
    if (Delta < ((LevelSize - 1) << Shift))
      return Level * LevelSize + (((Expires >> Shift) + 1) % LevelSize);
  }
  return failure("timer expiry outside frozen wheel horizon");
}
} // namespace

llvm::Expected<KernelTimers> KernelTimers::decode(const j::Value &Input,
                                                  bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("expected a module_timers object");
  if (auto E = keys(*O, {"size", "poison_delta", "items"}))
    return std::move(E);
  KernelTimers Timers;
  Timers.Word = I386 ? 4 : 8;
  auto Delta = number(O->get("poison_delta"), "poison_delta");
  if (!Delta)
    return Delta.takeError();
  if (*Delta && (I386 || *Delta != 0xdead000000000000ULL))
    return failure("unsupported timer poison_delta");
  Timers.PoisonDelta = *Delta;
  Timers.Size = 5 * Timers.Word;
  if (const auto *V = O->get("size")) {
    auto Size = number(V, "timer size");
    if (!Size)
      return Size.takeError();
    if (*Size != Timers.Size && (I386 || *Size != 56))
      return failure("unsupported timer_list size");
    Timers.Size = *Size;
  }
  const auto *List = O->getArray("items");
  if (!List || List->empty() || List->size() > 64)
    return failure("module_timers requires 1 to 64 items");
  bool HasPerNet = false;
  for (const auto &V : *List) {
    const auto *R = V.getAsObject();
    if (!R)
      return failure("expected a timer object");
    auto Initial = R->getString("initial");
    if (Initial != "zero" && Initial != "static" &&
        !(R->get("delayed_work") && Initial == "initialized"))
      return failure("timer initial must be zero or static, or initialized for "
                     "a delayed_work container");
    Timer T;
    T.Static = Initial == "static";
    T.Initialized = Initial == "initialized";
    if (R->get("delayed_work")) {
      if (auto E = keys(
              *R, {"delayed_work", "initial", "dependency_id", "deferrable"}))
        return std::move(E);
      auto Symbol = text(*R, "delayed_work", 512);
      if (!Symbol)
        return Symbol.takeError();
      T.Symbol = std::move(*Symbol);
      T.Function = "delayed_work_timer_fn";
      T.Work = Delayed{};
      if (const auto *V = R->get("deferrable")) {
        auto Flag = V->getAsBoolean();
        if (!Flag)
          return failure("delayed_work deferrable requires a boolean");
        T.Work->Deferrable = *Flag;
        Timers.HasDeferrable |= *Flag;
      }
      if (R->get("dependency_id")) {
        auto ID = text(*R, "dependency_id", execution_limit::NameBytes);
        if (!ID)
          return ID.takeError();
        T.Work->Dependency = std::move(*ID);
      }
      Timers.Items.push_back(std::move(T));
      continue;
    }
    if (auto E = keys(*R, {"timer", "pernet_offset", "function", "initial"}))
      return std::move(E);
    auto Function = text(*R, "function", 512);
    if (!Function)
      return Function.takeError();
    if (auto *V = R->get("pernet_offset")) {
      auto Offset = number(V, "pernet_offset");
      if (!Offset)
        return Offset.takeError();
      if (I386 || R->get("timer") || HasPerNet || Initial != "zero" ||
          !*Offset || *Offset % 8 || *Offset > 65536)
        return failure("invalid or duplicate pernet timer");
      T.NetOffset = unsigned(*Offset);
      T.Symbol = "pernet+" + std::to_string(*Offset);
      HasPerNet = true;
    } else {
      auto Symbol = text(*R, "timer", 512);
      if (!Symbol)
        return Symbol.takeError();
      T.Symbol = std::move(*Symbol);
    }
    T.Function = std::move(*Function);
    Timers.Items.push_back(std::move(T));
  }
  return Timers;
}

uint64_t KernelTimers::reservedBytes() const {
  return empty() ? 0 : (HasDeferrable ? 2 : 1) * PageSize;
}

bool KernelTimers::handles(llvm::StringRef Name) {
  return llvm::StringSwitch<bool>(Name)
      .Cases({"init_timer_key", "timer_init_key", "add_timer", "mod_timer",
              "mod_timer_pending", "timer_reduce"},
             true)
      .Cases({"del_timer", "del_timer_sync", "timer_delete",
              "timer_delete_sync", "timer_shutdown", "timer_shutdown_sync"},
             true)
      .Default(false);
}

// The namespace allocation is zero-filled and its lifetime is bounded by
// one registration. Its address is unavailable at module relocation time.
void KernelTimers::attachPerNet(uint64_t Net) {
  for (auto &T : Items)
    if (T.NetOffset)
      T.Address = Net + *T.NetOffset;
}

llvm::Error KernelTimers::detachPerNet(KernelServices &Services,
                                       ExecutionBackend &CPU) {
  for (auto &T : Items) {
    if (!T.NetOffset)
      continue;
    if (T.State.pending())
      return failure("pernet callback left a pending timer");
    auto Expiry = inspect(Services, CPU, T);
    if (!Expiry)
      return Expiry.takeError();
    T.State.Expires = *Expiry;
    T.Address = 0;
  }
  return llvm::Error::success();
}

bool KernelTimers::contains(uint64_t Address) const {
  return Address && llvm::any_of(Items, [&](const auto &T) {
           return T.Address == Address;
         });
}

llvm::Expected<uint64_t> KernelTimers::inspect(KernelServices &Services,
                                               ExecutionBackend &CPU,
                                               const Timer &T) const {
  auto Access = CPU.canAccess(T.Address, Size, Read | Write);
  if (!Access)
    return Access.takeError();
  if (!*Access)
    return failure("timer_list requires writable guest data");
  uint64_t Expires = T.State.Expires;
  const uint64_t Expected[] = {T.State.Next,
                               T.State.Prev,
                               T.State.Expires,
                               T.State.Function,
                               T.State.Flags,
                               0,
                               0};
  for (unsigned I = 0; I < Size / Word; ++I) {
    auto V = readKernelPointer(CPU, T.Address + I * Word, Services.Transferred,
                               "timer_list");
    if (!V)
      return V.takeError();
    // The owner may set expires between initialization and add_timer.
    if (I == 2 && !T.Work && !T.State.pending() && T.State.Function) {
      Expires = *V;
      continue;
    }
    if (*V != Expected[I])
      return failure("unexpected timer_list field in " + llvm::Twine(T.Symbol));
  }
  if (T.Work) {
    const uint64_t Target = T.Address + Size;
    auto Q =
        readKernelPointer(CPU, Target, Services.Transferred, "delayed_work.wq");
    if (!Q)
      return Q.takeError();
    auto C = readKernelPointer(CPU, Target + Word, Services.Transferred,
                               "delayed_work.cpu");
    if (!C)
      return C.takeError();
    if (*Q != T.Work->Queue || uint32_t(*C) != T.Work->TargetCPU)
      return failure("unexpected delayed_work queue or cpu");
  }
  return Expires;
}

// Rebuild only the affected buckets from the supervisor's insertion order.
// Validate each old link and stage all changes before the single RAM commit.
llvm::Error KernelTimers::publish(KernelServices &Services,
                                  ExecutionBackend &CPU, Timer &T, Node Updated,
                                  const WorkChange *Work) {
  llvm::SmallVector<Node, 8> After;
  for (auto &Item : Items)
    After.push_back(&Item == &T ? Updated : Item.State);
  llvm::SmallVector<KernelServices::WordOutput, 16> Writes;
  auto Change = [&](uint64_t A, uint64_t Old, uint64_t Value) {
    if (Old == Value)
      return;
    Writes.push_back({A, uint32_t(Value)});
    if (Word == 8)
      Writes.push_back({A + 4, uint32_t(Value >> 32)});
  };
  auto Relink = [&](unsigned Index) -> llvm::Error {
    const uint64_t Base = TimerBucketBase + (T.deferrable() ? PageSize : 0);
    uint64_t Head = Base + Index * Word;
    uint64_t Expected = 0;
    llvm::SmallVector<size_t, 8> Linked;
    for (auto [I, Item] : llvm::enumerate(Items)) {
      // With CONFIG_NO_HZ_COMMON a deferrable timer uses a separate
      // base. Equal expiry slots in the two wheels never share links.
      if (Item.deferrable() != T.deferrable())
        continue;
      const Node &Before = Item.State;
      if (Before.pending() && (Before.Flags >> ArrayShift) == Index) {
        if (&Item != &T) {
          auto V = inspect(Services, CPU, Item);
          if (!V)
            return V.takeError();
        }
        if (Before.Prev == Head)
          Expected = Item.Address;
      }
      if (After[I].pending() && (After[I].Flags >> ArrayShift) == Index)
        Linked.push_back(I);
    }
    auto Actual =
        readKernelPointer(CPU, Head, Services.Transferred, "timer bucket");
    if (!Actual)
      return Actual.takeError();
    if (*Actual != Expected)
      return failure("unexpected timer bucket head");
    llvm::sort(Linked, [&](size_t A, size_t B) {
      return After[A].Sequence > After[B].Sequence;
    });
    uint64_t Prev = Head;
    for (auto [I, N] : llvm::enumerate(Linked)) {
      After[N].Prev = Prev;
      After[N].Next = I + 1 < Linked.size() ? Items[Linked[I + 1]].Address : 0;
      Prev = Items[N].Address;
    }
    Change(Head, Expected, Linked.empty() ? 0 : Items[Linked.front()].Address);
    return llvm::Error::success();
  };
  if (T.State.pending())
    if (auto E = Relink(T.State.Flags >> ArrayShift))
      return E;
  if (Updated.pending() &&
      (!T.State.pending() || Updated.Flags != T.State.Flags))
    if (auto E = Relink(Updated.Flags >> ArrayShift))
      return E;
  for (auto [I, Item] : llvm::enumerate(Items)) {
    const Node &A = Item.State, &B = After[I];
    Change(Item.Address, A.Next, B.Next);
    Change(Item.Address + Word, A.Prev, B.Prev);
    Change(Item.Address + 2 * Word, A.Expires, B.Expires);
    Change(Item.Address + 3 * Word, A.Function, B.Function);
    if (A.Flags != B.Flags)
      Writes.push_back({Item.Address + 4 * Word, B.Flags});
  }
  if (Work) {
    Change(Work->Work, Work->Before, Work->After);
    if (Work->Delay.value_or(0)) {
      const uint64_t Target = T.Address + Size;
      Change(Target, T.Work->Queue, Work->Queue);
      if (Work->TargetCPU != T.Work->TargetCPU)
        Writes.push_back({Target + Word, Work->TargetCPU});
    }
  }
  if (!Writes.empty())
    if (auto E = Services.storeWords(CPU, Writes))
      return E;
  for (auto [I, Item] : llvm::enumerate(Items))
    Item.State = After[I];
  if (Work && Work->Delay.value_or(0)) {
    T.Work->Queue = Work->Queue;
    T.Work->TargetCPU = Work->TargetCPU;
  }
  Sequence = std::max(Sequence, Updated.Sequence);
  return llvm::Error::success();
}

llvm::Error KernelTimers::changeWork(KernelServices &Services,
                                     ExecutionBackend &CPU,
                                     const WorkChange &Change) {
  auto It = llvm::find_if(Items, [&](const Timer &T) {
    return T.Work && T.Address == Change.Timer;
  });
  if (It == Items.end() || !It->State.Function)
    return failure("missing or uninitialized delayed_work timer");
  Timer &T = *It;
  auto Current = inspect(Services, CPU, T);
  if (!Current)
    return Current.takeError();
  if (!Change.Delay && Change.Before == Change.After)
    return llvm::Error::success();

  Node Next = T.State;
  if (uint64_t Delay = Change.Delay.value_or(0)) {
    const uint64_t Mask = Word == 4 ? UINT32_MAX : UINT64_MAX;
    Next.Expires = (*Services.Time.Jiffies + Delay) & Mask;
    auto Index = bucket(Next.Expires, *Services.Time.Jiffies, Word);
    if (!Index)
      return Index.takeError();
    // mod_delayed_work_on removes the old timer before requeuing at
    // the head, even when the new expiry is in the same bucket.
    Next.Sequence = Sequence + 1;
    Next.Flags = (*Index << ArrayShift) | T.initialFlags();
  } else if (Next.pending()) {
    Next.Next = PoisonDelta + ListPoison2;
    Next.Prev = 0;
    Next.Sequence = 0;
  }
  return publish(Services, CPU, T, Next, &Change);
}

llvm::Expected<uint64_t> KernelTimers::call(KernelServices &Services,
                                            ExecutionBackend &CPU,
                                            llvm::StringRef Name,
                                            uint64_t Address, uint64_t Arg,
                                            uint32_t Flags) {
  auto It = llvm::find_if(
      Items, [&](const Timer &T) { return Address && T.Address == Address; });
  if (It == Items.end())
    return failure("no matching module timer");
  Timer &T = *It;
  auto Current = inspect(Services, CPU, T);
  if (!Current)
    return Current.takeError();
  // An idle owner's write to expires is already visible in guest memory.
  T.State.Expires = *Current;
  Node Next = T.State;
  const bool Pending = Next.pending();
  const bool Shutdown =
      Name == "timer_shutdown" || Name == "timer_shutdown_sync";
  if (Name == "init_timer_key" || Name == "timer_init_key") {
    if (Next.Function || T.Shutdown || Arg != T.Callback ||
        Flags != T.initialFlags())
      return failure(T.Work ? "expected delayed_work_timer_fn and "
                              "TIMER_IRQSAFE on a zero timer"
                            : "expected an uninitialized CPU 0 timer, declared "
                              "function and zero flags");
    Next.Function = T.Callback;
    Next.Flags = Flags;
  } else if (T.Work) {
    return failure("control a delayed_work timer through the workqueue API");
  } else if (!Next.Function && !T.Shutdown) {
    return failure("uninitialized module timer");
  } else if (Shutdown || Name == "del_timer" || Name == "timer_delete" ||
             KernelDriverPolicy::deletesTimer(Name)) {
    if (Pending) {
      Next.Next = PoisonDelta + ListPoison2;
      Next.Prev = 0;
      Next.Sequence = 0;
    }
    if (Shutdown)
      Next.Function = 0;
  } else {
    if (T.Shutdown || (Name == "mod_timer_pending" && !Pending))
      return 0;
    const bool Add = Name == "add_timer";
    if (Add && Pending)
      return failure("add_timer requires an inactive timer");
    uint64_t Expires = Add ? *Current : Arg;
    auto Index = bucket(Expires, *Services.Time.Jiffies, Word);
    if (!Index)
      return Index.takeError();
    if (Pending && Name == "timer_reduce") {
      uint64_t Now = *Services.Time.Jiffies;
      uint64_t Mask = Word == 4 ? UINT32_MAX : UINT64_MAX;
      if (((Next.Expires - Now) & Mask) <= ((Expires - Now) & Mask))
        return 1;
    }
    if (!Pending || (Next.Flags >> ArrayShift) != *Index)
      Next.Sequence = Sequence + 1;
    Next.Flags = *Index << ArrayShift;
    Next.Expires = Expires;
  }
  if (auto E = publish(Services, CPU, T, Next))
    return E;
  T.Shutdown |= Shutdown;
  return Pending;
}

j::Object KernelTimers::report() const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  j::Array Records;
  unsigned Pending = 0;
  for (const auto &T : Items) {
    const Node &N = T.State;
    const char *State = T.Shutdown    ? "shutdown"
                        : N.pending() ? "pending"
                        : N.Function  ? "idle"
                                      : "zero";
    j::Object R{{"function", T.Function},
                {"initial", T.Initialized ? "initialized"
                            : T.Static    ? "static"
                                          : "zero"},
                {"address", Hex(T.Address)},
                {"function_address", Hex(T.Callback)},
                {"state", State},
                {"expires", Hex(N.Expires)},
                {"flags", Hex(N.Flags)}};
    if (T.Work) {
      R["delayed_work"] = T.Symbol;
      if (T.deferrable())
        R["deferrable"] = true;
      if (!T.Work->Dependency.empty())
        R["dependency_id"] = T.Work->Dependency;
    } else if (T.NetOffset) {
      R["pernet_offset"] = Hex(*T.NetOffset);
      R["attached"] = bool(T.Address);
    } else {
      R["timer"] = T.Symbol;
    }
    if (N.pending()) {
      ++Pending;
      R["bucket"] = N.Flags >> ArrayShift;
    }
    Records.emplace_back(std::move(R));
  }
  j::Object Result{{"size", Size},
                   {"poison_delta", Hex(PoisonDelta)},
                   {"bucket_base", Hex(TimerBucketBase)},
                   {"pending", Hex(Pending)},
                   {"items", std::move(Records)}};
  if (HasDeferrable)
    Result["deferrable_bucket_base"] = Hex(TimerBucketBase + PageSize);
  return Result;
}
} // namespace neverd::emulation::linux_supervisor
