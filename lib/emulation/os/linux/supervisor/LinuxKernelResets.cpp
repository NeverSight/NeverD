//===- LinuxKernelResets.cpp - Linux reset consumer calls --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replay ordered reset consumer calls. Initial handles belong to the caller.
/// The reset provider's return values come from the supplied observations.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include <map>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using Transaction = KernelResets::Transaction;
constexpr size_t MaxRecords = 4096, MaxConnection = 256;
constexpr uint32_t Shared = 1, Optional = 2, Acquired = 4, Deasserted = 8;

struct Line {
  bool IsShared = false, Owned = false, CanPut = false;
  size_t DeassertCount = 0, TriggeredCount = 0;
};

struct History {
  uint64_t MaxHandle;
  std::optional<bool> FlagsABI;
  std::map<uint64_t, Line> Live;
  KernelResets::Counts Counts;

  llvm::Error add(uint64_t Reset, Line L) {
    if (!Live.emplace(Reset, L).second)
      return failure("duplicate live reset handle");
    ++Counts.Live;
    Counts.Acquired += L.Owned;
    Counts.DeassertCount += L.DeassertCount;
    Counts.TriggeredCount += L.TriggeredCount;
    return llvm::Error::success();
  }

  llvm::Error borrow(const j::Object &O) {
    if (auto E =
            keys(O, {"reset", "flags", "deassert_count", "triggered_count"}))
      return E;
    uint64_t Reset = 0;
    if (auto E = positive(O, "reset", Reset, MaxHandle))
      return E;
    auto Flags = number(O.get("flags"), "flags");
    if (!Flags)
      return Flags.takeError();
    if (*Flags && *Flags != Shared && *Flags != Acquired)
      return failure("invalid initial reset flags");
    auto D = number(O.get("deassert_count"), "deassert_count", 0);
    if (!D)
      return D.takeError();
    auto T = number(O.get("triggered_count"), "triggered_count", 0);
    if (!T)
      return T.takeError();
    if (*D > MaxRecords || *T > MaxRecords || (*D && *T) ||
        ((*D || *T) && *Flags != Shared))
      return failure("invalid initial shared reset counts");
    return add(Reset, Line{*Flags == Shared, *Flags == Acquired, false,
                           size_t(*D), size_t(*T)});
  }

  llvm::Error get(const j::Object &O, Transaction &T, uint64_t Error) {
    if (auto E = keys(O, {"op", "device", "connection", "index", "flags",
                          "reset", "errno"}))
      return E;
    if (!FlagsABI)
      return failure("reset getter requires get_abi");
    if (auto E = positive(O, "device", T.Handle, MaxHandle))
      return E;
    T.Get = true;
    if (O.get("connection")) {
      auto Label = text(O, "connection", MaxConnection, true, true);
      if (!Label)
        return Label.takeError();
      T.Connection = std::move(*Label);
    }
    auto Index = number(O.get("index"), "index", 0);
    if (!Index)
      return Index.takeError();
    if (*Index > INT32_MAX)
      return failure("invalid reset index");
    T.Index = uint32_t(*Index);
    const bool Managed = T.Function == "__devm_reset_control_get";
    auto Flags = number(O.get("flags"), "flags");
    if (!Flags)
      return Flags.takeError();
    if (*Flags > 15 || ((*Flags & Shared) && (*Flags & Acquired)) ||
        ((*Flags & Deasserted) &&
         (!*FlagsABI || !Managed || !(*Flags & (Shared | Acquired)))))
      return failure("invalid reset acquisition flags");
    T.Flags = uint32_t(*Flags);
    if (Error) {
      if (O.get("reset"))
        return failure("failed acquisition cannot return a reset");
      T.Result = uint64_t(0) - Error;
      return llvm::Error::success();
    }
    auto Reset = number(O.get("reset"), "reset");
    if (!Reset)
      return Reset.takeError();
    if (*Reset > MaxHandle || (!*Reset && !(T.Flags & Optional)))
      return failure("invalid acquired reset handle");
    T.Result = *Reset;
    if (!*Reset)
      return llvm::Error::success();
    Line L;
    L.IsShared = T.Flags & Shared;
    L.Owned = T.Flags & Acquired;
    L.CanPut = !Managed;
    L.DeassertCount = L.IsShared && (T.Flags & Deasserted);
    return add(*Reset, L);
  }

  // Shared assert/deassert is reference counted. Pulse/reset has a
  // separate counter. Only the first pulse reaches the provider and a
  // failed pulse restores its counter. Assert and deassert don't roll back.
  llvm::Error shared(llvm::StringRef Op, Line &L, uint64_t Error) {
    if (Op == "reset" || Op == "rearm") {
      if (L.DeassertCount)
        return failure("shared reset pulse during deassert");
      if (Op == "rearm") {
        if (!L.TriggeredCount || Error)
          return failure("invalid shared reset rearm");
        --L.TriggeredCount;
        --Counts.TriggeredCount;
      } else if (!Error) {
        ++L.TriggeredCount;
        ++Counts.TriggeredCount;
      } else if (L.TriggeredCount)
        return failure("repeated shared pulse cannot report an error");
    } else {
      if (L.TriggeredCount)
        return failure("shared reset transition during pulse");
      if (Op == "deassert") {
        if (L.DeassertCount && Error)
          return failure("repeated shared deassert cannot report an error");
        ++L.DeassertCount;
        ++Counts.DeassertCount;
      } else {
        if (!L.DeassertCount || (L.DeassertCount != 1 && Error))
          return failure("invalid shared reset assert");
        --L.DeassertCount;
        --Counts.DeassertCount;
      }
    }
    return llvm::Error::success();
  }

  llvm::Error decode(const j::Object &O, Transaction &T) {
    auto Function = text(O, "op", 64);
    if (!Function)
      return Function.takeError();
    T.Function = std::move(*Function);
    auto Error = number(O.get("errno"), "errno", 0);
    if (!Error)
      return Error.takeError();
    if (*Error > 4095)
      return failure("invalid reset errno");
    llvm::StringRef Op = T.Function;
    if (Op == "__devm_reset_control_get" || Op == "__reset_control_get")
      return get(O, T, *Error);
    if (!Op.consume_front("reset_control_"))
      return failure("unknown reset operation");
    if (auto E = keys(O, {"op", "reset", "errno", "status"}))
      return E;
    auto Reset = number(O.get("reset"), "reset");
    if (!Reset)
      return Reset.takeError();
    T.Handle = *Reset;
    auto It = Live.find(*Reset);
    if (*Reset && It == Live.end())
      return failure("reset operation requires a live handle");
    if (!*Reset && *Error)
      return failure("null reset cannot report an error");
    Line *L = *Reset ? &It->second : nullptr;
    if (Op == "status" && !*Error) {
      auto S = number(O.get("status"), "status");
      if (!S)
        return S.takeError();
      if (*S > INT32_MAX || (!L && *S))
        return failure("invalid reset status");
      T.Result = *S;
      return llvm::Error::success();
    }
    if (O.get("status"))
      return failure("unexpected reset status");
    if (Op == "put" || Op == "release") {
      if (O.get("errno"))
        return failure("void reset operation cannot return errno");
      if (!L)
        return llvm::Error::success();
      if (Op == "put") {
        if (!L->CanPut || L->DeassertCount || L->TriggeredCount)
          return failure("reset put requires an idle unmanaged acquisition");
        --Counts.Live;
        Counts.Acquired -= L->Owned;
        Live.erase(It);
      } else {
        if (L->IsShared)
          return failure("release requires an exclusive reset");
        Counts.Acquired -= L->Owned;
        L->Owned = false;
      }
      return llvm::Error::success();
    }
    T.Result = uint64_t(0) - *Error;
    if (Op == "status")
      return llvm::Error::success();
    if (Op == "acquire") {
      if (L && (L->IsShared || (*Error && (L->Owned || *Error != 16))))
        return failure("invalid exclusive reset acquisition");
      if (L && !L->Owned && !*Error) {
        L->Owned = true;
        ++Counts.Acquired;
      }
    } else if (Op == "assert" || Op == "deassert" || Op == "reset" ||
               Op == "rearm") {
      if (L && L->IsShared)
        return shared(Op, *L, *Error);
      if (L && !L->Owned) {
        if (*Error != 1)
          return failure("released reset requires EPERM");
      } else if (Op == "rearm" && *Error)
        return failure("exclusive reset rearm cannot report an error");
    } else
      return failure("unknown reset operation");
    return llvm::Error::success();
  }
};
} // namespace

llvm::Expected<KernelResets> decodeResets(const j::Value &Input, bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("reset_controls requires an object");
  if (auto E = keys(*O, {"get_abi", "initial", "transactions"}))
    return std::move(E);
  History State{(I386 ? UINT32_MAX : UINT64_MAX) - 4095, {}, {}, {}};
  if (O->get("get_abi")) {
    auto ABI = O->getString("get_abi");
    if (!ABI || (*ABI != "booleans" && *ABI != "flags"))
      return failure("reset get_abi requires booleans or flags");
    State.FlagsABI = *ABI == "flags";
  }
  if (const auto *V = O->get("initial")) {
    const auto *Items = V->getAsArray();
    if (!Items || Items->size() > MaxRecords)
      return failure("reset_controls.initial accepts up to 4096 handles");
    for (const auto &Item : *Items) {
      const auto *H = Item.getAsObject();
      if (!H)
        return failure("initial reset requires an object");
      if (auto E = State.borrow(*H))
        return std::move(E);
    }
  }
  const auto *Items = O->getArray("transactions");
  if (!Items || Items->empty() || Items->size() > MaxRecords)
    return failure("reset_controls requires 1 to 4096 transactions");
  KernelResets Result;
  Result.FlagsABI = State.FlagsABI.value_or(false);
  Result.Current = State.Counts;
  Result.Transactions.reserve(Items->size());
  for (const auto &Item : *Items) {
    const auto *Op = Item.getAsObject();
    if (!Op)
      return failure("reset transaction requires an object");
    auto &T = Result.Transactions.emplace_back();
    if (auto E = State.decode(*Op, T))
      return std::move(E);
    T.After = State.Counts;
  }
  return Result;
}

llvm::Error KernelServices::resetCall(ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name,
                                      llvm::ArrayRef<uint64_t> Args) {
  if (Resets.Next >= Resets.Transactions.size())
    return failure("reset observations exhausted");
  const auto &T = Resets.Transactions[Resets.Next];
  if (Name != T.Function || Args[0] != T.Handle)
    return failure("unexpected reset operation or handle: " + Name);
  if (T.Get) {
    if (uint32_t(Args[2]) != T.Index ||
        bool(Args[1]) != T.Connection.has_value())
      return failure("reset index or connection mismatch");
    if (T.Connection) {
      auto Label = string(CPU, Args[1], MaxConnection + 1);
      if (!Label)
        return Label.takeError();
      if (*Label != *T.Connection)
        return failure("reset connection mismatch");
    }

    // i386 passes only device, id and index in registers. Linux 6.13
    // replaced three trailing bools with one enum reset_control_flags.
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    for (unsigned I = 0; I < (Resets.FlagsABI ? 1u : 3u); ++I) {
      auto A = ABI.readArgument(CPU, (*SP)[0], 3 + I);
      if (!A)
        return A.takeError();
      if (Resets.FlagsABI ? uint32_t(*A) != T.Flags
                          : uint8_t(*A) != ((T.Flags >> I) & 1))
        return failure("reset flags mismatch");
    }
  }
  if (T.Result)
    if (auto E = CPU.writeRegister(ABI.info().Result,
                                   {*T.Result & ABI.info().wordMax(), 0}))
      return E;
  Resets.Current = T.After;
  ++Resets.Next;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
