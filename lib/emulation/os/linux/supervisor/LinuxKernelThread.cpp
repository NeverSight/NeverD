//===- LinuxKernelThread.cpp - Cooperative guest kthread
//--------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A declared kthread starts on a successful wake or at a specified later
/// empty-queue notification. A selected kthread_should_stop check yields to
/// the parent until kthread_stop. No host task or scheduler is involved.

#include "LinuxKernelThread.h"

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelPrint.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
constexpr size_t MaxSymbol = 512;
constexpr unsigned MaxChecks = 1 << 20;
} // namespace

llvm::Expected<KernelThread> KernelThread::decode(const j::Value &Input,
                                                  const KernelImports &Imports,
                                                  GuestArchitecture ISA,
                                                  uint64_t PerCPUBase,
                                                  uint64_t ParentTaskBytes) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("kernel_thread requires an object");
  if (auto E = keys(*O, {"function", "name", "data", "node", "errno", "task",
                         "stop_check", "wake_queue", "name_format", "bind_cpu",
                         "nice"}))
    return E;
  KernelThread T;
  auto Fn = text(*O, "function", MaxSymbol);
  if (!Fn)
    return Fn.takeError();
  T.Function = std::move(*Fn);
  // Keep the effective name literal and short enough for task->comm.
  // A CPU suffix is a different ABI argument, checked independently.
  auto Name = text(*O, "name", 15);
  if (!Name)
    return Name.takeError();
  if (Name->find('%') != std::string::npos)
    return failure("kernel_thread needs a literal name");
  T.Name = std::move(*Name);
  if (O->get("name_format")) {
    auto Format = text(*O, "name_format", 16);
    if (!Format)
      return Format.takeError();
    llvm::StringRef Prefix(*Format);
    if (!(Prefix.consume_back("%d") || Prefix.consume_back("%u")) ||
        Prefix.contains('%') || T.Name != (Prefix + "0").str())
      return failure("kernel_thread.name_format requires a CPU 0 suffix");
    T.NameFormat = std::move(*Format);
  }
  auto Node = O->getInteger("node");
  if (!Node || *Node < -1 || *Node > INT32_MAX)
    return failure("kernel_thread requires a node or -1");
  T.Node = int32_t(*Node);
  auto Code = O->getInteger("errno");
  if (!Code || (*Code != 0 && *Code != 4 && *Code != 12))
    return failure("kernel_thread requires errno 0, 4 or 12");
  T.Error = unsigned(*Code);
  if (O->getInteger("data") != 0) {
    auto Data = text(*O, "data", MaxSymbol);
    if (!Data)
      return Data.takeError();
    T.DataSymbol = std::move(*Data);
  }
  if (T.Error) {
    if (O->get("task") || O->get("wake_queue") || O->get("stop_check") ||
        O->get("bind_cpu") || O->get("nice"))
      return failure("failed kernel_thread cannot specify task or schedule");
    return T;
  }
  if (O->get("bind_cpu")) {
    if (O->getInteger("bind_cpu") != 0)
      return failure("kernel_thread.bind_cpu only supports CPU 0");
    T.BindCPU0 = true;
  }
  if (O->get("nice")) {
    auto N = O->getInteger("nice");
    if (!N || *N < -20 || *N > 19)
      return failure("kernel_thread.nice must be -20 through 19");
    T.Nice = int32_t(*N);
  }
  if (O->get("stop_check"))
    if (auto E = positive(*O, "stop_check", T.StopCheck, MaxChecks))
      return E;
  if (O->get("wake_queue")) {
    if (ISA == GuestArchitecture::X86)
      return failure("kernel_thread wake_queue requires LP64");
    auto Queue = text(*O, "wake_queue", MaxSymbol);
    if (!Queue)
      return Queue.takeError();
    T.WakeSymbol = std::move(*Queue);
  }
  if (const auto *Page = O->get("task"))
    if (auto E = decodeKernelPages(*Page, "kernel_thread.task",
                                   limits::emulation::kLinuxKernelMaxTaskBytes,
                                   T.Task))
      return E;
  if (ISA == GuestArchitecture::AArch64) {
    if (T.Task.size() != ParentTaskBytes)
      return failure("kernel_thread.task must match current_task size");
  } else {
    // A standalone x86 module can see the current task through a GS
    // relocation. Only exchange an explicitly supplied pointer slot.
    unsigned Width = ISA == GuestArchitecture::X86 ? 4 : 8;
    for (auto Symbol : {"current_task", "const_current_task"}) {
      auto It = Imports.Declarations.find(Symbol);
      if (It == Imports.Declarations.end())
        continue;
      const auto &D = It->second;
      if (D.Kind != ImportKind::PerCPU || D.Size != Width ||
          D.Address % Width ||
          (T.CurrentSlot && T.CurrentSlot != PerCPUBase + D.Address))
        return failure(
            "kernel_thread requires a single per_cpu current task pointer");
      T.CurrentSlot = PerCPUBase + D.Address;
    }
  }
  return T;
}

bool KernelThread::handles(llvm::StringRef Name) {
  return Name == "kthread_create_on_node" || Name == "wake_up_process" ||
         Name == "kthread_should_stop" || Name == "kthread_stop" ||
         Name == "kthread_bind" || Name == "set_user_nice";
}

bool KernelThread::wake(uint64_t Queue) {
  if (Status != Ready || Queue != QueueAddress)
    return false;
  Status = Running;
  return true;
}

llvm::Expected<KernelThread::Action>
KernelThread::enter(ExecutionBackend &CPU, const IntegerABI &ABI,
                    KernelServices &Services, llvm::StringRef Import) {
  const auto &Info = ABI.info();
  auto Reply = [&](uint64_t Value) -> llvm::Expected<Action> {
    if (auto E = CPU.writeRegister(Info.Result, {Value, 0}))
      return std::move(E);
    return Continue;
  };
  if (Import == "set_user_nice" || Import == "kthread_bind") {
    auto Task = CPU.readRegister(Info.Arguments[0]);
    if (!Task)
      return Task.takeError();
    auto Argument = CPU.readRegister(Info.Arguments[1]);
    if (!Argument)
      return Argument.takeError();
    if ((*Task)[0] != Handle)
      return failure("kernel_thread task mismatch");
    // These observations only describe CPU 0 and this cooperative task.
    // They do not change the host thread or project scheduler internals.
    if (Import == "kthread_bind") {
      if (Status != Created || !BindCPU0 || Bound || uint32_t((*Argument)[0]))
        return failure("kthread_bind requires a new worker on CPU 0");
      Bound = true;
    } else {
      if (!active() || !Nice || SetNice ||
          (*Argument)[0] != (uint64_t(*Nice) & Info.wordMax()))
        return failure("set_user_nice requires the declared worker priority");
      SetNice = true;
    }
    return Continue;
  }
  if (Import == "kthread_should_stop") {
    if (!active())
      return failure("kthread_should_stop outside the worker");
    if (++Checks == StopCheck && Status == Running) {
      Status = Paused;
      return Switch;
    }
    return Reply(Status == Stopping);
  }
  if (active())
    return failure("kernel_thread cannot manage itself");
  if (Import == "kthread_create_on_node") {
    if (Status != Configured)
      return failure("kernel_thread already created or attempted");
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    KernelVarArgs Next(CPU, ABI, (*SP)[0]);
    uint64_t Args[4];
    for (uint64_t &A : Args) {
      auto V = Next();
      if (!V)
        return V.takeError();
      A = *V;
    }
    if (Args[0] != Entry || Args[1] != Data || int32_t(Args[2]) != Node)
      return failure("kernel_thread function, data or node mismatch");
    const auto &Format = NameFormat.empty() ? Name : NameFormat;
    auto Match = Services.matchesInput(
        CPU, Args[3],
        {reinterpret_cast<const uint8_t *>(Format.c_str()), Format.size() + 1},
        "kernel_thread name");
    if (!Match)
      return Match.takeError();
    if (!*Match)
      return failure("kernel_thread name mismatch");
    if (!NameFormat.empty()) {
      auto Number = Next();
      if (!Number)
        return Number.takeError();
      if (uint32_t(*Number))
        return failure("kernel_thread CPU number mismatch");
    }
    Status = Error ? Failed : Created;
    return Reply(Error ? (uint64_t(0) - Error) & Info.wordMax() : Handle);
  }
  auto TaskPointer = CPU.readRegister(Info.Arguments[0]);
  if (!TaskPointer)
    return TaskPointer.takeError();
  if ((*TaskPointer)[0] != Handle ||
      (Status != Created && Status != Ready && Status != Paused))
    return failure("kernel_thread requires its live task");
  if (Import == "wake_up_process") {
    if (BindCPU0 && !Bound)
      return failure("kernel_thread wake before kthread_bind");
    ++Wakes;
    if (Status != Created)
      return Reply(0);
    if (auto E = CPU.writeRegister(Info.Result, {1, 0}))
      return std::move(E);
    if (!QueueAddress) {
      Status = Running;
      return Start;
    }
    Status = Ready;
    return Continue;
  }
  if (Status == Ready)
    return failure("kernel_thread stop before declared wake_queue");
  if (Status == Created) {
    // Stopping before the first wake never enters threadfn.
    Result = -4;
    Status = Stopped;
    return Reply(uint32_t(*Result));
  }
  Status = Stopping;
  return Switch;
}

llvm::Error KernelThread::switchTask(ExecutionBackend &CPU,
                                     KernelServices &Services, uint64_t *EL0,
                                     bool ToWorker, bool First) {
  if (First && Services.MutexOwner)
    ParentTask = *Services.MutexOwner;
  if (EL0) {
    if (First)
      ParentTask = *EL0;
    *EL0 = ToWorker ? Handle : ParentTask;
  } else if (CurrentSlot) {
    const bool Small = CPU.architecture() == GuestArchitecture::X86;
    uint8_t Bytes[8];
    llvm::MutableArrayRef<uint8_t> Slot(Bytes, Small ? 4 : 8);
    auto Old = readKernelPointer(CPU, CurrentSlot, Services.Transferred,
                                 "current_task");
    if (!Old)
      return Old.takeError();
    if (First && !Services.MutexOwner)
      ParentTask = *Old;
    if (*Old != (ToWorker ? ParentTask : Handle) || ParentTask == Handle)
      return failure("kernel_thread current_task changed or aliases worker");
    llvm::support::endian::write64le(Bytes, ToWorker ? Handle : ParentTask);
    if (auto E = Services.store(CPU, CurrentSlot, Slot))
      return E;
  }
  if (Services.MutexOwner)
    Services.MutexOwner = ToWorker ? Handle : ParentTask;
  return llvm::Error::success();
}

llvm::Error KernelThread::dispatch(ExecutionBackend &CPU, const IntegerABI &ABI,
                                   KernelServices &Services, Action What,
                                   uint64_t &PC,
                                   std::optional<KernelActiveGate> &Gate,
                                   uint64_t *EL0, bool SCS) {
  const auto &Info = ABI.info();
  if (What == Start) {
    auto Parent = CPU.saveContext();
    if (!Parent)
      return Parent.takeError();
    Saved = std::move(*Parent);
    Suspended = Gate;
    Gate.reset();
    if (auto E = switchTask(CPU, Services, EL0, true, true))
      return E;
    if (SCS)
      if (auto E = CPU.setReg(AArch64Register::X18, Shadow))
        return E;
    auto Frame = ABI.prepareCall(CPU, Stack, StackBytes, Return, {Data});
    if (!Frame)
      return Frame.takeError();
    ReturnSP = Frame->ReturnStackPointer;
    PC = Entry;
    return llvm::Error::success();
  }

  std::unique_ptr<BackendContext> Current;
  const bool Stop = Status == Stopping;
  if (What == Switch) {
    auto C = CPU.saveContext();
    if (!C)
      return C.takeError();
    Current = std::move(*C);
  } else {
    if (StopCheck && Checks < StopCheck)
      return failure("kernel_thread exited before stop_check");
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    if ((*SP)[0] != ReturnSP)
      return failure("kernel_thread returned with an unbalanced stack");
    auto V = CPU.readRegister(Info.Result);
    if (!V)
      return V.takeError();
    Result = int32_t((*V)[0]);
    Status = Stop ? Stopped : Exited;
  }
  if (auto E = CPU.restoreContext(*Saved))
    return E;
  Saved = std::move(Current);
  Gate.swap(Suspended);
  PC = Gate->boundary();
  if (auto E = switchTask(CPU, Services, EL0, What == Switch && Stop, false))
    return E;
  // The paused check is answered only after the parent calls stop.
  // A completed worker supplies its own int result to that exact caller.
  if (Stop)
    return CPU.writeRegister(Info.Result,
                             {What == Switch ? 1u : uint32_t(*Result), 0});
  return llvm::Error::success();
}

j::Object KernelThread::report() const {
  constexpr llvm::StringLiteral States[] = {"configured", "failed",  "created",
                                            "ready",      "running", "paused",
                                            "stopping",   "exited",  "stopped"};
  j::Object O{{"function", Function},    {"name", Name},   {"node", Node},
              {"state", States[Status]}, {"errno", Error}, {"wakes", Wakes},
              {"checks", Checks}};
  if (!NameFormat.empty())
    O["name_format"] = NameFormat;
  if (Bound)
    O["bound_cpu"] = 0;
  if (SetNice)
    O["nice"] = *Nice;
  if (Status != Configured && Status != Failed)
    O["task"] = "0x" + llvm::utohexstr(Handle);
  if (!DataSymbol.empty())
    O["data"] = DataSymbol;
  if (!WakeSymbol.empty())
    O["wake_queue"] = WakeSymbol;
  if (StopCheck)
    O["stop_check"] = StopCheck;
  if (Result)
    O["result"] = *Result;
  return O;
}
} // namespace neverd::emulation::linux_supervisor
