//===- LinuxKernelCarrier.cpp - Guest network carrier state ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Update the carrier bit before registration, when Linux does not yet
/// enqueue a linkwatch event or start the watchdog.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelReader.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
llvm::Expected<KernelCarrier>
KernelCarrier::decode(const llvm::json::Value &Input, bool I386) {
  using namespace execution_json;
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("netif_carrier requires an object");
  if (auto E = keys(*O, {"layout", "devices"}))
    return std::move(E);
  const auto *Layout = O->getObject("layout");
  if (!Layout)
    return failure("netif_carrier requires a layout");
  if (auto E = keys(*Layout, {"state", "reg_state"}))
    return std::move(E);
  auto State = number(Layout->get("state"), "state");
  if (!State)
    return State.takeError();
  auto Registration = number(Layout->get("reg_state"), "reg_state");
  if (!Registration)
    return Registration.takeError();
  const unsigned Width = I386 ? 4 : 8;
  if (*State > 65536 - Width || *State % Width || *Registration >= 65536 ||
      (*State <= *Registration && *Registration < *State + Width))
    return failure("invalid netif_carrier layout");
  const auto *Devices = O->getArray("devices");
  if (!Devices || Devices->empty() || Devices->size() > 4096)
    return failure("netif_carrier requires 1 to 4096 devices");
  KernelCarrier Result;
  Result.State = uint32_t(*State);
  Result.Registration = uint32_t(*Registration);
  const uint64_t Limit = (I386 ? UINT32_MAX : UINT64_MAX) - 4095 -
                         std::max(*Registration, *State + Width - 1);
  for (const auto &Value : *Devices) {
    auto Address = number(&Value, "device");
    if (!Address)
      return Address.takeError();
    if (!*Address || *Address > Limit || *Address % Width ||
        !Result.Devices.insert(*Address).second)
      return failure("invalid or duplicate netif_carrier pointer");
  }
  return Result;
}

llvm::Expected<uint64_t> KernelServices::carrierCall(ExecutionBackend &CPU,
                                                     llvm::StringRef Name,
                                                     uint64_t Device) {
  auto &C = Carrier;
  if (!C.Devices.contains(Device))
    return failure("undeclared netif_carrier device");
  auto Registration = readKernelWord<uint8_t>(
      CPU, Device + C.Registration, Transferred, "net_device.reg_state");
  if (!Registration)
    return Registration.takeError();
  if (*Registration)
    return failure("netif_carrier requires NETREG_UNINITIALIZED");
  if (Name == "netif_carrier_event") {
    ++C.Events;
    return 0;
  }

  const auto Address = Device + C.State;
  auto State = readKernelPointer(CPU, Address, Transferred, "net_device.state");
  if (!State)
    return State.takeError();
  // __LINK_STATE_NOCARRIER is bit two of an unsigned long.
  constexpr uint64_t NoCarrier = 1u << 2;
  const bool Off = Name == "netif_carrier_off";
  if (bool(*State & NoCarrier) == Off) {
    ++C.Unchanged;
    return 0;
  }
  uint8_t Bytes[8];
  llvm::support::endian::write64le(Bytes, *State ^ NoCarrier);
  const unsigned Width = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  if (auto E = store(CPU, Address, llvm::ArrayRef(Bytes, Width)))
    return std::move(E);
  if (Off)
    ++C.Down;
  else
    ++C.Up;
  return 0;
}
} // namespace neverd::emulation::linux_supervisor
