//===- LinuxKernelRegulators.cpp - Regulator bulk consumers --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay regulator_bulk_data arrays in standalone kernel modules. Validate
/// every supply before publishing any consumer pointers or per-supply results.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

#include <map>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace limits::emulation;
using namespace llvm::support::endian;
namespace j = llvm::json;
constexpr unsigned MaxName = 256, MaxSupplies = 64, MaxRecords = 4096;

struct ActiveGroup {
  size_t Index;
  bool Managed;
  size_t Depth = 0;
};

struct History {
  std::map<std::string, ActiveGroup> Live;
  std::set<uint64_t> Handles;
  size_t Enabled = 0, Supplies = 0;

  llvm::Error acquire(KernelRegulators &Plan, const j::Object &O,
                      const std::string &ID, uint64_t MaxHandle) {
    auto &T = Plan.Transactions.back();
    if (auto E = keys(
            O, {"op", "group", "device", "supplies", "errno", "failed_index"}))
      return E;
    if (auto E = positive(O, "device", T.Device, MaxHandle))
      return E;
    if (Live.contains(ID))
      return failure("duplicate live regulator group");
    auto *Rows = O.getArray("supplies");
    if (!Rows || Rows->empty() || Rows->size() > MaxSupplies ||
        Rows->size() > MaxRecords - Supplies)
      return failure(
          "regulator group requires 1 to 64 supplies, up to 4096 total");
    Supplies += Rows->size();
    auto Index = number(O.get("failed_index"), "failed_index", 0);
    if (!Index)
      return Index.takeError();
    if (*Index >= Rows->size() || (!T.Error && O.get("failed_index")))
      return failure("invalid regulator failure index");
    T.Index = Plan.Groups.size();
    auto &Group = Plan.Groups.emplace_back();
    for (const auto &Row : *Rows) {
      const auto *S = Row.getAsObject();
      if (!S)
        return failure("regulator supply requires an object");
      if (auto E = keys(*S, {"name", "consumer", "init_load_uA"}))
        return E;
      auto Name = text(*S, "name", MaxName);
      if (!Name)
        return Name.takeError();
      KernelRegulators::Supply Item;
      Item.Name = std::move(*Name);
      if (S->get("init_load_uA")) {
        auto Load = number(S->get("init_load_uA"), "init_load_uA");
        if (!Load)
          return Load.takeError();
        if (!Plan.Load || *Load > INT32_MAX)
          return failure("invalid regulator initial load");
        Item.Load = uint32_t(*Load);
      }
      // A failed lookup nulls the remaining slots. Earlier consumers have
      // been put, but their pointer values are still in the caller's array.
      if (!T.Error || Group.Supplies.size() < *Index) {
        if (auto E = positive(*S, "consumer", Item.Consumer, MaxHandle))
          return E;
        if (!Handles.insert(Item.Consumer).second)
          return failure("duplicate regulator consumer");
      } else if (S->get("consumer"))
        return failure("failed regulator lookup cannot return a consumer");
      Group.Supplies.push_back(std::move(Item));
    }
    if (T.Error) {
      for (const auto &S : Group.Supplies)
        Handles.erase(S.Consumer);
    } else
      Live.emplace(ID,
                   ActiveGroup{T.Index, T.Function != "regulator_bulk_get"});
    return llvm::Error::success();
  }

  llvm::Error decode(KernelRegulators &Plan, const j::Object &O,
                     uint64_t MaxHandle) {
    auto Name = text(O, "op", 64);
    if (!Name)
      return Name.takeError();
    auto ID = text(O, "group", 128);
    if (!ID)
      return ID.takeError();
    auto &T = Plan.Transactions.emplace_back();
    T.Function = std::move(*Name);
    llvm::StringRef Op = T.Function;
    auto Error = number(O.get("errno"), "errno", 0);
    if (!Error)
      return Error.takeError();
    if (*Error > 4095)
      return failure("invalid regulator errno");
    T.Error = uint32_t(*Error);
    if (Op == "regulator_bulk_get" || Op == "devm_regulator_bulk_get" ||
        Op == "devm_regulator_bulk_get_exclusive") {
      if (auto E = acquire(Plan, O, *ID, MaxHandle))
        return E;
    } else {
      auto It = Live.find(*ID);
      if (It == Live.end())
        return failure("regulator operation requires a live group");
      auto &G = It->second;
      T.Index = G.Index;
      const auto &Members = Plan.Groups[T.Index].Supplies;
      if (Op == "regulator_bulk_enable") {
        if (auto E = keys(O, {"op", "group", "errors"}))
          return E;
        T.Errors.resize(Members.size(), 0);
        if (const auto *V = O.get("errors")) {
          const auto *Errors = V->getAsArray();
          if (!Errors || Errors->size() != Members.size())
            return failure("expected one enable result per regulator");
          for (size_t I = 0; I < Errors->size(); ++I) {
            auto Value = number(&(*Errors)[I], "regulator enable errno");
            if (!Value)
              return Value.takeError();
            if (*Value > 4095)
              return failure("invalid regulator enable errno");
            T.Errors[I] = uint32_t(*Value);
            if (!T.Error)
              T.Error = T.Errors[I];
          }
        }
        if (!T.Error) {
          ++G.Depth;
          ++Enabled;
        }
      } else if (Op == "regulator_bulk_disable") {
        if (auto E = keys(O, {"op", "group", "errno"}))
          return E;
        if (!G.Depth)
          return failure("unbalanced regulator bulk disable");
        if (!T.Error) {
          --G.Depth;
          --Enabled;
        }
      } else if (Op == "regulator_bulk_free") {
        if (auto E = keys(O, {"op", "group"}))
          return E;
        if (G.Managed || G.Depth)
          return failure("cannot free a managed or enabled regulator group");
        for (const auto &M : Members)
          Handles.erase(M.Consumer);
        Live.erase(It);
      } else
        return failure("unsupported regulator bulk operation");
    }
    T.Live = Live.size();
    T.Enabled = Enabled;
    return llvm::Error::success();
  }
};
} // namespace

llvm::Expected<KernelRegulators> decodeRegulators(const j::Value &Input,
                                                  bool I386) {
  auto *O = Input.getAsObject();
  if (!O)
    return failure("regulator_bulk requires an object");
  if (auto E = keys(*O, {"layout", "transactions"}))
    return std::move(E);
  auto Format = text(*O, "layout", 64);
  if (!Format)
    return Format.takeError();
  const unsigned W = I386 ? 4 : 8;
  KernelRegulators Result;
  if (*Format == "supply-consumer-ret") {
    Result.Consumer = W;
    Result.Status = 2 * W;
    Result.Stride = 3 * W;
  } else if (*Format == "supply-load-consumer-ret") {
    Result.Load = W;
    Result.Consumer = 2 * W;
    Result.Status = 3 * W;
    Result.Stride = 4 * W;
  } else if (*Format == "supply-consumer-load-ret") {
    Result.Consumer = W;
    Result.Load = 2 * W;
    Result.Status = 2 * W + 4;
    Result.Stride = 2 * W + 8;
  } else
    return failure("unsupported regulator_bulk_data layout");
  auto *Items = O->getArray("transactions");
  if (!Items || Items->empty() || Items->size() > MaxRecords)
    return failure("regulator_bulk requires 1 to 4096 transactions");
  History State;
  Result.Transactions.reserve(Items->size());
  for (const auto &Item : *Items) {
    auto *Op = Item.getAsObject();
    if (!Op)
      return failure("regulator transaction requires an object");
    if (auto E =
            State.decode(Result, *Op, (I386 ? UINT32_MAX : UINT64_MAX) - 4095))
      return std::move(E);
  }
  return Result;
}

llvm::Error KernelServices::regulatorCall(ExecutionBackend &CPU,
                                          const IntegerABI &ABI,
                                          llvm::StringRef Name,
                                          llvm::ArrayRef<uint64_t> Args) {
  auto &R = Regulators;
  if (R.Next >= R.Transactions.size())
    return failure("regulator bulk observations exhausted");
  const auto &T = R.Transactions[R.Next];
  if (Name != T.Function)
    return failure("unexpected regulator operation: " + Name);
  auto &G = R.Groups[T.Index];
  const bool Get = T.Device != 0, Free = Name == "regulator_bulk_free";
  if (Get && Args[0] != T.Device)
    return failure("regulator device mismatch");
  if (uint32_t(Args[Get ? 1 : 0]) != G.Supplies.size())
    return failure("regulator supply count mismatch");
  const uint64_t Address = Args[Get ? 2 : 1];
  const unsigned W = ABI.info().WordSize;
  const size_t Size = R.Stride * G.Supplies.size();
  if (!Address || Address % W || Address > ABI.info().wordMax() - (Size - 1) ||
      (!Get && G.Address != Address))
    return failure("invalid regulator bulk array address");
  auto Overlap = [&](uint64_t A, size_t N) {
    return A < Address ? Address - A < N : A - Address < Size;
  };
  if (Get)
    for (const auto &Other : R.Groups)
      if (Other.Address &&
          Overlap(Other.Address, R.Stride * Other.Supplies.size()))
        return failure("regulator array overlaps a live group");
  if (Size > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  auto Readable = CPU.canAccess(Address, Size, Read);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return failure("regulator array is not readable");
  llvm::SmallVector<uint8_t, 128> Bytes(Size);
  if (auto E = CPU.read(Address, Bytes))
    return E;
  Transferred += Size;
  llvm::SmallVector<BackingPatch, 4> Outputs;
  auto Word = [&](const uint8_t *P) -> uint64_t {
    return W == 4 ? read32le(P) : read64le(P);
  };
  for (size_t I = 0; I < G.Supplies.size(); ++I) {
    const auto &S = G.Supplies[I];
    auto *P = Bytes.data() + I * R.Stride;
    const auto Base = Address + I * R.Stride;
    const uint64_t Label = Word(P);
    if (!Label || Overlap(Label, S.Name.size() + 1))
      return failure("invalid regulator supply name pointer");
    auto Actual = string(CPU, Label, MaxName + 1);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != S.Name || (R.Load && read32le(P + R.Load) != S.Load))
      return failure("regulator supply name or initial load mismatch");
    if (!Get && Word(P + R.Consumer) != S.Consumer)
      return failure("regulator consumer mismatch");
    if (Get || Free) {
      const auto Value = Free ? 0 : S.Consumer;
      if (W == 4)
        write32le(P + R.Consumer, uint32_t(Value));
      else
        write64le(P + R.Consumer, Value);
      Outputs.push_back({Base + R.Consumer, {P + R.Consumer, W}});
    } else if (!T.Errors.empty()) {
      write32le(P + R.Status, uint32_t(0) - T.Errors[I]);
      Outputs.push_back({Base + R.Status, {P + R.Status, 4}});
    }
  }
  if (auto E = storePatches(CPU, Outputs))
    return E;
  if (!Free)
    if (auto E = CPU.writeRegister(
            ABI.info().Result,
            {(uint64_t(0) - T.Error) & ABI.info().wordMax(), 0}))
      return E;
  if (Get && !T.Error)
    G.Address = Address;
  if (Free)
    G.Address = 0;
  ++R.Next;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
