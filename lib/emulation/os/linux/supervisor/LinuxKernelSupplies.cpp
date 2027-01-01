//===- LinuxKernelSupplies.cpp - Regulator consumers ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate ownership and ordered single-supply observations. A transaction
/// only advances once the guest supplies the expected arguments.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include <map>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using Transaction = KernelSupplies::Transaction;
constexpr size_t MaxRecords = 4096, MaxSupply = 256;

enum class Owner { Borrowed, Managed, Plain };
struct Handle {
  Owner Source;
  size_t Depth;
};

struct History {
  uint64_t MaxHandle;
  KernelSupplies::Counts Current;
  std::map<uint64_t, Handle> Live;

  explicit History(bool I386)
      : MaxHandle((I386 ? UINT32_MAX : UINT64_MAX) - 4095) {}

  llvm::Error bind(const j::Object &O, Owner Source, uint64_t MaxDepth,
                   uint64_t &Consumer) {
    if (auto E = positive(O, "consumer", Consumer, MaxHandle))
      return E;
    auto Depth = number(O.get("enabled"), "enabled", 0);
    if (!Depth)
      return Depth.takeError();
    if (*Depth > MaxDepth || (O.get("enabled") && !MaxDepth))
      return failure("invalid initial regulator enable count");
    if (!Live.emplace(Consumer, Handle{Source, size_t(*Depth)}).second)
      return failure("duplicate live regulator consumer");
    ++Current.Live;
    Current.Enabled += size_t(*Depth);
    return llvm::Error::success();
  }

  static llvm::Error readResult(const j::Object &O, Transaction &T,
                                uint64_t Error, uint64_t Limit = INT32_MAX) {
    if (Error) {
      if (O.get("value"))
        return failure("failed regulator read cannot return a value");
    } else {
      auto Result = number(O.get("value"), "value");
      if (!Result)
        return Result.takeError();
      if (*Result > Limit)
        return failure("invalid regulator reading");
      T.Result = *Result;
    }
    return llvm::Error::success();
  }

  llvm::Error acquire(const j::Object &O, Transaction &T, llvm::StringRef Op,
                      bool Managed, uint64_t Error) {
    auto Device = number(O.get("device"), "device");
    if (!Device)
      return Device.takeError();
    if (*Device > MaxHandle || (!*Device && Managed))
      return failure("invalid regulator device");
    T.Handle = *Device;
    auto Name = text(O, "supply", MaxSupply);
    if (!Name)
      return Name.takeError();
    T.Supply = std::move(*Name);

    // The managed helpers return status or voltage. They keep one
    // enable reference but never pass the consumer pointer to the guest.
    if (Managed && (Op == "regulator_get_enable" ||
                    Op == "regulator_get_enable_optional" ||
                    Op == "regulator_get_enable_read_voltage")) {
      if (Op == "regulator_get_enable_read_voltage") {
        if (auto E = keys(O, {"op", "device", "supply", "errno", "value"}))
          return E;
        if (auto E = readResult(O, T, Error))
          return E;
      } else if (auto E = keys(O, {"op", "device", "supply", "errno"}))
        return E;
      if (!Error) {
        ++Current.Live;
        ++Current.Enabled;
      }
      return llvm::Error::success();
    }

    if (Op != "regulator_get" && Op != "regulator_get_optional" &&
        Op != "regulator_get_exclusive")
      return failure("unsupported regulator acquisition");
    if (auto E =
            keys(O, {"op", "device", "supply", "errno", "consumer", "enabled"}))
      return E;
    if (Error) {
      if (O.get("consumer") || O.get("enabled"))
        return failure("failed regulator lookup cannot return a consumer");
      return llvm::Error::success();
    }
    uint64_t Consumer;
    if (auto E = bind(O, Managed ? Owner::Managed : Owner::Plain,
                      Op == "regulator_get_exclusive" ? 1 : 0, Consumer))
      return E;
    T.Result = Consumer;
    return llvm::Error::success();
  }

  static llvm::Error parameter(const j::Object &O, Transaction &T,
                               llvm::StringRef Key) {
    auto N = number(O.get(Key), Key);
    if (!N)
      return N.takeError();
    if (*N > INT32_MAX)
      return failure("invalid regulator parameter: " + Key);
    T.Parameters[T.Count++] = uint32_t(*N);
    return llvm::Error::success();
  }

  llvm::Error decode(const j::Object &O, Transaction &T) {
    auto Function = text(O, "op", 64);
    if (!Function)
      return Function.takeError();
    T.Function = std::move(*Function);
    llvm::StringRef Op = T.Function;
    const bool Managed = Op.consume_front("devm_");
    auto Error = number(O.get("errno"), "errno", 0);
    if (!Error)
      return Error.takeError();
    if (*Error > 4095)
      return failure("invalid regulator errno");
    T.Result = uint64_t(0) - *Error;
    if (Op == "regulator_get" || Op == "regulator_get_optional" ||
        Op == "regulator_get_exclusive" ||
        Op.starts_with("regulator_get_enable"))
      return acquire(O, T, Op, Managed, *Error);
    if (auto E = positive(O, "consumer", T.Handle, MaxHandle))
      return E;
    auto It = Live.find(T.Handle);
    if (It == Live.end())
      return failure("regulator operation requires a live consumer");
    auto &H = It->second;
    if (Op == "regulator_put") {
      if (auto E = keys(O, {"op", "consumer"}))
        return E;
      if (H.Source != (Managed ? Owner::Managed : Owner::Plain) || H.Depth)
        return failure(
            "regulator release with mismatched owner or active enables");
      Live.erase(It);
      --Current.Live;
      T.Result.reset();
    } else if (Managed)
      return failure("unsupported managed regulator operation");
    else if (Op == "regulator_enable" || Op == "regulator_disable") {
      if (auto E = keys(O, {"op", "consumer", "errno"}))
        return E;
      if (Op == "regulator_disable" && !H.Depth)
        return failure("unbalanced regulator disable");
      if (!*Error) {
        if (Op == "regulator_enable") {
          ++H.Depth;
          ++Current.Enabled;
        } else {
          --H.Depth;
          --Current.Enabled;
        }
      }
    } else if (Op == "regulator_get_voltage" ||
               Op == "regulator_get_current_limit" ||
               Op == "regulator_is_enabled") {
      if (auto E = keys(O, {"op", "consumer", "errno", "value"}))
        return E;
      return readResult(O, T, *Error,
                        Op == "regulator_is_enabled" ? 1 : INT32_MAX);
    } else if (Op == "regulator_set_load") {
      if (auto E = keys(O, {"op", "consumer", "errno", "load_uA"}))
        return E;
      return parameter(O, T, "load_uA");
    } else if (Op == "regulator_set_voltage" ||
               Op == "regulator_set_current_limit") {
      const bool Voltage = Op == "regulator_set_voltage";
      llvm::StringRef Min = Voltage ? "min_uV" : "min_uA";
      llvm::StringRef Max = Voltage ? "max_uV" : "max_uA";
      if (auto E = keys(O, {"op", "consumer", "errno", Min, Max}))
        return E;
      if (auto E = parameter(O, T, Min))
        return E;
      if (auto E = parameter(O, T, Max))
        return E;
      if (T.Parameters[0] > T.Parameters[1])
        return failure("inverted regulator range");
    } else
      return failure("unsupported regulator operation");
    return llvm::Error::success();
  }
};
} // namespace

llvm::Expected<KernelSupplies> decodeSupplies(const j::Value &Input,
                                              bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("regulators requires an object");
  if (auto E = keys(*O, {"initial", "transactions"}))
    return std::move(E);
  History State(I386);
  if (const auto *V = O->get("initial")) {
    const auto *Rows = V->getAsArray();
    if (!Rows || Rows->size() > MaxRecords)
      return failure("regulators.initial accepts up to 4096 consumers");
    for (const auto &Row : *Rows) {
      const auto *Entry = Row.getAsObject();
      if (!Entry)
        return failure("initial regulator consumer requires an object");
      if (auto E = keys(*Entry, {"consumer", "enabled"}))
        return std::move(E);
      uint64_t Consumer;
      if (auto E = State.bind(*Entry, Owner::Borrowed, MaxRecords, Consumer))
        return std::move(E);
    }
  }
  const auto *Rows = O->getArray("transactions");
  if (!Rows || Rows->empty() || Rows->size() > MaxRecords)
    return failure("regulators requires 1 to 4096 transactions");
  KernelSupplies Plan;
  Plan.Current = State.Current;
  Plan.Transactions.reserve(Rows->size());
  for (const auto &Row : *Rows) {
    const auto *Op = Row.getAsObject();
    if (!Op)
      return failure("regulator transaction requires an object");
    auto &T = Plan.Transactions.emplace_back();
    if (auto E = State.decode(*Op, T))
      return std::move(E);
    T.After = State.Current;
  }
  return Plan;
}

llvm::Error KernelServices::supplyCall(ExecutionBackend &CPU,
                                       const IntegerABI &ABI,
                                       llvm::StringRef Name,
                                       llvm::ArrayRef<uint64_t> Args) {
  if (Supplies.Next >= Supplies.Transactions.size())
    return failure("regulator observations exhausted");
  const auto &T = Supplies.Transactions[Supplies.Next];
  if (Name != T.Function)
    return failure("unexpected regulator operation: " + Name);
  if (Args[0] != T.Handle)
    return failure("regulator device or consumer mismatch");
  if (!T.Supply.empty()) {
    if (!Args[1])
      return failure("missing regulator supply name");
    auto Actual = string(CPU, Args[1], MaxSupply + 1);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != T.Supply)
      return failure("regulator supply name mismatch");
  }
  for (unsigned I = 0; I < T.Count; ++I)
    if (uint32_t(Args[I + 1]) != T.Parameters[I])
      return failure("regulator parameter mismatch: " + Name);
  if (T.Result)
    if (auto E = CPU.writeRegister(ABI.info().Result,
                                   {*T.Result & ABI.info().wordMax(), 0}))
      return E;
  Supplies.Current = T.After;
  ++Supplies.Next;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
