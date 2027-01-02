//===- LinuxKernelRuntimePM.cpp - Driver runtime power management ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay observed operations on a quiescent, independent device. Usage
/// counts must live in guest memory: the same driver can update them with
/// inlined atomic operations before, between and after imported helpers.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace llvm::support::endian;
namespace j = llvm::json;
using Transaction = KernelRuntimePM::Transaction;
constexpr uint32_t Active = 0, Suspended = 2;
constexpr uint32_t Async = 1, GetPut = 4, Auto = 8;
constexpr int Again = 11, Access = 13, Busy = 16, Invalid = 22;

llvm::Error decodeLayout(const j::Object &O, KernelRuntimePM::Layout &L,
                         unsigned Word) {
  if (auto E = keys(O, {"usage_count", "disable_depth", "runtime_status",
                        "last_status", "runtime_error", "autosuspend_delay",
                        "usb_interface_dev", "device_parent", "last_busy"}))
    return E;
  uint32_t Previous = 0;
  const auto Field = [&](llvm::StringRef Name, uint32_t &Value) -> llvm::Error {
    auto N = number(O.get(Name), Name);
    if (!N)
      return N.takeError();
    if (*N <= Previous || *N > 65532 || *N % 4)
      return failure("unordered, misaligned or out-of-range runtime_pm offset");
    Value = Previous = uint32_t(*N);
    return llvm::Error::success();
  };
  if (auto E = Field("usage_count", L.Usage))
    return E;
  if (auto E = Field("disable_depth", L.Depth))
    return E;
  if (auto E = Field("runtime_status", L.Status))
    return E;
  if (O.get("last_status"))
    if (auto E = Field("last_status", L.Last.emplace()))
      return E;
  if (auto E = Field("runtime_error", L.Error))
    return E;
  if (O.get("autosuspend_delay"))
    if (auto E = Field("autosuspend_delay", L.Delay.emplace()))
      return E;
  if (O.get("usb_interface_dev") || O.get("device_parent") ||
      O.get("last_busy")) {
    if (auto E = Field("last_busy", L.LastBusy))
      return E;
    uint64_t Interface = 0, Parent = 0;
    if (auto E = positive(O, "usb_interface_dev", Interface, 65532))
      return E;
    if (auto E = positive(O, "device_parent", Parent, L.Usage))
      return E;
    L.InterfaceDev = uint32_t(Interface);
    L.DeviceParent = uint32_t(Parent);
    if (L.LastBusy > 65528 || L.DeviceParent + Word > L.Usage ||
        L.DeviceParent % Word || L.InterfaceDev % Word || L.LastBusy % Word)
      return failure("invalid runtime PM USB interface layout");
  }
  return llvm::Error::success();
}

bool isPolicy(llvm::StringRef Name) {
  return Name == "pm_runtime_allow" || Name == "pm_runtime_forbid" ||
         Name == "pm_runtime_set_autosuspend_delay" ||
         Name == "__pm_runtime_use_autosuspend";
}

llvm::Error decodePolicy(const j::Object &O, Transaction &T) {
  if (T.Function == "pm_runtime_allow" || T.Function == "pm_runtime_forbid")
    return keys(O, {"op", "device", "usage"});

  const bool Set = T.Function == "pm_runtime_set_autosuspend_delay";
  if (auto E =
          keys(O, {"op", "device", "usage", Set ? "delay" : "use", "defer"}))
    return E;
  if (Set) {
    auto Delay = O.getInteger("delay");
    if (!Delay || *Delay < INT32_MIN || *Delay > INT32_MAX)
      return failure("expected a signed 32-bit autosuspend delay");
    T.Argument = uint32_t(*Delay);
  } else {
    auto Use = O.getBoolean("use");
    if (!Use)
      return failure("expected a boolean autosuspend setting");
    T.Argument = uint32_t(*Use);
    T.Boolean = true;
  }
  if (O.get("defer"))
    return boolean(O, "defer", T.Defer);
  return llvm::Error::success();
}

llvm::Error decodeCall(const j::Object &O, Transaction &T, uint64_t Limit,
                       std::optional<bool> &Legacy) {
  auto Op = text(O, "op", 64);
  if (!Op)
    return Op.takeError();
  T.Function = std::move(*Op);
  if (auto E = positive(O, "device", T.Device, Limit))
    return E;
  if (T.Device % 4)
    return failure("unaligned runtime_pm device");
  if (auto *V = O.get("usage")) {
    auto Count = number(V, "usage");
    if (!Count)
      return Count.takeError();
    if (*Count > INT32_MAX)
      return failure("invalid runtime_pm usage count");
    T.ExpectedUsage = uint32_t(*Count);
  }

  const auto &Name = T.Function;
  if (isPolicy(Name))
    return decodePolicy(O, T);
  if (Name == "pm_runtime_get_if_in_use") {
    // Older kernels inline this call using the two-argument get_if_active.
    if (Legacy.value_or(false))
      return failure("mixed pm_runtime_get_if_active ABIs");
    Legacy = false;
  }
  if (Name == "pm_runtime_enable" || Name == "pm_runtime_get_if_in_use")
    return keys(O, {"op", "device", "usage"});
  if (Name == "__pm_runtime_set_status") {
    if (auto E = keys(O, {"op", "device", "usage", "status"}))
      return E;
    auto S = number(O.get("status"), "status");
    if (!S)
      return S.takeError();
    if (*S != Active && *S != Suspended)
      return failure("expected a stable runtime PM status");
    T.Argument = uint32_t(*S);
    return llvm::Error::success();
  }
  if (Name == "__pm_runtime_disable" || Name == "pm_runtime_get_if_active") {
    const bool Disable = Name == "__pm_runtime_disable";
    const llvm::StringRef Field =
        Disable ? "check_resume" : "ignore_usage_count";
    if (auto E = keys(O, {"op", "device", "usage", Field}))
      return E;
    const auto B = O.getBoolean(Field);
    if (!Disable) {
      // The older import takes a bool. Newer drivers use a separate
      // pm_runtime_get_if_in_use() for the conditional increment.
      if (Legacy && *Legacy != bool(B))
        return failure("mixed pm_runtime_get_if_active ABIs");
      Legacy = bool(B);
      if (O.getString(Field) == "implicit")
        return llvm::Error::success();
    }
    if (!B)
      return failure("missing or invalid runtime PM boolean argument");
    T.Argument = uint32_t(*B);
    T.Boolean = true;
    return llvm::Error::success();
  }

  const bool Get = Name == "usb_autopm_get_interface" ||
                   Name == "usb_autopm_get_interface_async";
  const bool Put = Name == "usb_autopm_put_interface" ||
                   Name == "usb_autopm_put_interface_async";
  const bool CountOnly = Name == "usb_autopm_get_interface_no_resume" ||
                         Name == "usb_autopm_put_interface_no_suspend";
  if (Put || CountOnly)
    if (auto E = positive(O, "parent", T.Parent, Limit))
      return E;
  if (CountOnly)
    return keys(O, {"op", "device", "usage", "parent"});

  const bool Resume = Get || Name == "__pm_runtime_resume";
  const bool Idle = Put || Name == "__pm_runtime_idle";
  if (!Resume && !Idle && Name != "__pm_runtime_suspend")
    return failure("unsupported runtime_pm operation");
  uint32_t Flags;
  if (Get || Put) {
    if (auto E = keys(O, {"op", "device", "usage", "parent", "errno",
                          "latch_error", "defer"}))
      return E;
    if (Get && O.get("parent"))
      return failure("USB runtime get does not mark the parent busy");
    Flags = GetPut | (llvm::StringRef(Name).ends_with("_async") ? Async : 0);
  } else {
    if (auto E = keys(O, {"op", "device", "usage", "flags", "errno",
                          "latch_error", "defer"}))
      return E;
    auto F = number(O.get("flags"), "flags");
    if (!F)
      return F.takeError();
    if (*F > 15 || (Resume && (*F & Auto)))
      return failure("unsupported runtime_pm flags");
    Flags = uint32_t(*F);
  }
  T.Argument = Flags;
  if (O.get("defer")) {
    if (Resume || (Flags & Async) || (!Idle && !(Flags & Auto)))
      return failure("defer requires a synchronous idle or autosuspend");
    if (auto E = boolean(O, "defer", T.Defer))
      return E;
  }
  auto Error = number(O.get("errno"), "errno", 0);
  if (!Error)
    return Error.takeError();
  if (*Error > 4095 || (*Error && ((Flags & Async) || T.Defer)) ||
      (*Error == Access && !Idle))
    return failure("invalid or ambiguous runtime PM callback error");
  T.Error = uint32_t(*Error);
  if (Resume && T.Error) {
    auto Latch = O.getBoolean("latch_error");
    if (!Latch)
      return failure("failed resume requires an explicit latch_error");
    T.Latch = *Latch;
  } else if (O.get("latch_error")) {
    return failure("latch_error is only valid for failed resume");
  } else {
    T.Latch = !Idle && T.Error != Again && T.Error != Busy;
  }
  return llvm::Error::success();
}

/// Model only a stable state at the import boundary. No workqueue, parent,
/// supplier, accounting clock or hardware callbacks run in this service.
struct DevicePower {
  uint32_t Usage = 0, DepthWord = 0, Status = 0, Last = 0, Error = 0, Delay = 0;

  // These two policy bits share the first four bytes with disable_depth.
  // The optional extended layout identifies the supported bit positions.
  static constexpr uint32_t RuntimeAuto = 1U << 7, UseAutosuspend = 1U << 11;

  llvm::Expected<int> applyPolicy(const Transaction &T) {
    const bool Enabled = !(DepthWord & 7) && !Error;
    const auto Block = [&]() -> llvm::Expected<int> {
      if (Usage == INT32_MAX)
        return failure("runtime PM usage count overflow");
      ++Usage;
      if (Enabled)
        Status = Active;
      return 0;
    };
    if (T.Function == "pm_runtime_forbid") {
      if (!(DepthWord & RuntimeAuto))
        return 0;
      DepthWord &= ~RuntimeAuto;
      return Block();
    }
    if (T.Function == "pm_runtime_allow") {
      if (DepthWord & RuntimeAuto)
        return 0;
      if (!Usage)
        return failure("unbalanced runtime PM allow");
      DepthWord |= RuntimeAuto;
      --Usage;
      // The corresponding idle request is asynchronous.
      return 0;
    }

    // update_autosuspend holds exactly one reference while the device
    // uses autosuspend with a negative delay, regardless of the order in
    // which the two settings change.
    const auto Prevented = [&] {
      return (DepthWord & UseAutosuspend) && Delay > INT32_MAX;
    };
    const bool WasBlocked = Prevented();
    if (T.Function == "pm_runtime_set_autosuspend_delay")
      Delay = *T.Argument;
    else if (*T.Argument)
      DepthWord |= UseAutosuspend;
    else
      DepthWord &= ~UseAutosuspend;
    if (Prevented()) {
      if (T.Defer)
        return failure("negative autosuspend delay cannot defer an idle");
      if (!WasBlocked)
        return Block();
      return 0;
    }
    if (WasBlocked) {
      if (!Usage)
        return failure("unbalanced autosuspend reference");
      --Usage;
    }
    const bool Idle = Enabled && !Usage && Status == Active;
    if (T.Defer && (!Idle || !(DepthWord & UseAutosuspend) || !Delay))
      return failure("unused autosuspend deferral");
    if (Idle && !T.Defer)
      Status = Suspended;
    return 0;
  }

  llvm::Expected<int> apply(const Transaction &T, bool HasLast) {
    if (Usage > INT32_MAX || (T.ExpectedUsage && *T.ExpectedUsage != Usage))
      return failure("runtime PM usage count mismatch");
    if (Status != Active && Status != Suspended)
      return failure("runtime PM device is in transition");
    const auto &Name = T.Function;
    if (isPolicy(Name))
      return applyPolicy(T);
    const auto Depth = DepthWord & 7;
    if (Name == "pm_runtime_enable") {
      if (!Depth)
        return failure("unbalanced pm_runtime_enable");
      --DepthWord;
      if (Depth == 1 && HasLast)
        Last = UINT32_MAX;
      return 0;
    }
    if (Name == "__pm_runtime_disable") {
      if (Depth == 7)
        return failure("runtime PM disable depth overflow");
      ++DepthWord;
      if (!Depth && HasLast)
        Last = Status;
      return 0;
    }
    if (Name == "__pm_runtime_set_status") {
      if (!Depth && !Error)
        return -Again;
      Status = *T.Argument;
      Error = 0;
      return 0;
    }
    if (Name == "pm_runtime_get_if_active" ||
        Name == "pm_runtime_get_if_in_use") {
      if (Depth)
        return -Invalid;
      const bool Ignore =
          Name == "pm_runtime_get_if_active" && T.Argument.value_or(1);
      if (Status != Active || (!Ignore && !Usage))
        return 0;
      if (Usage == INT32_MAX)
        return failure("runtime PM usage count overflow");
      ++Usage;
      return 1;
    }

    if (Name == "usb_autopm_get_interface_no_resume") {
      if (Usage == INT32_MAX)
        return failure("runtime PM usage count overflow");
      ++Usage;
      return 0;
    }
    if (Name == "usb_autopm_put_interface_no_suspend") {
      if (Usage)
        --Usage;
      return 0;
    }
    const bool Resume = Name == "__pm_runtime_resume" ||
                        Name == "usb_autopm_get_interface" ||
                        Name == "usb_autopm_get_interface_async";
    const uint32_t Flags = *T.Argument;
    // A failed get_sync still owns the reference. resume_and_get drops
    // that reference in the calling module, using an inline atomic update.
    const auto Early = [&](int Result) -> llvm::Expected<int> {
      if (T.Error || T.Defer)
        return failure("unused runtime PM callback or deferral");
      return Result;
    };
    if (Flags & GetPut) {
      if (Resume) {
        if (Usage == INT32_MAX)
          return failure("runtime PM usage count overflow");
        ++Usage;
      } else {
        if (!Usage)
          return failure("unbalanced runtime PM put");
        if (--Usage)
          return Early(0);
      }
    }
    if (Error)
      return Early(-Invalid);
    if (Depth) {
      if (Resume && HasLast && Status == Active && Last == Active)
        return Early(1);
      return Early(-Access);
    }
    if (!Resume && Usage)
      return Early(-Again);
    if (Status == (Resume ? Active : Suspended))
      return Early(Name == "__pm_runtime_idle" ? -Again : 1);
    if ((Flags & Async) || T.Defer)
      return 0;
    if (T.Error) {
      if (T.Latch)
        Error = uint32_t(0) - T.Error;
      return -int(T.Error);
    }
    Status = Resume ? Active : Suspended;
    return 0;
  }
};
} // namespace

llvm::Expected<KernelRuntimePM> decodeRuntimePM(const j::Value &Input,
                                                bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("runtime_pm requires an object");
  if (auto E = keys(*O, {"layout", "transactions"}))
    return std::move(E);
  const auto *Layout = O->getObject("layout");
  if (!Layout)
    return failure("runtime_pm requires a device layout");
  KernelRuntimePM Result;
  const unsigned Word = I386 ? 4 : 8;
  if (auto E = decodeLayout(*Layout, Result.Fields, Word))
    return std::move(E);
  const auto *Records = O->getArray("transactions");
  if (!Records || Records->empty() || Records->size() > 4096)
    return failure("runtime_pm requires 1 to 4096 transactions");
  const auto &F = Result.Fields;
  const auto End = F.LastBusy ? F.LastBusy + 4 : F.Delay.value_or(F.Error);
  const uint64_t Limit = (I386 ? UINT32_MAX : UINT64_MAX) - 4095 - End - 3;
  std::optional<bool> Legacy;
  for (const auto &Row : *Records) {
    const auto *Call = Row.getAsObject();
    if (!Call)
      return failure("runtime_pm transaction requires an object");
    auto &T = Result.Transactions.emplace_back();
    if (auto E = decodeCall(*Call, T, Limit, Legacy))
      return std::move(E);
    if (llvm::StringRef(T.Function).starts_with("usb_autopm_")) {
      if (!F.InterfaceDev || T.Device <= F.InterfaceDev || T.Device % Word ||
          T.Parent % Word)
        return failure(
            "USB runtime PM requires an aligned interface and layout");
      if (T.Parent && T.Parent + End + 4 > T.Device - F.InterfaceDev &&
          T.Parent < T.Device + End + 4)
        return failure("USB runtime PM parent overlaps its interface");
    }
    if (isPolicy(T.Function) && !Result.Fields.Delay)
      return failure("runtime PM policy requires the autosuspend layout");
  }
  return Result;
}

llvm::Error KernelServices::runtimePMCall(ExecutionBackend &CPU,
                                          const IntegerABI &ABI,
                                          llvm::StringRef Name,
                                          llvm::ArrayRef<uint64_t> Args) {
  if (RuntimePM.Next == RuntimePM.Transactions.size())
    return failure("runtime_pm transactions exhausted");
  const auto &T = RuntimePM.Transactions[RuntimePM.Next];
  const auto &F = RuntimePM.Fields;
  const bool USB = Name.starts_with("usb_autopm_");
  const uint64_t Target = USB ? T.Device - F.InterfaceDev : T.Device;
  if (Name != T.Function || Args[0] != Target ||
      (!USB && T.Argument &&
       (T.Boolean ? uint8_t(Args[1]) : uint32_t(Args[1])) != *T.Argument))
    return failure("runtime PM operation, device or argument mismatch");

  const bool Policy = isPolicy(Name);
  DevicePower State;
  struct Field {
    uint32_t Offset;
    uint32_t &Value;
    uint8_t Bytes[4] = {};
  } Fields[] = {{F.Usage, State.Usage},   {F.Depth, State.DepthWord},
                {F.Status, State.Status}, {F.Last.value_or(0), State.Last},
                {F.Error, State.Error},   {Policy ? *F.Delay : 0, State.Delay}};
  const auto Word = ABI.info().WordSize;
  const unsigned Bytes =
      (F.Last ? 20 : 16) + (Policy ? 4 : 0) + (T.Parent ? Word : 0);
  if (Bytes > limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  // interface_to_usbdev(intf)->dev is exactly intf->dev.parent.
  // Validate the pointer before publishing any change to either device.
  uint8_t LastBusy[8];
  if (T.Parent) {
    if (!Time.MonotonicNS)
      return failure("USB runtime PM requires monotonic_ns");
    uint8_t Pointer[8];
    const auto Address = T.Device + F.DeviceParent;
    auto Readable = CPU.canAccess(Address, Word, Read);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return failure("USB runtime PM parent is not readable");
    if (auto E =
            CPU.read(Address, llvm::MutableArrayRef(Pointer).take_front(Word)))
      return E;
    if ((Word == 4 ? read32le(Pointer) : read64le(Pointer)) != T.Parent)
      return failure("USB runtime PM parent mismatch");
    write64le(LastBusy, *Time.MonotonicNS);
  }
  for (auto &Field : Fields) {
    if (!Field.Offset)
      continue;
    const auto Address = T.Device + Field.Offset;
    auto Readable = CPU.canAccess(Address, sizeof(Field.Bytes), Read);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return failure("runtime PM fields are not readable");
    if (auto E = CPU.read(Address, Field.Bytes))
      return E;
    Field.Value = read32le(Field.Bytes);
  }
  Transferred += Bytes;
  auto Result = State.apply(T, F.Last.has_value());
  if (!Result)
    return Result.takeError();
  const bool USBGet = Name == "usb_autopm_get_interface" ||
                      Name == "usb_autopm_get_interface_async";
  if (USBGet) {
    // A failed USB get releases its reference before returning to the
    // driver. A device that was already active is also a successful get.
    if (*Result < 0)
      --State.Usage;
    else
      *Result = 0;
  }
  llvm::SmallVector<BackingPatch, 4> Outputs;
  if (T.Parent)
    Outputs.push_back({T.Parent + F.LastBusy, LastBusy});
  for (auto &Field : Fields)
    if (Field.Offset && Field.Value != read32le(Field.Bytes)) {
      write32le(Field.Bytes, Field.Value);
      Outputs.push_back({T.Device + Field.Offset, Field.Bytes});
    }
  if (auto E = storePatches(CPU, Outputs))
    return E;
  if ((!USB || USBGet) && !Policy && Name != "pm_runtime_enable" &&
      Name != "__pm_runtime_disable")
    if (auto E = CPU.writeRegister(
            ABI.info().Result, {uint64_t(*Result) & ABI.info().wordMax(), 0}))
      return E;
  ++RuntimePM.Next;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
