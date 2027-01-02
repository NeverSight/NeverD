//===- LinuxKernelDeviceRefs.cpp - Guest device references --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Update the guest refcount shared by get_device(), put_device() and
/// inlined reads. Final release can run arbitrary object callbacks.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelReader.h"

namespace neverd::emulation::linux_supervisor {
llvm::Expected<KernelDeviceRefs>
KernelDeviceRefs::decode(const llvm::json::Value &Input, bool I386) {
  using namespace execution_json;
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("device_refs requires an object");
  if (auto E = keys(*O, {"refcount", "devices"}))
    return std::move(E);
  auto Offset = number(O->get("refcount"), "refcount");
  if (!Offset)
    return Offset.takeError();
  if (*Offset > 65532 || *Offset % 4)
    return failure("invalid device_refs refcount offset");
  const auto *Rows = O->getArray("devices");
  if (!Rows || Rows->empty() || Rows->size() > 4096)
    return failure("device_refs requires 1 to 4096 devices");
  KernelDeviceRefs Result;
  Result.Offset = uint32_t(*Offset);
  const uint64_t Limit = (I386 ? UINT32_MAX : UINT64_MAX) - 4095 - *Offset - 3;
  for (const auto &Value : *Rows) {
    auto Device = number(&Value, "device");
    if (!Device)
      return Device.takeError();
    if (!*Device || *Device > Limit || *Device % (I386 ? 4 : 8) ||
        !Result.Devices.insert(*Device).second)
      return failure("invalid or duplicate device_refs pointer");
  }
  return Result;
}

llvm::Expected<uint64_t> KernelServices::deviceRefCall(ExecutionBackend &CPU,
                                                       bool Get,
                                                       uint64_t Device) {
  auto &R = DeviceRefs;
  if (!Device) {
    ++R.NullCalls;
    return 0;
  }
  if (!R.Devices.contains(Device))
    return failure("undeclared device reference");
  const auto Field = Device + R.Offset;
  auto Count =
      readKernelWord<uint32_t>(CPU, Field, Transferred, "device refcount");
  if (!Count)
    return Count.takeError();
  if (!*Count || *Count > INT32_MAX || (Get && *Count == INT32_MAX))
    return failure("device reference requires a live unsaturated count");
  if (!Get && *Count == 1)
    return failure("final device release requires a guest callback");
  uint8_t Bytes[4];
  llvm::support::endian::write32le(Bytes, Get ? *Count + 1 : *Count - 1);
  if (auto E = store(CPU, Field, Bytes))
    return std::move(E);
  if (Get) {
    ++R.Gets;
    return Device;
  }
  ++R.Puts;
  return 0;
}
} // namespace neverd::emulation::linux_supervisor
