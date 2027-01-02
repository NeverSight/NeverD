//===- LinuxKernelWaitEvent.cpp - One task's wait-event loop -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux kernel/sched/wait.c. A stopped caller can check a condition again
/// after enqueueing. An interrupted observation models signal_pending_state,
/// without delivering a signal or calling into a guest scheduler.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelQueue.h"

#include "neverd/emulation/AddressSpace.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <array>

namespace neverd::emulation::linux_supervisor {
namespace {
namespace j = llvm::json;
using namespace execution_json;

bool overlaps(uint64_t A, uint64_t SizeA, uint64_t B, uint64_t SizeB) {
  return A <= B ? B - A < SizeA : A - B < SizeB;
}

} // namespace

// A timed wake makes the caller runnable, may detach its wait entry and
// advances the read-only jiffies backing. update() has checked the ordinary
// guest destinations. Commit all fields in a single memory transaction.
llvm::Error QueueMemory::updateTimed(llvm::ArrayRef<Field> Fields,
                                     uint64_t Ticks) const {
  llvm::SmallVector<std::array<uint8_t, 8>, 5> Bytes(Fields.size());
  llvm::SmallVector<BackingPatch, 6> Changes;
  uint64_t Written = sizeof(Ticks);
  for (auto [I, F] : llvm::enumerate(Fields)) {
    llvm::support::endian::write64le(Bytes[I].data(), F.Value);
    Changes.push_back(
        {F.Address, llvm::ArrayRef(Bytes[I]).take_front(F.Width)});
    Written += F.Width;
  }
  uint8_t Counter[8];
  llvm::support::endian::write64le(Counter, Ticks);
  Changes.push_back({JiffiesBase, Counter});
  auto Transaction = CPU.addressSpace()->prepareMappings({}, Changes);
  if (!Transaction)
    return Transaction.takeError();
  if (auto E = (*Transaction)->commit())
    return E;
  Services.Transferred += Written;
  return llvm::Error::success();
}

bool KernelTaskState::isSleepState(uint64_t State) {
  // TASK_INTERRUPTIBLE, UNINTERRUPTIBLE, NORMAL, KILLABLE, IDLE.
  // INTERRUPTIBLE and KILLABLE may also carry TASK_FREEZABLE.
  return State == 1 || State == 2 || State == 3 || State == 0x102 ||
         State == 0x402 || State == 0x2001 || State == 0x2102;
}

llvm::Error KernelTaskState::checkState(ExecutionBackend &CPU,
                                        KernelServices &Services,
                                        uint32_t Expected,
                                        llvm::StringRef Label) const {
  if (Current && *Current != Task)
    return failure(Label + " task no longer matches SP_EL0");
  uint8_t Bytes[8] = {};
  if (auto E =
          readKernelBytes(CPU, Task + Offset,
                          llvm::MutableArrayRef(Bytes).take_front(StateSize),
                          Services.Transferred, (Label + " task state").str()))
    return E;
  if (llvm::support::endian::read64le(Bytes) != Expected)
    return failure("unexpected " + Label + " task state");
  return llvm::Error::success();
}

llvm::Error KernelTaskContext::decodeAddress(const j::Object &Fields,
                                             GuestArchitecture ISA,
                                             uint64_t TaskBase,
                                             uint64_t TaskBytes,
                                             llvm::StringRef Label) {
  const unsigned Width = ISA == GuestArchitecture::X86 ? 4 : 8;
  const uint64_t Max = Width == 4 ? UINT32_MAX : UINT64_MAX;
  if (Fields.getString("task") == "current_task") {
    if (!TaskBytes)
      return failure(Label + " requires a current_task block");
    Task = TaskBase;
  } else if (auto E = positive(Fields, "task", Task, Max - 4095))
    return E;
  if (Task % Width || (TaskBytes && Task != TaskBase))
    return failure("invalid " + Label + " task address");
  return llvm::Error::success();
}

llvm::Error KernelTaskState::decodeTask(const j::Object &Fields,
                                        GuestArchitecture ISA,
                                        uint64_t TaskBase, uint64_t TaskBytes,
                                        llvm::StringRef Label) {
  const auto I386 = ISA == GuestArchitecture::X86;
  const unsigned Width = I386 ? 4 : 8;
  const uint64_t Max = I386 ? UINT32_MAX : UINT64_MAX;
  if (auto E = decodeAddress(Fields, ISA, TaskBase, TaskBytes, Label))
    return E;
  auto FieldOffset =
      number(Fields.get("state_offset"), (Label + ".state_offset").str());
  if (!FieldOffset)
    return FieldOffset.takeError();
  Offset = *FieldOffset;
  if (Fields.get("state_size")) {
    auto Size = number(Fields.get("state_size"), (Label + ".state_size").str());
    if (!Size)
      return Size.takeError();
    if (*Size != 4 && *Size != Width)
      return failure("invalid " + Label + " state_size");
    StateSize = unsigned(*Size);
  }
  if (Offset % StateSize ||
      Offset > limits::emulation::kLinuxKernelMaxTaskBytes - StateSize ||
      Max - Task < Offset + StateSize - 1 ||
      (TaskBytes && TaskBytes < Offset + StateSize))
    return failure("invalid " + Label + " task or state_offset");
  return llvm::Error::success();
}

llvm::Expected<KernelWaitEvent> KernelWaitEvent::decode(const j::Value &V,
                                                        GuestArchitecture ISA,
                                                        uint64_t TaskBase,
                                                        uint64_t TaskBytes) {
  auto *O = V.getAsObject();
  if (!O)
    return failure("wait_event requires an object");
  if (auto E = keys(*O, {"task", "state_offset", "state_size", "wake_function",
                         "prepare"}))
    return E;
  KernelWaitEvent R;
  if (auto E = R.decodeTask(*O, ISA, TaskBase, TaskBytes, "wait_event"))
    return std::move(E);
  const uint64_t Max = ISA == GuestArchitecture::X86 ? UINT32_MAX : UINT64_MAX;
  if (O->get("wake_function")) {
    if (auto E = positive(*O, "wake_function", R.Wake, Max - 4095))
      return E;
    if (ISA == GuestArchitecture::AArch64 && R.Wake % 4)
      return failure("unaligned wait_event wake_function");
  }
  auto *Plan = O->getArray("prepare");
  if (!Plan || Plan->empty() || Plan->size() > 256)
    return failure("wait_event requires 1 to 256 prepare observations");
  for (const auto &Row : *Plan) {
    auto *P = Row.getAsObject();
    if (!P)
      return failure("wait_event prepare requires an object");
    if (auto E = keys(*P, {"state", "interrupted", "resume"}))
      return E;
    auto State = number(P->get("state"), "wait_event.state");
    if (!State)
      return State.takeError();
    bool Interrupted = false;
    if (auto E = boolean(*P, "interrupted", Interrupted))
      return E;
    if (!isSleepState(*State) || (Interrupted && !(*State & 0x101)))
      return failure("invalid wait_event state or interrupt");
    Resume OnSchedule = Resume::None;
    if (P->get("resume")) {
      auto Name = P->getString("resume");
      if (Name == "event")
        OnSchedule = Resume::Event;
      else if (Name == "timeout")
        OnSchedule = Resume::Timeout;
      else if (Name == "signal" && (*State & 0x101))
        OnSchedule = Resume::Signal;
      else
        return failure("invalid wait_event resume");
      if (Interrupted)
        return failure("interrupted wait_event cannot schedule");
    }
    if (!R.Plan.empty() && R.Plan.back().OnSchedule == Resume::Signal &&
        (!Interrupted || R.Plan.back().State != *State))
      return failure(
          "wait_event signal requires a matching interrupted prepare");
    R.Plan.push_back({uint32_t(*State), Interrupted, OnSchedule});
  }
  if (R.Plan.back().OnSchedule == Resume::Signal)
    return failure("missing interrupted prepare after wait_event signal");
  return R;
}

j::Object KernelWaitEvent::report() const {
  auto Hex = [](uint64_t N) { return "0x" + llvm::utohexstr(N); };
  return j::Object{{"task", Hex(Task)},
                   {"state_offset", Hex(Offset)},
                   {"state_size", StateSize},
                   {"wake_function", Hex(Wake)},
                   {"initializations", Hex(Initializations)},
                   {"consumed", Hex(Next)},
                   {"remaining", Hex(Plan.size() - Next)},
                   {"interruptions", Hex(Interruptions)},
                   {"event_wakes", Hex(EventWakes)},
                   {"signal_wakes", Hex(SignalWakes)},
                   {"timeout_wakes", Hex(TimeoutWakes)},
                   {"finishes", Hex(Finishes)},
                   {"active_head", Hex(ActiveHead)},
                   {"active_entry", Hex(ActiveEntry)},
                   {"state", ActiveState}};
}

llvm::Error KernelWaitEvent::initialize(ExecutionBackend &CPU,
                                        KernelServices &Services,
                                        uint64_t Entry, uint32_t Flags) {
  const bool Small = CPU.architecture() == GuestArchitecture::X86;
  const unsigned W = Small ? 4 : 8;
  if (ActiveEntry || Flags > 1 || !Entry || Entry % W ||
      Entry > (Small ? UINT32_MAX : UINT64_MAX) - (5 * W - 1) ||
      overlaps(Entry, 5 * W, Task, Offset + StateSize))
    return failure("invalid or active init_wait_entry");
  if (auto E = checkState(CPU, Services, ActiveState, "wait_event"))
    return E;
  QueueMemory Memory{CPU, Services};
  auto Node = Entry + 3 * W;
  if (auto E = Memory.update({{Entry, Flags, 4},
                              {Entry + W, Task, W},
                              {Entry + 2 * W, Wake, W},
                              {Node, Node, W},
                              {Node + W, Node, W}}))
    return E;
  ++Initializations;
  return llvm::Error::success();
}

llvm::Expected<uint64_t> KernelWaitEvent::transition(
    ExecutionBackend &CPU, KernelServices &Services, uint64_t Head,
    uint64_t Entry, uint32_t State, Step Call, bool Member, uint64_t Before,
    uint64_t After, uint64_t Last, const KernelDelay *Timeout) {
  const unsigned W = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  const auto Node = Entry + 3 * W;
  const auto Sentinel = Head + W;
  QueueMemory Memory{CPU, Services};
  if (overlaps(Head, 3 * W, Task, Offset + StateSize) ||
      overlaps(Entry, 5 * W, Task, Offset + StateSize) ||
      Member != bool(ActiveEntry) ||
      (Member && (Entry != ActiveEntry || Head != ActiveHead)))
    return failure("wait_event entry or queue ownership mismatch");
  if (auto E = checkState(CPU, Services, ActiveState, "wait_event"))
    return std::move(E);
  auto Owner = Memory.links(Entry + W, "wait_event private", "wait_event func");
  if (!Owner)
    return Owner.takeError();
  if (Owner->Next != Task || Owner->Prev != Wake)
    return failure("wait_event task or callback mismatch");
  auto Flags = readKernelWord<uint32_t>(CPU, Entry, Services.Transferred,
                                        "wait_event flags");
  if (!Flags)
    return Flags.takeError();
  if (*Flags > 1)
    return failure("wait_event supports ordinary or exclusive entries");
  if (!Member) {
    auto Old = Memory.links(Node, "wait_event next", "wait_event prev");
    if (!Old)
      return Old.takeError();
    if (Old->Next != Node || Old->Prev != Node)
      return failure("wait_event requires an initialized entry");
  }
  llvm::SmallVector<QueueMemory::Field, 5> Writes;
  // Only successfully prepared entries can be active. Next already points
  // past the observation that established the pending schedule.
  const auto Pending = Member ? Plan[Next - 1].OnSchedule : Resume::None;
  auto Detach = [&] {
    Writes.append({{Before, After, W},
                   {After + W, Before, W},
                   {Node, Node, W},
                   {Node + W, Node, W}});
  };
  if (Call == Step::Schedule) {
    if (Pending == Resume::None)
      return failure("unexpected schedule without wait_event resume");
    if (Pending == Resume::Timeout && (!Timeout || *Timeout->Remaining))
      return failure("wait_event timeout requires an expired schedule_timeout");
    // Only an autoremove wake unlinks the waiter. Both a signal and a
    // timer make the task runnable and leave the entry for the caller.
    Writes.push_back({Task + Offset, 0, StateSize});
    if (Pending == Resume::Event)
      Detach();
    if (auto E = Memory.update(Writes,
                               Timeout ? Timeout->After.Jiffies : std::nullopt))
      return std::move(E);
    ActiveState = 0;
    if (Pending == Resume::Event) {
      ActiveEntry = ActiveHead = 0;
      ++EventWakes;
    } else if (Pending == Resume::Signal)
      ++SignalWakes;
    else
      ++TimeoutWakes;
    return 0;
  }
  if (Pending != Resume::None && ActiveState)
    return failure("missing schedule for wait_event resume");
  if (Call == Step::Finish) {
    if (Pending == Resume::Signal)
      return failure("signal wake must be followed by interrupted prepare");
    Writes.push_back({Task + Offset, 0, StateSize});
    if (Member)
      Detach();
    if (auto E = Memory.update(Writes))
      return std::move(E);
    ActiveEntry = ActiveHead = 0;
    ActiveState = 0;
    ++Finishes;
    return 0;
  }

  if (Next >= Plan.size() || State != Plan[Next].State)
    return failure("unexpected or exhausted wait_event prepare observation");
  if (Plan[Next].Interrupted) {
    if (Member) {
      if (Pending != Resume::Signal || ActiveState)
        return failure(
            "wait_event interrupt of an active task requires a wake");
      Detach();
      if (auto E = Memory.update(Writes))
        return std::move(E);
      ActiveEntry = ActiveHead = 0;
    }
    ++Interruptions;
    ++Next;
    return uint64_t(0) - 512; // -ERESTARTSYS
  }
  if (!Member) {
    if (*Flags) {
      Before = Last;
      After = Sentinel;
    }
    Writes.append({{Node, After, W},
                   {Node + W, Before, W},
                   {Before, Node, W},
                   {After + W, Node, W}});
  }
  Writes.push_back({Task + Offset, State, StateSize});
  if (auto E = Memory.update(Writes))
    return std::move(E);
  ActiveEntry = Entry;
  ActiveHead = Head;
  ActiveState = State;
  ++Next;
  return 0;
}
} // namespace neverd::emulation::linux_supervisor
