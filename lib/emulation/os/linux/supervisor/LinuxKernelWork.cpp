//===- LinuxKernelWork.cpp - Deferred single-caller work ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Single-caller work and delayed work can be queued and cancelled before
/// any worker runs. Changes to a delayed work timer and its pending bit are
/// atomic. No worker thread or host timer is started.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelQueue.h"

#include "neverd/emulation/ExecutionLimits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
constexpr size_t MaxWorkItems = 64;
constexpr uint64_t MaxContainerBytes = 65536;
static_assert(KernelDeferredWork::ContainerBase +
                  MaxWorkItems * MaxContainerBytes <=
              KernelDMI::Base);
constexpr size_t MaxNameBytes = 512;
constexpr uint64_t Pending = 1;

// include/linux/workqueue.h caps the no-pool ID at 31 bits. On i386
// only 27 bits fit above the flags, or 11 with the newer disable count.
// Require the entire ordinary idle value, including the zero low bits.
bool idleData(uint64_t Value, unsigned Width) {
  constexpr uint64_t NoPool = (1ULL << 31) - 1;
  const uint64_t Mask = Width == 4 ? UINT32_MAX : UINT64_MAX;
  return Value == ((NoPool << 5) & Mask) || Value == ((NoPool << 21) & Mask);
}
} // namespace

bool KernelDeferredWork::handles(llvm::StringRef Name) {
  return llvm::StringSwitch<bool>(Name)
      .Cases({"queue_work_on", "cancel_work_sync", "flush_work",
              "cxl_cper_register_prot_err_work",
              "cxl_cper_unregister_prot_err_work"},
             true)
      .Cases({"queue_delayed_work_on", "mod_delayed_work_on",
              "cancel_delayed_work", "cancel_delayed_work_sync",
              "flush_delayed_work"},
             true)
      .Default(false);
}

llvm::Expected<uint64_t>
KernelDeferredWork::bindTimer(llvm::StringRef Work, llvm::StringRef Dependency,
                              unsigned Word, unsigned TimerSize,
                              uint64_t InitialFunction, uint32_t InitialFlags) {
  auto W = llvm::find_if(Items, [&](const Item &I) {
    return I.Symbol == Work && I.Dependency == Dependency;
  });
  if (W == Items.end() || W->Timer)
    return failure("delayed_work requires one matching deferred_work item");
  // The older Android layout has two extra words each in work_struct,
  // timer_list and delayed_work. A newer variant reserves only the tail.
  const bool Android = TimerSize == 56;
  const unsigned Offset = Android ? 48 : 4 * Word;
  const unsigned Size = Offset + TimerSize + 2 * Word;
  if (W->Size != Size + (Android ? 16 : 0) &&
      !(Word == 8 && !Android && W->Size == Size + 16))
    return failure("unsupported delayed_work size or timer layout");
  if (W->Queue && !W->CPU)
    return failure("delayed_work requires the guest WORK_CPU_UNBOUND value");
  if (bool(W->Owner) != (InitialFunction != 0))
    return failure(
        "use initialized delayed_work only with a deferred_work container");
  if (W->Owner) {
    W->Owner->TimerFunction = InitialFunction;
    W->Owner->TimerFlags = InitialFlags;
  }
  W->Timer = W->Address + Offset;
  return W->Timer;
}

llvm::Expected<std::vector<uint8_t>>
KernelDeferredWork::containers(unsigned Word) const {
  std::vector<uint8_t> Bytes(ContainerBytes);
  auto Write = [&](uint64_t Address, uint64_t Value) {
    auto *P = Bytes.data() + (Address - ContainerBase);
    if (Word == 4)
      llvm::support::endian::write32le(P, uint32_t(Value));
    else
      llvm::support::endian::write64le(P, Value);
  };
  for (const auto &W : Items) {
    if (!W.Owner)
      continue;
    if (!W.Timer || !W.Owner->TimerFunction)
      return failure(
          "a deferred_work container needs an initialized delayed_work timer");
    // INIT_DELAYED_WORK on a zeroed device: empty self-linked entry, no
    // worker pool, initialized callback, idle timer and no queue target.
    Write(W.Address, uint64_t(0x7fffffff) << W.Owner->PoolShift);
    Write(W.Address + Word, W.Address + Word);
    Write(W.Address + 2 * Word, W.Address + Word);
    Write(W.Address + 3 * Word, W.Callback);
    Write(W.Timer + 3 * Word, W.Owner->TimerFunction);
    Write(W.Timer + 4 * Word, W.Owner->TimerFlags);
  }
  return Bytes;
}

bool KernelDeferredWork::pendingOn(uint64_t Queue) const {
  return llvm::any_of(Items, [&](const Item &W) {
    return W.Queue == Queue && W.PendingData.has_value();
  });
}

llvm::Expected<KernelDeferredWork>
KernelDeferredWork::decode(const j::Value &Input) {
  const auto *List = Input.getAsArray();
  if (!List || List->empty() || List->size() > MaxWorkItems)
    return failure("deferred_work requires a nonempty bounded array");
  KernelDeferredWork Work;
  for (const auto &V : *List) {
    const auto *O = V.getAsObject();
    if (!O)
      return failure("expected a deferred work object");
    if (auto E = keys(*O, {"work", "function", "queue", "cpu", "dependency_id",
                           "container"}))
      return std::move(E);
    auto Name = text(*O, "work", MaxNameBytes);
    if (!Name)
      return Name.takeError();
    auto Function = text(*O, "function", MaxNameBytes);
    if (!Function)
      return Function.takeError();
    Item W;
    W.Symbol = std::move(*Name);
    W.Function = std::move(*Function);
    if (O->get("dependency_id")) {
      auto ID = text(*O, "dependency_id", execution_limit::NameBytes);
      if (!ID)
        return ID.takeError();
      W.Dependency = std::move(*ID);
    }

    if (const auto *V = O->get("container")) {
      const auto *C = V->getAsObject();
      if (!C)
        return failure("expected a deferred_work container");
      if (auto E = keys(*C, {"size", "offset", "member_size", "pool_shift"}))
        return std::move(E);
      auto Size = number(C->get("size"), "container size");
      if (!Size)
        return Size.takeError();
      auto Offset = number(C->get("offset"), "container offset");
      if (!Offset)
        return Offset.takeError();
      auto Member = number(C->get("member_size"), "container member_size");
      if (!Member)
        return Member.takeError();
      auto Shift = number(C->get("pool_shift"), "container pool_shift");
      if (!Shift)
        return Shift.takeError();
      if (!*Size || *Size > MaxContainerBytes || *Offset >= *Size || !*Member ||
          *Member > *Size - *Offset || (*Shift != 5 && *Shift != 21))
        return failure("invalid deferred_work container bounds or pool_shift");
      W.Owner = Container{*Size, *Offset, *Shift};
      W.Address = ContainerBase + Work.ContainerBytes + *Offset;
      W.Size = *Member;
      Work.ContainerBytes += (*Size + PageSize - 1) & ~(PageSize - 1);
    }
    if (llvm::any_of(Work.Items, [&](const Item &Other) {
          return W.Dependency == Other.Dependency && W.Symbol == Other.Symbol;
        }))
      return failure("overlapping deferred work objects");

    // A module may only inspect an idle item during shutdown. Do not invent
    // a CPU or queue identity when the caller has declared neither.
    if (O->get("queue") || O->get("cpu")) {
      if (!O->get("queue") || !O->get("cpu"))
        return failure("declare both queue and cpu for deferred work");
      auto Queue = number(O->get("queue"), "queue");
      if (!Queue)
        return Queue.takeError();
      auto CPU = number(O->get("cpu"), "cpu");
      if (!CPU)
        return CPU.takeError();
      if (!*Queue || *Queue % 8 || *Queue >= uint64_t(-4095) ||
          *CPU > INT32_MAX)
        return failure("invalid deferred work queue or CPU");
      W.Queue = *Queue;
      W.CPU = static_cast<uint32_t>(*CPU);
    }
    Work.Items.push_back(std::move(W));
  }
  return Work;
}

llvm::Expected<uint64_t>
KernelDeferredWork::call(KernelServices &Services, ExecutionBackend &CPU,
                         const IntegerABI &ABI, llvm::StringRef Name,
                         llvm::ArrayRef<uint64_t> Args) {
  const bool Modify = Name == "mod_delayed_work_on";
  const bool Delayed = Name.contains("delayed_work");
  const bool Queue =
      Modify || Name == "queue_delayed_work_on" || Name == "queue_work_on";
  const uint64_t Address = Args[Queue ? 2 : 0];
  auto W =
      llvm::find_if(Items, [&](const Item &I) { return I.Address == Address; });
  if (W == Items.end())
    return failure("undeclared work_struct for " + Name);
  if (Delayed != bool(W->Timer))
    return failure("delayed_work timer declaration mismatch for " + Name);
  if (Queue && !W->Queue)
    return failure(Name + " requires a declared queue and cpu");
  if (Queue &&
      (static_cast<uint32_t>(Args[0]) != W->CPU || Args[1] != W->Queue))
    return failure(Name + " CPU or queue mismatch");
  if (Queue && !Services.Drivers.queueAvailable(W->Queue))
    return failure(Name + " requires an active workqueue");
  auto Access = CPU.canAccess(Address, W->Size, Read | Write);
  if (!Access)
    return Access.takeError();
  if (!*Access)
    return failure("deferred work requires writable guest data");
  const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  auto Data =
      readKernelPointer(CPU, Address, Services.Transferred, "work_struct.data");
  if (!Data)
    return Data.takeError();
  if (W->PendingData ? *Data != *W->PendingData : !idleData(*Data, Width))
    return failure("inconsistent or unsupported work_struct.data");
  QueueMemory Memory{CPU, Services};
  auto Entry =
      Memory.links(Address + Width, "work_struct.next", "work_struct.prev");
  if (!Entry)
    return Entry.takeError();
  if (Entry->Next != Address + Width || Entry->Prev != Address + Width)
    return failure("deferred work requires an unlinked entry");
  auto Func = readKernelPointer(CPU, Address + 3 * Width, Services.Transferred,
                                "work_struct.func");
  if (!Func)
    return Func.takeError();
  if (*Func != W->Callback)
    return failure("deferred work function mismatch");
  // drivers/acpi/apei/ghes.c permits one CXL protocol-error work item.
  // The guest provides its static object and callback. No events arrive.
  if (Name == "cxl_cper_register_prot_err_work") {
    if (llvm::any_of(Items, [](const Item &I) { return I.CPERRegistered; }))
      return uint64_t(-22);
    W->CPERRegistered = true;
    ++W->CPERRegistrations;
    return 0;
  }
  if (Name == "cxl_cper_unregister_prot_err_work") {
    if (!W->CPERRegistered)
      return uint64_t(-22);
    W->CPERRegistered = false;
    ++W->CPERUnregistrations;
    return 0;
  }

  const bool Flush = Name == "flush_work" || Name == "flush_delayed_work";
  const bool WasPending = W->PendingData.has_value();
  if (Flush && WasPending)
    return failure(Name + " cannot complete pending work");
  const bool Duplicate = Queue && WasPending && !Modify;
  const uint64_t Next = Queue ? *Data | Pending : *Data & ~Pending;
  if (Delayed) {
    std::optional<uint64_t> Delay;
    if (Queue && !Duplicate) {
      auto SP = CPU.readRegister(ABI.info().StackPointer);
      if (!SP)
        return SP.takeError();
      auto D = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!D)
        return D.takeError();
      Delay = *D;
    }
    if (auto E = Services.Timers.changeWork(
            Services, CPU,
            {W->Timer, W->Address, *Data, Next, W->Queue, W->CPU, Delay}))
      return std::move(E);
  } else if (Next != *Data) {
    if (auto E = Memory.update({{Address, Next, Width}}))
      return std::move(E);
  }

  if (Flush)
    return 0;
  if (Duplicate) {
    ++W->Duplicates;
    return 0;
  }
  if (Queue) {
    W->PendingData = Next;
    if (WasPending)
      ++W->Modifications;
    else
      ++W->Enqueued;
    // mod_delayed_work_on reports the old pending bit, queue reports
    // whether it changed from idle to pending.
    return Modify ? WasPending : true;
  }
  if (WasPending) {
    W->PendingData.reset();
    ++W->Cancelled;
  } else
    ++W->IdleCancels;
  return WasPending;
}

j::Object KernelDeferredWork::report() const {
  auto Hex = [](uint64_t X) { return "0x" + llvm::utohexstr(X); };
  uint64_t PendingCount = 0;
  j::Array List;
  for (const auto &W : Items) {
    PendingCount += W.PendingData.has_value();
    j::Object Row{{"work", W.Symbol},
                  {"address", Hex(W.Address)},
                  {"function", W.Function},
                  {"callback", Hex(W.Callback)},
                  {"pending", W.PendingData.has_value()},
                  {"enqueued", Hex(W.Enqueued)},
                  {"cancelled", Hex(W.Cancelled)},
                  {"duplicate_queues", Hex(W.Duplicates)},
                  {"idle_cancels", Hex(W.IdleCancels)}};
    if (W.Owner)
      Row["container"] =
          j::Object{{"base", Hex(W.Address - W.Owner->Offset)},
                    {"size", Hex(W.Owner->Size)},
                    {"offset", Hex(W.Owner->Offset)},
                    {"member_size", Hex(W.Size)},
                    {"pool_shift", static_cast<unsigned>(W.Owner->PoolShift)}};
    if (W.Timer) {
      Row["timer"] = Hex(W.Timer);
      Row["modifications"] = Hex(W.Modifications);
    }
    if (!W.Dependency.empty())
      Row["dependency_id"] = W.Dependency;
    if (W.CPERRegistrations)
      Row["cxl_cper"] =
          j::Object{{"registered", W.CPERRegistered},
                    {"registrations", Hex(W.CPERRegistrations)},
                    {"unregistrations", Hex(W.CPERUnregistrations)}};

    if (W.Queue) {
      Row["queue"] = Hex(W.Queue);
      Row["cpu"] = W.CPU;
    }
    List.push_back(std::move(Row));
  }
  return j::Object{{"pending", Hex(PendingCount)}, {"items", std::move(List)}};
}
} // namespace neverd::emulation::linux_supervisor
