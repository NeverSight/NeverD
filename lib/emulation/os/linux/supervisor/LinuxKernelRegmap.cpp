//===- LinuxKernelRegmap.cpp - Observed Linux driver register access ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match a synchronous regmap import against one complete observation.
/// Commit the cursor only after all arguments and guest transfers succeed.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace limits::emulation;
namespace j = llvm::json;

constexpr size_t MaxTransactions = 4096;
constexpr size_t MaxTransfer = 64 * 1024;

llvm::Error word(const j::Object &O, llvm::StringRef Key, uint32_t &Dest) {
  auto V = number(O.get(Key), Key);
  if (!V)
    return V.takeError();
  if (*V > UINT32_MAX)
    return failure("regmap " + Key + " requires an unsigned 32-bit value");
  Dest = *V;
  return llvm::Error::success();
}

llvm::Error decode(const j::Object &O, RegmapTransaction &T, bool I386) {
  const auto Op = O.getString("op");
  if (!Op || (*Op != "read" && *Op != "write" && *Op != "update_bits_base" &&
              *Op != "bulk_read" && *Op != "bulk_write" && *Op != "raw_read" &&
              *Op != "raw_write"))
    return failure("unsupported regmap operation");
  T.Function = ("regmap_" + *Op).str();
  auto Map = number(O.get("map"), "map");
  if (!Map)
    return Map.takeError();
  if (!*Map || *Map > (I386 ? UINT32_MAX : UINT64_MAX) - 4095)
    return failure("regmap requires a non-null, non-error map handle");
  T.Map = *Map;
  if (auto E = word(O, "reg", T.Register))
    return E;
  if (Op->starts_with("bulk_") || Op->starts_with("raw_")) {
    if (auto E = keys(O, {"map", "op", "reg", "width", "bytes_hex"}))
      return E;
    if (Op->starts_with("bulk_")) {
      if (auto E = word(O, "width", T.Width))
        return E;
      if (T.Width != 1 && T.Width != 2 && T.Width != 4)
        return failure("regmap bulk width must be 1, 2 or 4 bytes");
    } else if (O.get("width"))
      return failure("regmap raw transfers count bytes");
    const auto H = O.getString("bytes_hex");
    if (!H || H->empty() || H->size() > MaxTransfer * 2 ||
        H->size() % (T.Width * 2) || !llvm::all_of(*H, llvm::isHexDigit))
      return failure("invalid or oversized regmap bytes_hex");
    const auto Bytes = llvm::fromHex(*H);
    T.Bytes.assign(Bytes.begin(), Bytes.end());
    return llvm::Error::success();
  }

  if (O.get("errno")) {
    if (auto E = word(O, "errno", T.Error))
      return E;
    if (!T.Error || T.Error > 4095)
      return failure("regmap errno must be in [1, 4095]");
  }
  if (*Op == "read" && T.Error)
    return keys(O, {"map", "op", "reg", "errno"});
  if (auto E = word(O, "value", T.Value))
    return E;
  if (*Op != "update_bits_base")
    return keys(O, {"map", "op", "reg", "value", "errno"});
  if (auto E = keys(O, {"map", "op", "reg", "value", "errno", "mask", "changed",
                        "force"}))
    return E;
  if (auto E = word(O, "mask", T.Mask))
    return E;
  if (auto E = boolean(O, "force", T.Force))
    return E;
  if (T.Error)
    return O.get("changed") ? failure("failed regmap updates clear changed")
                            : llvm::Error::success();
  if (!O.get("changed"))
    return failure("regmap update requires an observed changed flag");
  if (auto E = boolean(O, "changed", T.Changed))
    return E;
  if (T.Force && !T.Changed)
    return failure("a successful forced regmap update must report a write");
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::vector<RegmapTransaction>>
decodeRegmap(const llvm::json::Value &Input, bool I386) {
  const auto *Records = Input.getAsArray();
  if (!Records || Records->empty() || Records->size() > MaxTransactions)
    return failure("regmap needs 1 to 4096 ordered transactions");
  std::vector<RegmapTransaction> Result;
  Result.reserve(Records->size());
  uint64_t Remaining = limits::emulation::kLinuxKernelMaxServiceBytes;
  for (const auto &Record : *Records) {
    const auto *Fields = Record.getAsObject();
    if (!Fields)
      return failure("expected a regmap transaction object");
    auto &T = Result.emplace_back();
    if (auto E = decode(*Fields, T, I386))
      return std::move(E);
    if (T.Bytes.size() > Remaining)
      return failure("regmap transfer budget exceeded");
    Remaining -= T.Bytes.size();
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::regmapCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                           llvm::StringRef Name, uint64_t Map,
                           uint32_t Register, uint64_t Value) {
  if (NextRegisterAccess == Regmap.size())
    return failure("regmap observations exhausted at " + Name);
  const auto &T = Regmap[NextRegisterAccess];
  auto Mismatch = [&](llvm::StringRef Field) {
    return failure(Name + " differs from regmap transaction " +
                   llvm::Twine(NextRegisterAccess) + " at " + Field);
  };
  if (Name != T.Function)
    return Mismatch("op");
  if (Map != T.Map)
    return Mismatch("map");
  if (Register != T.Register)
    return Mismatch("reg");
  if (Name == "regmap_read") {
    if (!T.Error) {
      uint8_t Bytes[4];
      llvm::support::endian::write32le(Bytes, T.Value);
      if (auto E = store(CPU, Value, Bytes))
        return std::move(E);
    }
  } else if (Name == "regmap_write") {
    if (uint32_t(Value) != T.Value)
      return Mismatch("value");
  } else {
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Arg = [&](unsigned Index) {
      return ABI.readArgument(CPU, (*SP)[0], Index);
    };
    auto Fourth = Arg(3);
    if (!Fourth)
      return Fourth.takeError();
    if (Name == "regmap_update_bits_base") {
      if (uint32_t(Value) != T.Mask || uint32_t(*Fourth) != T.Value)
        return Mismatch("mask or value");
      auto Changed = Arg(4);
      if (!Changed)
        return Changed.takeError();
      auto Async = Arg(5);
      if (!Async)
        return Async.takeError();
      auto Force = Arg(6);
      if (!Force)
        return Force.takeError();
      if (uint8_t(*Async))
        return failure("asynchronous regmap updates are unmodeled");
      if (uint8_t(*Force) != T.Force)
        return Mismatch("force");
      if (*Changed) {
        const uint8_t Byte = T.Changed;
        if (auto E = store(CPU, *Changed, {&Byte, 1}))
          return std::move(E);
      }
    } else {
      if (*Fourth != T.Bytes.size() / T.Width)
        return Mismatch("transfer count");
      if (Name.ends_with("_read")) {
        if (auto E = store(CPU, Value, T.Bytes))
          return std::move(E);
      } else {
        auto Matched = matchesInput(CPU, Value, T.Bytes, "regmap");
        if (!Matched)
          return Matched.takeError();
        if (!*Matched)
          return Mismatch("bytes_hex");
      }
    }
  }
  ++NextRegisterAccess;
  return uint32_t(0) - T.Error;
}
} // namespace neverd::emulation::linux_supervisor
