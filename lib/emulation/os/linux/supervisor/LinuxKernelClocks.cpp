//===- LinuxKernelClocks.cpp - Linux clock consumer calls ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Ordered calls on guest clock handles. Validate the complete reference
/// history before execution. Rates are observations, not a clock tree.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include <map>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using Transaction = KernelClocks::Transaction;
constexpr size_t MaxRecords = 4096, MaxConnection = 256;

struct Handle {
  uint64_t Core = 0, Device = 0;
  size_t Prepared = 0, Enabled = 0;
  bool Borrowed = false, AutoPrepare = false, AutoEnable = false;
};

// Consumer handles have separate lifetimes even when clk_is_match observes
// a shared provider. Only an explicitly acquired handle can be put.
struct History {
  explicit History(bool I386)
      : MaxWord(I386 ? UINT32_MAX : UINT64_MAX), MaxHandle(MaxWord - 4095) {}
  const uint64_t MaxWord, MaxHandle;
  std::map<uint64_t, Handle> Live;
  KernelClocks::Counts Counts;

  llvm::Error add(const j::Object &O, uint64_t Clock, Handle H) {
    H.Core = Clock;
    if (O.get("core"))
      if (auto E = positive(O, "core", H.Core, MaxHandle))
        return E;
    if (!Live.emplace(Clock, H).second)
      return failure("duplicate live clock handle");
    ++Counts.Live;
    Counts.Prepared += H.Prepared;
    Counts.Enabled += H.Enabled;
    return llvm::Error::success();
  }

  llvm::Error borrow(const j::Object &O) {
    if (auto E = keys(O, {"clock", "core", "prepared", "enabled"}))
      return E;
    uint64_t Clock = 0;
    if (auto E = positive(O, "clock", Clock, MaxHandle))
      return E;
    auto P = number(O.get("prepared"), "prepared", 0);
    if (!P)
      return P.takeError();
    auto N = number(O.get("enabled"), "enabled", 0);
    if (!N)
      return N.takeError();
    if (*P > MaxRecords || *N > MaxRecords || (*N && !*P))
      return failure("invalid initial clock reference counts");
    Handle H;
    H.Borrowed = true;
    H.Prepared = *P;
    H.Enabled = *N;
    return add(O, Clock, H);
  }

  llvm::Error rate(const j::Object &O, uint64_t &Dest) const {
    auto R = number(O.get("rate"), "rate");
    if (!R)
      return R.takeError();
    if (*R > MaxWord)
      return failure("clock rate exceeds guest unsigned long");
    Dest = *R;
    return llvm::Error::success();
  }

  llvm::Error acquire(const j::Object &O, Transaction &T, uint64_t Error) {
    if (auto E = keys(O, {"op", "device", "connection", "clock", "core", "rate",
                          "errno"}))
      return E;
    llvm::StringRef Name = T.Function;
    const bool Managed = Name.consume_front("devm_");
    if (!Name.consume_front("clk_get"))
      return failure("unsupported clock acquisition");
    const bool Optional = Name.consume_front("_optional");
    const bool WithRate = Name == "_enabled_with_rate";
    if ((!Managed && !Name.empty()) || (WithRate && !Optional) ||
        (!WithRate && !Name.empty() && Name != "_prepared" &&
         Name != "_enabled"))
      return failure("unsupported clock acquisition");
    auto Device = number(O.get("device"), "device");
    if (!Device)
      return Device.takeError();
    if (*Device > MaxHandle || (Managed && !*Device))
      return failure("invalid clock device");
    T.Arguments[0] = *Device;
    T.Count = WithRate ? 3 : 2;
    if (O.get("connection")) {
      auto Label = text(O, "connection", MaxConnection, true, true);
      if (!Label)
        return Label.takeError();
      T.Connection = std::move(*Label);
    }
    if (WithRate) {
      if (auto E = rate(O, T.Arguments[2]))
        return E;
    } else if (O.get("rate"))
      return failure("unexpected acquisition rate");
    if (Error) {
      if (O.get("clock") || O.get("core"))
        return failure("failed acquisition cannot return a clock");
      if (Optional && Name.empty() && Error == 2)
        return failure("absent optional clock requires clock zero");
      T.Result = uint64_t(0) - Error;
      return llvm::Error::success();
    }
    auto Clock = number(O.get("clock"), "clock");
    if (!Clock)
      return Clock.takeError();
    if (*Clock > MaxHandle || (!*Clock && (!Optional || O.get("core"))))
      return failure("invalid acquired clock handle");
    T.Result = *Clock;
    if (!*Clock)
      return llvm::Error::success();
    Handle H;
    H.Device = Managed ? *Device : 0;
    H.AutoEnable = WithRate || Name == "_enabled";
    H.AutoPrepare = H.AutoEnable || Name == "_prepared";
    H.Prepared = H.AutoPrepare;
    H.Enabled = H.AutoEnable;
    return add(O, *Clock, H);
  }

  llvm::Error put(const j::Object &O, Transaction &T, uint64_t Clock,
                  Handle *H) {
    const bool Managed = T.Function == "devm_clk_put";
    if (auto E = keys(O, {"op", "device", "clock"}))
      return E;
    if (Managed) {
      if (auto E = positive(O, "device", T.Arguments[0], MaxHandle))
        return E;
      T.Arguments[1] = Clock;
      T.Count = 2;
    } else if (O.get("device"))
      return failure("unexpected clk_put device");
    if (!H)
      return llvm::Error::success();
    if (H->Borrowed || H->Device != (Managed ? T.Arguments[0] : 0))
      return failure("clock handle owner mismatch");
    if (H->Prepared != H->AutoPrepare || H->Enabled != H->AutoEnable)
      return failure("clock handle still has consumer references");
    --Counts.Live;
    Counts.Prepared -= H->Prepared;
    Counts.Enabled -= H->Enabled;
    Live.erase(Clock);
    return llvm::Error::success();
  }

  llvm::Error change(const j::Object &O, Transaction &T, Handle *H,
                     uint64_t Error) {
    llvm::StringRef Name = T.Function;
    const bool Prepare = Name == "clk_prepare", Enable = Name == "clk_enable";
    if (Prepare || Enable) {
      if (auto E = keys(O, {"op", "clock", "errno"}))
        return E;
      T.Result = uint64_t(0) - Error;
      if (!H || Error)
        return llvm::Error::success();
      if (Enable && !H->Prepared)
        return failure("clock enable requires preparation");
      if (Enable) {
        ++H->Enabled;
        ++Counts.Enabled;
      } else {
        ++H->Prepared;
        ++Counts.Prepared;
      }
    } else {
      if (auto E = keys(O, {"op", "clock"}))
        return E;
      if (!H)
        return llvm::Error::success();
      if (Name == "clk_disable") {
        if (H->Enabled <= H->AutoEnable)
          return failure("no clock enable reference to release");
        --H->Enabled;
        --Counts.Enabled;
      } else {
        if (H->Prepared <= H->AutoPrepare || (H->Prepared == 1 && H->Enabled))
          return failure("unbalanced clock unprepare");
        --H->Prepared;
        --Counts.Prepared;
      }
    }
    return llvm::Error::success();
  }

  llvm::Error decode(const j::Object &O, Transaction &T) {
    auto Function = text(O, "op", 64);
    if (!Function)
      return Function.takeError();
    T.Function = std::move(*Function);
    llvm::StringRef Name = T.Function;
    auto Error = number(O.get("errno"), "errno", 0);
    if (!Error)
      return Error.takeError();
    if (*Error > 4095)
      return failure("invalid clock errno");
    if ((Name.starts_with("clk_get") && Name != "clk_get_rate") ||
        Name.starts_with("devm_clk_get"))
      return acquire(O, T, *Error);
    auto Clock = number(O.get("clock"), "clock");
    if (!Clock)
      return Clock.takeError();
    auto It = Live.find(*Clock);
    if (*Clock && It == Live.end())
      return failure("clock operation requires a live handle");
    if (!*Clock && *Error)
      return failure("null clock cannot report an error");
    Handle *H = *Clock ? &It->second : nullptr;
    T.Arguments[0] = *Clock;
    if (Name == "clk_put" || Name == "devm_clk_put")
      return put(O, T, *Clock, H);
    if (Name == "clk_prepare" || Name == "clk_enable" ||
        Name == "clk_disable" || Name == "clk_unprepare")
      return change(O, T, H, *Error);
    if (Name == "clk_is_match") {
      if (auto E = keys(O, {"op", "clock", "other"}))
        return E;
      auto Other = number(O.get("other"), "other");
      if (!Other)
        return Other.takeError();
      auto R = Live.find(*Other);
      if (*Other && R == Live.end())
        return failure("comparison requires a live clock handle");
      T.Count = 2;
      T.Arguments[1] = *Other;
      T.Result = *Clock == *Other || (H && *Other && H->Core == R->second.Core);
    } else if (Name == "clk_get_rate") {
      if (auto E = keys(O, {"op", "clock", "rate"}))
        return E;
      uint64_t Value = 0;
      if (auto E = rate(O, Value))
        return E;
      if (!H && Value)
        return failure("null clock must have zero rate");
      T.Result = Value;
    } else if (Name == "clk_set_rate" || Name == "clk_round_rate") {
      if (auto E = keys(O, {"op", "clock", "rate", "result", "errno"}))
        return E;
      T.Count = 2;
      if (auto E = rate(O, T.Arguments[1]))
        return E;
      if (Name == "clk_round_rate" && !*Error) {
        auto Result = number(O.get("result"), "result");
        if (!Result)
          return Result.takeError();
        if (*Result > MaxWord / 2 || (!H && *Result))
          return failure("invalid rounded clock rate");
        T.Result = *Result;
      } else {
        if (O.get("result"))
          return failure("unexpected clock result");
        T.Result = uint64_t(0) - *Error;
      }
    } else
      return failure("unsupported clock operation");
    return llvm::Error::success();
  }
};
} // namespace

llvm::Expected<KernelClocks> decodeClocks(const j::Value &Input, bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("clocks requires an object");
  if (auto E = keys(*O, {"initial", "transactions"}))
    return std::move(E);
  History State(I386);
  if (const auto *V = O->get("initial")) {
    const auto *Items = V->getAsArray();
    if (!Items || Items->size() > MaxRecords)
      return failure("clocks.initial accepts up to 4096 handles");
    for (const auto &Item : *Items) {
      const auto *H = Item.getAsObject();
      if (!H)
        return failure("initial clock requires an object");
      if (auto E = State.borrow(*H))
        return std::move(E);
    }
  }
  const auto *Items = O->getArray("transactions");
  if (!Items || Items->empty() || Items->size() > MaxRecords)
    return failure("clocks requires 1 to 4096 transactions");
  KernelClocks Result;
  Result.Current = State.Counts;
  Result.Transactions.reserve(Items->size());
  for (const auto &Item : *Items) {
    const auto *Op = Item.getAsObject();
    if (!Op)
      return failure("clock transaction requires an object");
    auto &T = Result.Transactions.emplace_back();
    if (auto E = State.decode(*Op, T))
      return std::move(E);
    T.After = State.Counts;
  }
  return Result;
}

llvm::Error KernelServices::clockCall(ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name,
                                      llvm::ArrayRef<uint64_t> Args) {
  if (Clocks.Next >= Clocks.Transactions.size())
    return failure("clock observations exhausted");
  const auto &T = Clocks.Transactions[Clocks.Next];
  if (Name != T.Function)
    return failure("unexpected clock operation: " + Name);
  for (unsigned I = 0; I < T.Count; ++I) {
    if (I == 1 && T.Connection) {
      if (!Args[I])
        return failure("missing clock connection");
      auto Label = string(CPU, Args[I], MaxConnection + 1);
      if (!Label)
        return Label.takeError();
      if (*Label != *T.Connection)
        return failure("clock connection mismatch");
    } else if (Args[I] != T.Arguments[I])
      return failure("clock argument mismatch: " + Name);
  }
  if (T.Result)
    if (auto E = CPU.writeRegister(ABI.info().Result,
                                   {*T.Result & ABI.info().wordMax(), 0}))
      return E;
  Clocks.Current = T.After;
  ++Clocks.Next;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
