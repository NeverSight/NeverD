//===- LinuxKernelUSB.cpp - USB serial registration ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the module's driver array at usb_serial_register_drivers, or the
/// individual allocations and embedded drivers when running the USB serial
/// core itself. No device matches, sysfs files or callbacks are synthesized.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
} // namespace

bool KernelDrivers::usbHelper(llvm::StringRef Name) {
  return Name == "usb_serial_register_drivers" ||
         Name == "__usb_serial_register_drivers" ||
         Name == "usb_serial_deregister_drivers" || Name == "driver_register" ||
         Name == "driver_attach" || Name == "driver_remove_file" ||
         Name == "driver_unregister" || Name == "usb_register_driver" ||
         Name == "usb_deregister";
}

llvm::Error KernelDrivers::decodeUSB(const j::Object &O) {
  Record R;
  auto Error = number(O.get("errno"), "errno");
  if (!Error)
    return Error.takeError();
  if (*Error > 4095)
    return failure("invalid USB errno");
  R.Error = static_cast<unsigned>(*Error);
  const bool Group = O.get("usb_serial"), Heap = O.get("usb_heap");
  auto Object = text(O,
                     Group  ? "usb_serial"
                     : Heap ? "usb_heap"
                            : "usb_serial_driver",
                     MaxNameBytes);
  if (!Object)
    return Object.takeError();
  R.Symbol = std::move(*Object);
  if (Group) {
    if (auto E =
            keys(O, {"usb_serial", "drivers", "driver_name", "ids", "errno"}))
      return E;
    auto Name = text(O, "driver_name", MaxNameBytes);
    if (!Name)
      return Name.takeError();
    auto IDs = text(O, "ids", MaxNameBytes);
    if (!IDs)
      return IDs.takeError();
    const auto *Drivers = O.getArray("drivers");
    if (!Drivers || Drivers->empty() || Drivers->size() > MaxRegistrations)
      return failure("expected a bounded nonempty USB serial driver list");
    USBGroup G;
    G.Name = std::move(*Name);
    G.IDs = std::move(*IDs);
    for (const auto &V : *Drivers) {
      auto S = V.getAsString();
      if (!S || S->empty() || S->size() > MaxNameBytes || S->contains('\0'))
        return failure("invalid USB serial driver symbol");
      G.Drivers.push_back({S->str()});
    }
    R.Resource = std::move(G);
  } else {
    constexpr auto Max = limits::emulation::kLinuxKernelMaxHeap;
    if (auto E = positive(O, "driver_offset", R.DriverOffset, Max))
      return E;
    if (Heap) {
      if (auto E = keys(O, {"usb_heap", "module_name", "size", "driver_offset",
                            "attach_empty", "errno"}))
        return E;
      auto Module = text(O, "module_name", MaxNameBytes);
      if (!Module)
        return Module.takeError();
      if (auto E = positive(O, "size", R.Size, Max))
        return E;
      if (O.getBoolean("attach_empty") != true)
        return failure("expected a USB driver with an embedded device_driver "
                       "and attach_empty");
      R.ModuleName = std::move(*Module);
      R.Resource = USBHeap{};
    } else {
      if (auto E = keys(O, {"usb_serial_driver", "driver_offset",
                            "usb_driver_offset", "bus_type", "remove_file",
                            "errno"}))
        return E;
      auto Bus = text(O, "bus_type", MaxNameBytes);
      if (!Bus)
        return Bus.takeError();
      USBChild C;
      C.Bus = std::move(*Bus);
      if (auto E = positive(O, "usb_driver_offset", C.ParentOffset, Max))
        return E;
      if (O.get("remove_file")) {
        auto Attribute = text(O, "remove_file", MaxNameBytes);
        if (!Attribute)
          return Attribute.takeError();
        C.Attribute = std::move(*Attribute);
      }
      R.Resource = std::move(C);
    }
  }
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::Record::reportUSB(j::Object &O) const {
  auto Hex = [](uint64_t Value) { return "0x" + llvm::utohexstr(Value); };
  O["errno"] = Error;
  if (Address)
    O["address"] = Hex(Address);
  if (const auto *G = std::get_if<USBGroup>(&Resource)) {
    O["usb_serial"] = Symbol;
    O["driver_name"] = G->Name;
    O["ids"] = G->IDs;
    O["ids_address"] = Hex(G->Table);
    j::Array Symbols, Addresses;
    for (const auto &D : G->Drivers) {
      Symbols.push_back(D.Symbol);
      Addresses.push_back(Hex(D.Address));
    }
    O["drivers"] = std::move(Symbols);
    O["driver_addresses"] = std::move(Addresses);
  } else if (const auto *H = std::get_if<USBHeap>(&Resource)) {
    O["usb_heap"] = Symbol;
    O["size"] = Size;
    O["attach_empty"] = true;
    O["attached"] = H->Attached;
  } else {
    const auto &C = std::get<USBChild>(Resource);
    O["usb_serial_driver"] = Symbol;
    O["bus_type"] = C.Bus;
    O["bus_address"] = Hex(C.BusAddress);
    O["usb_driver_offset"] = Hex(C.ParentOffset);
    if (C.Parent)
      O["usb_driver"] = Hex(C.Parent);
    if (C.AttributeAddress) {
      O["remove_file"] = C.Attribute;
      O["attribute_address"] = Hex(C.AttributeAddress);
      O["removed"] = C.Removed;
    }
  }
}

llvm::Expected<bool> KernelDrivers::handleUSB(KernelServices &Services,
                                              ExecutionBackend &CPU,
                                              const IntegerABI &ABI,
                                              llvm::StringRef Name,
                                              llvm::ArrayRef<uint64_t> Args) {
  using Source = KernelHeap::Allocator;
  auto Previous = llvm::MutableArrayRef(Records).take_front(Next);
  const unsigned W = ABI.info().WordSize;
  auto ReadPointer = [&](uint64_t Address) {
    return readKernelPointer(CPU, Address, Services.Transferred, "USB driver");
  };
  auto Match = [&](uint64_t Address, llvm::StringRef Expected) -> llvm::Error {
    auto Value = Services.string(CPU, Address, Expected.size() + 1);
    if (!Value)
      return Value.takeError();
    if (*Value != Expected)
      return failure("USB serial driver or module name mismatch");
    return llvm::Error::success();
  };
  auto Return = [&](unsigned Error) {
    return CPU.writeRegister(ABI.info().Result,
                             {(uint64_t(0) - Error) & ABI.info().wordMax(), 0});
  };

  auto CheckArray = [&](const USBGroup &G, uint64_t Slot) -> llvm::Error {
    for (const auto &D : G.Drivers) {
      auto Pointer = ReadPointer(Slot);
      if (!Pointer)
        return Pointer.takeError();
      if (*Pointer != D.Address)
        return failure("USB serial driver array order mismatch");
      Slot += W;
    }
    auto End = ReadPointer(Slot);
    if (!End)
      return End.takeError();
    if (*End)
      return failure("USB serial driver array is not NULL-terminated");
    return llvm::Error::success();
  };

  // Release imports can be shared with static USB and SPI drivers. Match
  // the active instance first and leave other objects to the common path.
  if (Name == "usb_serial_deregister_drivers" || Name == "driver_unregister" ||
      Name == "driver_remove_file" || Name == "usb_deregister" ||
      Name == "driver_attach") {
    for (auto &R : Previous) {
      if (!R.active())
        continue;
      if (auto *G = std::get_if<USBGroup>(&R.Resource);
          G && Name == "usb_serial_deregister_drivers" &&
          R.Address == Args[0]) {
        if (auto E = CheckArray(*G, R.Address))
          return std::move(E);
        R.Released = ++Releases;
        return true;
      }
      if (auto *C = std::get_if<USBChild>(&R.Resource);
          C && R.Address + R.DriverOffset == Args[0]) {
        if (Name == "driver_remove_file") {
          if (C->Removed || !C->AttributeAddress ||
              C->AttributeAddress != Args[1])
            return failure("unexpected USB serial driver attribute removal");
          C->Removed = true;
          return true;
        }
        if (Name == "driver_unregister") {
          auto I = Services.Heap.Live.find(C->Parent);
          if (I == Services.Heap.Live.end() || I->second.Source != Source::USB)
            return failure("USB serial driver lost its parent allocation");
          R.Released = ++Releases;
          // Some kernels detach the USB parent after removing new_id,
          // before they unregister the serial children. The allocation is
          // still in use until both the parent and its last child are gone.
          if (llvm::none_of(Previous, [&](const auto &P) {
                if (!P.active())
                  return false;
                if (const auto *Child = std::get_if<USBChild>(&P.Resource))
                  return Child->Parent == C->Parent;
                return std::holds_alternative<USBHeap>(P.Resource) &&
                       P.Address == C->Parent;
              }))
            I->second.Source = Source::Guest;
          return true;
        }
      }
      auto *Host = std::get_if<USBHeap>(&R.Resource);
      if (!Host)
        continue;
      const bool Attach = Name == "driver_attach";
      if (!(Attach || Name == "usb_deregister") ||
          R.Address + (Attach ? R.DriverOffset : 0) != Args[0])
        continue;
      auto I = Services.Heap.Live.find(R.Address);
      if (I == Services.Heap.Live.end() || I->second.Source != Source::USB)
        return failure("registered USB driver lost its allocation");
      const bool HasChild = llvm::any_of(Previous, [&](const auto &P) {
        auto *C = std::get_if<USBChild>(&P.Resource);
        return C && C->Parent == R.Address && P.active();
      });
      if (Attach) {
        if (Host->Attached || !HasChild)
          return failure("USB attach requires a registered serial driver");
        if (auto E = Return(0))
          return std::move(E);
        Host->Attached = true;
        return true;
      }
      if (HasChild) {
        for (const auto &P : Previous)
          if (const auto *C = std::get_if<USBChild>(&P.Resource);
              C && P.active() && C->Parent == R.Address && !C->Removed)
            return failure("USB driver still has registered serial drivers");
      } else
        I->second.Source = Source::Guest;
      R.Released = ++Releases;
      return true;
    }
    if (Name == "driver_unregister" || Name == "usb_deregister" ||
        Name == "driver_remove_file")
      return false;
    return failure("no matching active USB serial driver for " + Name);
  }

  if (Next == Records.size() || !Records[Next].usbResource())
    return false;
  auto &R = Records[Next];
  if (auto *G = std::get_if<USBGroup>(&R.Resource)) {
    const bool PassOwner = Name == "__usb_serial_register_drivers";
    if (!PassOwner && Name != "usb_serial_register_drivers")
      return failure("expected a USB serial driver array");
    uint64_t IDs = Args[2];
    if (PassOwner) {
      auto SP = CPU.readRegister(ABI.info().StackPointer);
      if (!SP)
        return SP.takeError();
      auto Arg = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!Arg)
        return Arg.takeError();
      IDs = *Arg;
    }
    if (Args[0] != R.Address || (PassOwner && Args[1] != Owner) ||
        IDs != G->Table)
      return failure("USB serial array, owner or ID table mismatch");
    if (auto E = Match(Args[PassOwner ? 2 : 1], G->Name))
      return std::move(E);
    if (auto E = CheckArray(*G, R.Address))
      return std::move(E);
    for (const auto &P : Previous)
      if (P.active() && P.overlaps(R.Address, R.Size))
        return failure("USB serial driver array already active or overlapping");
    for (const auto &D : G->Drivers) {
      auto Access = CPU.canAccess(D.Address, D.Size, Read | Write);
      if (!Access)
        return Access.takeError();
      if (!*Access)
        return failure("USB serial driver requires writable guest data");
      for (const auto &P : Previous) {
        if (!P.active())
          continue;
        if (P.overlaps(D.Address, D.Size))
          return failure(std::holds_alternative<USBGroup>(P.Resource)
                             ? "USB serial driver already active"
                             : "overlapping active USB serial driver");
      }
    }
  } else if (std::holds_alternative<USBHeap>(R.Resource)) {
    auto I = Services.Heap.Live.find(Args[0]);
    if (Name != "usb_register_driver" || Args[1] != Owner ||
        I == Services.Heap.Live.end() || I->second.Device ||
        I->second.Source != Source::Guest || I->second.Requested != R.Size)
      return failure(
          "USB registration requires the declared guest allocation and owner");
    auto Label = ReadPointer(Args[0]);
    if (!Label)
      return Label.takeError();
    if (auto E = Match(*Label, R.Symbol))
      return std::move(E);
    if (auto E = Match(Args[2], R.ModuleName))
      return std::move(E);
    if (auto E = Return(R.Error))
      return std::move(E);
    R.Address = Args[0];
    if (!R.Error)
      I->second.Source = Source::USB;
    ++Next;
    return true;
  } else {
    auto &C = std::get<USBChild>(R.Resource);
    if (Name != "driver_register" || Args[0] != R.Address + R.DriverOffset)
      return registrationError(Name,
                               "USB serial embedded device_driver mismatch");
    // The supported device_driver layouts start with name, bus and owner.
    auto Bus = ReadPointer(Args[0] + W);
    if (!Bus)
      return Bus.takeError();
    auto Module = ReadPointer(Args[0] + 2 * W);
    if (!Module)
      return Module.takeError();
    auto Parent = ReadPointer(R.Address + C.ParentOffset);
    if (!Parent)
      return Parent.takeError();
    bool HasBus = false, HasHost = false;
    for (const auto &P : Previous) {
      if (!P.active())
        continue;
      if (P.Kind == "bus_type" && C.BusAddress == P.Address)
        HasBus = true;
      if (const auto *H = std::get_if<USBHeap>(&P.Resource);
          H && !H->Attached && P.Address == *Parent)
        HasHost = true;
      if (P.overlaps(R.Address, R.Size))
        return failure("overlapping active USB serial driver");
    }
    if (!HasBus || !HasHost || *Bus != C.BusAddress || *Module != Owner)
      return registrationError(
          Name, "USB serial bus, parent or module owner mismatch");
    auto Access = CPU.canAccess(R.Address, R.Size, Read | Write);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return failure("USB serial driver requires writable guest data");
    C.Parent = *Parent;
  }
  if (auto E = Return(R.Error))
    return std::move(E);
  ++Next;
  return true;
}
} // namespace neverd::emulation::linux_supervisor
