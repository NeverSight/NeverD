//===- LinuxKernelGPIO.cpp - Guest GPIO consumer observations -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Ordered logical GPIO operations on opaque guest descriptors. This model
/// never requests host GPIO lines or infers electrical levels from flags.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringSwitch.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using Kind = GPIOTransaction::Kind;
constexpr size_t MaxConnection = 256;
// The recorded devices own only managed descriptors. An unmanaged descriptor
// has a zero owner here, even though its acquisition also takes a device.
using Owners = std::map<uint64_t, uint64_t>;

llvm::Error decode(const j::Object &O, GPIOTransaction &T, Owners &Live,
                   uint64_t MaxHandle) {
  auto Function = text(O, "op", 64);
  if (!Function)
    return Function.takeError();
  T.Function = std::move(*Function);
  llvm::StringRef Op = T.Function;
  if (Op == "gpiochip_get_data") {
    if (auto E = keys(O, {"op", "chip", "data"}))
      return E;
    if (auto E = positive(O, "chip", T.Chip, MaxHandle))
      return E;
    auto Data = number(O.get("data"), "data");
    if (!Data)
      return Data.takeError();
    if (*Data > MaxHandle)
      return failure("invalid GPIO chip data");
    T.Data = *Data;
    T.Operation = Kind::ChipData;
    return llvm::Error::success();
  }
  const bool Managed = Op.consume_front("devm_");
  if (Managed && !Op.starts_with("gpiod_get") && Op != "gpiod_put")
    return failure("unsupported managed GPIO operation");
  auto Read = [&](llvm::StringRef Key, uint32_t &Dest,
                  uint32_t Max) -> llvm::Error {
    auto Value = number(O.get(Key), Key);
    if (!Value)
      return Value.takeError();
    if (*Value > Max)
      return failure("invalid GPIO " + Key);
    Dest = uint32_t(*Value);
    return llvm::Error::success();
  };
  if (O.get("errno")) {
    if (auto E = Read("errno", T.Error, 4095))
      return E;
    T.ReturnsStatus = true;
  }
  if (Op == "gpiod_get" || Op == "gpiod_get_optional" ||
      Op == "gpiod_get_index" || Op == "gpiod_get_index_optional") {
    if (auto E = keys(O, {"op", "device", "connection", "index", "flags",
                          "descriptor", "errno"}))
      return E;
    if (auto E = positive(O, "device", T.Device, MaxHandle))
      return E;
    if (O.get("connection")) {
      auto Label = text(O, "connection", MaxConnection);
      if (!Label)
        return Label.takeError();
      T.Connection = std::move(*Label);
    }
    if (Op.contains("_index")) {
      if (auto E = Read("index", T.Index, UINT32_MAX))
        return E;
    } else if (O.get("index"))
      return failure("unexpected GPIO index");
    if (auto E = Read("flags", T.Flags, 15))
      return E;
    // GPIOD_ASIS, IN, OUT_LOW/HIGH, OUT_LOW/HIGH_OPEN_DRAIN.
    if (T.Flags != 0 && T.Flags != 1 && T.Flags != 3 && T.Flags != 7 &&
        T.Flags != 11 && T.Flags != 15)
      return failure("unsupported GPIO acquisition flags");
    if (T.Error) {
      if (O.get("descriptor"))
        return failure("failed GPIO acquisition cannot return a descriptor");
      return llvm::Error::success();
    }
    if (auto E = positive(O, "descriptor", T.Descriptor, MaxHandle))
      return E;
    if (!Live.emplace(T.Descriptor, Managed ? T.Device : 0).second)
      return failure("duplicate live GPIO descriptor");
    return llvm::Error::success();
  }

  auto Descriptor = number(O.get("descriptor"), "descriptor");
  if (!Descriptor)
    return Descriptor.takeError();
  T.Descriptor = *Descriptor;
  // Drivers can unconditionally put a missing optional GPIO on unwind.
  if (!T.Descriptor && !Managed && Op == "gpiod_put") {
    T.Operation = Kind::Put;
    return keys(O, {"op", "descriptor"});
  }
  auto It = Live.find(T.Descriptor);
  if (It == Live.end())
    return failure("GPIO operation requires a live descriptor");
  if (Op == "gpiod_put") {
    if (auto E = keys(O, {"op", "device", "descriptor"}))
      return E;
    if (Managed) {
      if (auto E = positive(O, "device", T.Device, MaxHandle))
        return E;
    } else if (O.get("device"))
      return failure("unmanaged gpiod_put cannot name a device");
    if (T.Device != It->second)
      return failure("GPIO descriptor owner mismatch");
    Live.erase(It);
    T.Operation = Kind::Put;
    return llvm::Error::success();
  }

  if (Managed)
    return failure("unsupported managed GPIO operation");
  auto Action = llvm::StringSwitch<std::optional<Kind>>(Op)
                    .Case("gpiod_get_value", Kind::Read)
                    .Case("gpiod_get_value_cansleep", Kind::Read)
                    .Case("gpiod_set_value", Kind::Write)
                    .Case("gpiod_set_value_cansleep", Kind::Write)
                    .Case("gpiod_direction_input", Kind::Input)
                    .Case("gpiod_direction_output", Kind::Output)
                    .Case("gpiod_to_irq", Kind::IRQ)
                    .Default(std::nullopt);
  if (!Action)
    return failure("unsupported GPIO operation");
  T.Operation = *Action;
  if (auto E = keys(O, {"op", "descriptor", "errno", "value"}))
    return E;
  if ((T.Operation == Kind::Input || T.Operation == Kind::Output) &&
      !T.ReturnsStatus)
    return failure("GPIO direction requires errno");
  if (T.Operation == Kind::Input ||
      (T.Error && (T.Operation == Kind::Read || T.Operation == Kind::IRQ))) {
    if (O.get("value"))
      return failure("unexpected GPIO value");
  } else {
    const bool IRQ = T.Operation == Kind::IRQ;
    if (auto E = Read("value", T.Value, IRQ ? INT32_MAX : 1))
      return E;
    if (IRQ && !T.Value)
      return failure("gpiod_to_irq requires a nonzero IRQ");
  }
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::vector<GPIOTransaction>> decodeGPIO(const j::Value &Input,
                                                        bool I386) {
  auto *Items = Input.getAsArray();
  if (!Items || Items->empty() || Items->size() > 4096)
    return failure("gpio requires 1 to 4096 transactions");
  Owners Live;
  std::vector<GPIOTransaction> Result;
  Result.reserve(Items->size());
  for (const auto &Item : *Items) {
    auto *O = Item.getAsObject();
    if (!O)
      return failure("GPIO transaction requires an object");
    if (auto E = decode(*O, Result.emplace_back(), Live,
                        (I386 ? UINT32_MAX : UINT64_MAX) - 4095))
      return std::move(E);
  }
  return Result;
}

llvm::Error KernelServices::gpioCall(ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name,
                                     llvm::ArrayRef<uint64_t> Args) {
  if (NextGPIO >= GPIO.size())
    return failure("GPIO observations exhausted");
  const auto &T = GPIO[NextGPIO];
  if (Name != T.Function)
    return failure("unexpected GPIO operation: " + Name);
  uint64_t Result = uint64_t(0) - T.Error;
  bool Returns = true;
  if (T.Operation == Kind::ChipData) {
    if (Args[0] != T.Chip)
      return failure("GPIO chip mismatch");
    Result = T.Data;
  } else if (T.Operation == Kind::Get) {
    if (Args[0] != T.Device || (!Args[1]) != T.Connection.empty())
      return failure("GPIO device or connection mismatch");
    if (Args[1]) {
      auto Label = string(CPU, Args[1], MaxConnection + 1);
      if (!Label)
        return Label.takeError();
      if (*Label != T.Connection)
        return failure("GPIO connection mismatch");
    }
    uint64_t Flags = Args[2];
    if (Name.contains("_index")) {
      if (uint32_t(Args[2]) != T.Index)
        return failure("GPIO index mismatch");
      auto SP = CPU.readRegister(ABI.info().StackPointer);
      if (!SP)
        return SP.takeError();
      auto Fourth = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!Fourth)
        return Fourth.takeError();
      Flags = *Fourth;
    }
    if (uint32_t(Flags) != T.Flags)
      return failure("GPIO flags mismatch");
    if (!T.Error)
      Result = T.Descriptor;
    else if (T.Error == 2 && Name.ends_with("_optional"))
      Result = 0; // -ENOENT means the consumer has no assigned GPIO.
  } else {
    const bool ManagedPut = T.Operation == Kind::Put && T.Device;
    if ((ManagedPut && Args[0] != T.Device) ||
        Args[ManagedPut ? 1 : 0] != T.Descriptor)
      return failure("GPIO device or descriptor mismatch");
    if ((T.Operation == Kind::Write || T.Operation == Kind::Output) &&
        uint32_t(Args[1]) != T.Value)
      return failure("GPIO output value mismatch");
    if ((T.Operation == Kind::Read || T.Operation == Kind::IRQ) && !T.Error)
      Result = T.Value;
    // The set-value ABI changed from void to int. Only a declared status
    // authorizes writing the result register for that operation.
    Returns = T.Operation != Kind::Put &&
              (T.Operation != Kind::Write || T.ReturnsStatus);
  }
  if (Returns)
    if (auto E = CPU.writeRegister(ABI.info().Result,
                                   {Result & ABI.info().wordMax(), 0}))
      return E;
  if (T.Operation == Kind::Get && !T.Error)
    ++LiveGPIO;
  if (T.Operation == Kind::Put && T.Descriptor)
    --LiveGPIO;
  ++NextGPIO;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
