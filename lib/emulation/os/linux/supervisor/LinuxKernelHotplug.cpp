//===- LinuxKernelHotplug.cpp - CPU hotplug registrations ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Register and remove CPU hotplug states. A single-instance state can
/// explicitly use the resident CPU 0 for synchronous module callbacks.
/// No hotplug transition or instance attachment occurs.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
} // namespace

llvm::Error KernelDrivers::decodeHotplug(const j::Object &O) {
  if (auto E =
          keys(O, {"cpuhp", "state", "dynamic_end", "assigned_state", "startup",
                   "teardown", "multi_instance", "online_cpu", "errno"}))
    return E;
  auto Name = text(O, "cpuhp", MaxNameBytes);
  if (!Name)
    return Name.takeError();
  auto State = number(O.get("state"), "state");
  if (!State)
    return State.takeError();
  auto Error = number(O.get("errno"), "errno");
  if (!Error)
    return Error.takeError();
  if (!*State || *State > INT32_MAX || *Error > 4095)
    return failure("invalid CPU hotplug state or errno");

  HotplugState H;
  if (O.get("multi_instance")) {
    auto Mode = O.getBoolean("multi_instance");
    if (!Mode)
      return failure("CPU hotplug multi_instance requires a boolean");
    H.MultiInstance = *Mode;
  }
  if (O.get("online_cpu")) {
    if (H.MultiInstance || O.getInteger("online_cpu") != 0)
      return failure(
          "CPU hotplug online_cpu requires 0 and multi_instance false");
    H.OnlineCPU0 = true;
  }
  H.State = static_cast<uint32_t>(*State);
  if (O.get("dynamic_end")) {
    // cpuhp_reserve_state searches an inclusive range. Its endpoints
    // depend on the enum in the selected kernel.
    auto End = number(O.get("dynamic_end"), "dynamic_end");
    if (!End)
      return End.takeError();
    if (*End < *State || *End > INT32_MAX)
      return failure("invalid CPU hotplug dynamic range");
    H.End = static_cast<uint32_t>(*End);
  }
  if (H.End && !*Error) {
    auto Assigned = number(O.get("assigned_state"), "assigned_state");
    if (!Assigned)
      return Assigned.takeError();
    if (*Assigned < H.State || *Assigned > H.End)
      return failure("assigned_state outside CPU hotplug dynamic range");
    H.Assigned = static_cast<uint32_t>(*Assigned);
  } else if (O.get("assigned_state"))
    return failure("assigned_state requires a successful dynamic registration");
  auto Callback = [&](llvm::StringRef Key, std::string &Dest) -> llvm::Error {
    if (O.get(Key)) {
      auto Symbol = text(O, Key, MaxNameBytes);
      if (!Symbol)
        return Symbol.takeError();
      Dest = std::move(*Symbol);
    }
    return llvm::Error::success();
  };
  if (auto E = Callback("startup", H.Startup))
    return E;
  if (auto E = Callback("teardown", H.Teardown))
    return E;
  if (H.Startup.empty() && H.Teardown.empty())
    return failure("CPU hotplug registration requires a callback");
  Record R;
  R.Symbol = std::move(*Name);
  R.Error = static_cast<unsigned>(*Error);
  R.Resource = std::move(H);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::HotplugState::report(j::Object &O) const {
  O["state"] = State;
  if (!MultiInstance)
    O["multi_instance"] = false;
  if (OnlineCPU0)
    O["online_cpu"] = 0;
  if (StartupStatus)
    O["startup_status"] = *StartupStatus;
  if (TeardownStatus)
    O["teardown_status"] = *TeardownStatus;
  if (End)
    O["dynamic_end"] = End;
  if (Assigned)
    O["assigned_state"] = Assigned;
  if (Start) {
    O["startup"] = Startup;
    O["startup_address"] = "0x" + llvm::utohexstr(Start);
  }
  if (Stop) {
    O["teardown"] = Teardown;
    O["teardown_address"] = "0x" + llvm::utohexstr(Stop);
  }
}

llvm::Expected<bool>
KernelDrivers::handleHotplug(KernelServices &Services, ExecutionBackend &CPU,
                             const IntegerABI &ABI, llvm::StringRef Name,
                             llvm::ArrayRef<uint64_t> Args) {
  const auto State = static_cast<uint32_t>(Args[0]);
  const bool Remove = Name == "__cpuhp_remove_state";
  if (PendingCall)
    return failure("nested CPU hotplug callback");
  const auto Invoke = static_cast<uint8_t>(Args[Remove ? 1 : 2]);
  if (Remove) {
    for (size_t I = 0; I < Next; ++I) {
      auto &R = Records[I];
      auto *H = std::get_if<HotplugState>(&R.Resource);
      if (!H || H->stateNumber() != State || !R.active())
        continue;
      if (Invoke && (!H->OnlineCPU0 || Invoke != 1))
        return failure("CPU hotplug callback invocation requires online_cpu 0");
      if (Invoke && H->Stop)
        PendingCall = DriverCall{DriverCall::CPUTeardown, H->Stop, 0, I};
      else
        R.Released = ++Releases;
      return true;
    }
    return failure("no matching active CPU hotplug state");
  }
  if (Next == Records.size())
    return registrationError(Name,
                             "driver registration observations exhausted");
  const auto &R = Records[Next];
  auto *H = std::get_if<HotplugState>(&R.Resource);
  if (!H || H->State != State)
    return registrationError(Name, "CPU hotplug state or order mismatch");
  if (Invoke && (!H->OnlineCPU0 || Invoke != 1))
    return failure("CPU hotplug callback invocation requires online_cpu 0");
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  auto Start = ABI.readArgument(CPU, (*SP)[0], 3);
  if (!Start)
    return Start.takeError();
  auto Stop = ABI.readArgument(CPU, (*SP)[0], 4);
  if (!Stop)
    return Stop.takeError();
  auto Multi = ABI.readArgument(CPU, (*SP)[0], 5);
  if (!Multi)
    return Multi.takeError();
  if (static_cast<uint8_t>(*Multi) != H->MultiInstance || *Start != H->Start ||
      *Stop != H->Stop)
    return registrationError(Name, "CPU hotplug mode or callback mismatch");
  auto Actual = Services.string(CPU, Args[1], R.Symbol.size() + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Symbol)
    return registrationError(Name, "CPU hotplug name mismatch");
  if (!R.Error)
    for (const auto &P : llvm::ArrayRef(Records).take_front(Next)) {
      auto *Previous = std::get_if<HotplugState>(&P.Resource);
      if (Previous && P.active() && Previous->stateNumber() == H->stateNumber())
        return failure("CPU hotplug state already in use");
    }
  if (!R.Error && Invoke && H->Start) {
    // The state is installed before startup. In particular, the module
    // may create a platform device while the setup call is suspended.
    PendingCall = DriverCall{DriverCall::CPUStartup, H->Start, 0, Next};
    ++Next;
    return true;
  }
  const auto Result = R.Error ? uint64_t(0) - R.Error : H->Assigned;
  if (auto E = CPU.writeRegister(ABI.info().Result, {Result, 0}))
    return std::move(E);
  ++Next;
  return true;
}
llvm::Error KernelDrivers::finishHotplug(ExecutionBackend &CPU,
                                         const IntegerABI &ABI,
                                         const DriverCall &Call) {
  auto Value = CPU.readRegister(ABI.info().Result);
  if (!Value)
    return Value.takeError();
  auto &R = Records[Call.Index];
  auto &H = std::get<HotplugState>(R.Resource);
  int32_t Status = static_cast<int32_t>((*Value)[0]);
  if (Call.Action == DriverCall::CPUTeardown) {
    H.TeardownStatus = Status;
    if (Status)
      return failure("CPU hotplug teardown callback must return zero");
    R.Released = ++Releases;
    return llvm::Error::success();
  }
  H.StartupStatus = Status;
  if (Status > 0 || Status < -4095)
    return failure(
        "CPU hotplug startup callback requires zero or a negative errno");
  // CPU 0 was the only eligible CPU. On failure there is no earlier CPU
  // whose startup succeeded and thus no rollback callback to dispatch.
  if (Status)
    R.Error = static_cast<unsigned>(-Status);
  auto Result = Status ? uint64_t(0) - R.Error : H.Assigned;
  return CPU.writeRegister(ABI.info().Result,
                           {Result & ABI.info().wordMax(), 0});
}
} // namespace neverd::emulation::linux_supervisor
