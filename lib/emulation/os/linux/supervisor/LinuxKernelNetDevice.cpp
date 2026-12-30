//===- LinuxKernelNetDevice.cpp - Isolated guest network device -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A single, idle LP64 net_device. The caller's own setup function runs
/// on the guest CPU. Only the modeled fields may change. No packets, host
/// interfaces, device-open callbacks or deferred work are submitted.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using namespace llvm::support::endian;

constexpr auto Allocator = KernelHeap::Allocator::NetDevice;
constexpr uint32_t GFPZero = 0x100;
constexpr unsigned NameSize = 16, AddressSize = 6;
constexpr uint64_t XmitRelease = (1ULL << 5) | (1ULL << 17);
constexpr uint64_t SharedTX = 1ULL << 11, NoQueue = 1ULL << 19;
constexpr uint32_t QueueLength = 1000;

llvm::Error require(KernelServices &S, ExecutionBackend &CPU, uint64_t Address,
                    llvm::ArrayRef<uint8_t> Bytes, llvm::StringRef Role) {
  auto Same = S.matchesInput(CPU, Address, Bytes, Role);
  if (!Same)
    return Same.takeError();
  if (!*Same)
    return failure("unexpected " + Role + " contents");
  return llvm::Error::success();
}

llvm::Error release(KernelServices &S, ExecutionBackend &CPU,
                    uint64_t Address) {
  return S.Heap.release(CPU, Address, 0, S.Transferred, {}, Allocator);
}

llvm::Expected<uint64_t> argument(ExecutionBackend &CPU, const IntegerABI &ABI,
                                  unsigned Index) {
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  return ABI.readArgument(CPU, (*SP)[0], Index);
}

void writeName(uint8_t *Dest, llvm::StringRef Name) {
  std::fill_n(Dest, NameSize, 0);
  std::copy(Name.begin(), Name.end(), Dest);
}
} // namespace

llvm::Error KernelDrivers::NetDevice::Layout::decode(const j::Object &O) {
  auto Bytes = number(O.get("size"), "net_device size");
  if (!Bytes)
    return Bytes.takeError();
  auto OpsBytes = number(O.get("ops_size"), "net_device_ops size");
  if (!OpsBytes)
    return OpsBytes.takeError();
  if (*Bytes < 512 || *Bytes > 8192 || *Bytes % 8 || *OpsBytes < 88 ||
      *OpsBytes > 4096 || *OpsBytes % 8)
    return failure("unsupported net_device or net_device_ops size");
  Size = *Bytes;
  OpsSize = *OpsBytes;
  // A size alone cannot identify an ABI. In particular, the leading
  // device name moved in 6.x and the flags may occupy an anonymous union.
  struct Field {
    llvm::StringRef Key;
    unsigned Width, Alignment;
    unsigned &Offset;
  };
  Field Fields[] = {
      {"name", 16, 1, Name},
      {"flags", 4, 4, Flags},
      {"priv_flags", 8, 8, Private},
      {"netdev_ops", 8, 8, Ops},
      {"ifindex", 4, 4, Index},
      {"hard_header_len", 2, 2, Hard},
      {"mtu", 4, 4, MTU},
      {"min_mtu", 4, 4, MinMTU},
      {"max_mtu", 4, 4, MaxMTU},
      {"type", 2, 2, Type},
      {"min_header_len", 1, 1, MinHeader},
      {"name_assign_type", 1, 1, Assignment},
      {"header_ops", 8, 8, Header},
      {"addr_len", 1, 1, Length},
      {"dev_addr", 8, 8, Address},
      {"broadcast", 32, 1, Broadcast},
      {"num_tx_queues", 4, 4, TX},
      {"real_num_tx_queues", 4, 4, RealTX},
      {"num_rx_queues", 4, 4, RX},
      {"real_num_rx_queues", 4, 4, RealRX},
      {"tx_queue_len", 4, 4, QueueLength},
      {"reg_state", 1, 1, State},
      {"needs_free_netdev", 1, 1, AutoFree},
      {"priv_destructor", 8, 8, Destructor},
      {"nd_net", 8, 8, Namespace},
      {"dev_addr_shadow", 32, 4, Shadow},
  };
  if (O.size() != 2 + std::size(Fields))
    return failure("expected all net_device layout fields");
  std::vector<bool> Used(Size);
  for (auto &F : Fields) {
    auto V = number(O.get(F.Key), F.Key);
    if (!V)
      return V.takeError();
    if (*V > Size - F.Width || *V % F.Alignment)
      return failure("invalid net_device offset: " + F.Key);
    F.Offset = *V;
    for (unsigned I = 0; I < F.Width; ++I) {
      if (Used[F.Offset + I])
        return failure("overlapping net_device field: " + F.Key);
      Used[F.Offset + I] = true;
    }
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::decodeNetDevice(const j::Object &O) {
  if (auto E = keys(O, {"net_device", "setup", "ops", "start_xmit",
                        "header_ops", "unit", "ifindex", "errno", "layout"}))
    return E;
  for (const auto &R : Records)
    if (std::holds_alternative<NetDevice>(R.Resource))
      return failure("expected a single net_device");
  NetDevice D;
  const auto *Layout = O.getObject("layout");
  if (!Layout)
    return failure("net_device requires a layout");
  if (auto E = D.L.decode(*Layout))
    return E;
  auto Name = text(O, "net_device", NameSize - 1);
  if (!Name)
    return Name.takeError();
  auto Setup = text(O, "setup", MaxNameBytes);
  if (!Setup)
    return Setup.takeError();
  auto Ops = text(O, "ops", MaxNameBytes);
  if (!Ops)
    return Ops.takeError();
  auto TX = text(O, "start_xmit", MaxNameBytes);
  if (!TX)
    return TX.takeError();
  auto Header = number(O.get("header_ops"), "header_ops");
  if (!Header)
    return Header.takeError();
  auto Unit = number(O.get("unit"), "net_device unit");
  if (!Unit)
    return Unit.takeError();
  auto Error = number(O.get("errno"), "net_device errno");
  if (!Error)
    return Error.takeError();
  if (*Error > 4095 || bool(*Error) == bool(O.get("ifindex")))
    return failure(
        "net_device requires ifindex only for successful registration");
  if (!*Error) {
    auto Index = number(O.get("ifindex"), "net_device ifindex");
    if (!Index)
      return Index.takeError();
    if (!*Index || *Index > INT32_MAX)
      return failure("invalid net_device ifindex");
    D.Index = *Index;
  }
  llvm::StringRef Prefix(*Name);
  if (!Prefix.consume_back("%d") || Prefix.empty() || *Unit >= 32768 ||
      !llvm::all_of(Prefix, [](char C) {
        return llvm::isAlnum(C) || C == '_' || C == '-' || C == '.';
      }))
    return failure(
        "net_device requires a name prefix followed by %d and a valid unit");
  D.ResolvedName = Prefix.str() + std::to_string(*Unit);
  if (D.ResolvedName.size() >= NameSize)
    return failure("assigned net_device name is too long");
  if (!*Header || *Header % 8 || *Header >= uint64_t(-4095) ||
      (*Header >= CacheHandleBase && *Header - CacheHandleBase < PageSize))
    return failure("invalid Ethernet header_ops handle");
  if (auto E = checkHandle(*Header, "Ethernet header_ops"))
    return E;
  D.Setup = std::move(*Setup);
  D.Operations = std::move(*Ops);
  D.Transmit = std::move(*TX);
  D.Unit = *Unit;
  D.Error = *Error;
  D.HeaderOps = *Header;
  Record R;
  R.Kind = "net_device";
  R.Symbol = std::move(*Name);
  R.Resource = std::move(D);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::NetDevice::report(j::Object &O) const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  static constexpr const char *Phases[] = {
      "declared",   "setup",    "allocated", "named",
      "registered", "rejected", "freed"};
  O["phase"] = Phases[State];
  O["setup"] = Setup;
  O["setup_address"] = Hex(Function);
  O["ops"] = Operations;
  O["ops_address"] = Hex(Ops);
  O["start_xmit"] = Transmit;
  O["start_xmit_address"] = Hex(TransmitAddress);
  O["header_ops"] = Hex(HeaderOps);
  O["unit"] = Unit;
  O["errno"] = Error;
  O["rtnl_locked"] = Locked;
  if (AddressBytes)
    O["dev_addr"] = Hex(AddressBytes);
  if (HasAddress)
    O["address_hex"] =
        llvm::toHex(llvm::ArrayRef(Hardware).take_front(AddressSize));
  if (State >= Allocated) {
    O["name"] =
        std::string(reinterpret_cast<const char *>(Image.data() + L.Name));
    O["ifindex"] = read32le(Image.data() + L.Index);
    O["type"] = read16le(Image.data() + L.Type);
    O["mtu"] = read32le(Image.data() + L.MTU);
    O["priv_flags"] = Hex(read64le(Image.data() + L.Private));
  }
}

llvm::Error KernelDrivers::NetDevice::checkOps(KernelServices &S,
                                               ExecutionBackend &CPU) const {
  // Only the transmit and standard Ethernet address methods are present.
  // No ndo_init, ndo_uninit, feature or other lifecycle callback may be
  // skipped.
  std::vector<uint8_t> Bytes(L.OpsSize);
  write64le(Bytes.data() + 32, TransmitAddress);
  write64le(Bytes.data() + 72, SetMAC);
  write64le(Bytes.data() + 80, Validate);
  return require(S, CPU, Ops, Bytes, "net_device_ops");
}

llvm::Error KernelDrivers::NetDevice::checkDevice(KernelServices &S,
                                                  ExecutionBackend &CPU,
                                                  uint64_t Device) const {
  if (auto E = checkOps(S, CPU))
    return E;
  if (auto E = require(S, CPU, AddressBytes, Hardware, "net_device address"))
    return E;
  return require(S, CPU, Device, Image, "net_device");
}

llvm::Expected<bool>
KernelDrivers::setupNetDevice(KernelServices &S, ExecutionBackend &CPU,
                              const IntegerABI &ABI, llvm::StringRef Name,
                              llvm::ArrayRef<uint64_t> Args) {
  if (Name != "ether_setup" && Name != "dev_addr_mod")
    return false;
  auto &R = Records[PendingCall->Index];
  auto &D = std::get<NetDevice>(R.Resource);
  const auto &L = D.L;
  if (Args[0] != R.Address || D.State != NetDevice::SettingUp)
    return failure("unexpected net_device setup target");
  if (Name == "ether_setup") {
    if (D.Ethernet)
      return failure("duplicate ether_setup");
    // This driver shape installs its operations and automatic release
    // before delegating the Ethernet defaults to the kernel.
    auto *H = D.Image.data();
    write64le(H + L.Ops, D.Ops);
    H[L.AutoFree] = 1;
    if (auto E = D.checkDevice(S, CPU, R.Address))
      return std::move(E);
    write64le(H + L.Header, D.HeaderOps);
    write16le(H + L.Type, 1);
    write16le(H + L.Hard, 14);
    H[L.MinHeader] = 14;
    write32le(H + L.MTU, 1500);
    write32le(H + L.MinMTU, 68);
    write32le(H + L.MaxMTU, 1500);
    H[L.Length] = AddressSize;
    write32le(H + L.QueueLength, QueueLength);
    write32le(H + L.Flags, 0x1002); // IFF_BROADCAST | IFF_MULTICAST
    write64le(H + L.Private, XmitRelease | SharedTX);
    std::fill_n(H + L.Broadcast, AddressSize, 0xff);
    if (auto E = S.store(CPU, R.Address, D.Image))
      return std::move(E);
    D.Ethernet = true;
    return true;
  }

  auto Length = argument(CPU, ABI, 3);
  if (!Length)
    return Length.takeError();
  if (!D.Ethernet || D.HasAddress || uint32_t(Args[1]) ||
      *Length != AddressSize || !Args[2] ||
      Args[2] > UINT64_MAX - (AddressSize - 1))
    return failure(
        "dev_addr_mod requires one six-byte address after ether_setup");
  // A monitor driver may change the link type and disable queueing
  // before it supplies the address. Other fields must still match.
  auto Type = readKernelWord<uint16_t>(CPU, R.Address + L.Type, S.Transferred,
                                       "net_device type");
  if (!Type)
    return Type.takeError();
  auto Flags = readKernelWord(CPU, R.Address + L.Private, S.Transferred,
                              "net_device priv_flags");
  if (!Flags)
    return Flags.takeError();
  if ((*Type != 1 && *Type != 803) ||
      (*Flags & ~NoQueue) != (XmitRelease | SharedTX))
    return failure("unsupported net_device link type or flags");
  write16le(D.Image.data() + L.Type, *Type);
  write64le(D.Image.data() + L.Private, *Flags);
  if (auto E = D.checkDevice(S, CPU, R.Address))
    return std::move(E);
  auto Low =
      readKernelWord<uint32_t>(CPU, Args[2], S.Transferred, "Ethernet address");
  if (!Low)
    return Low.takeError();
  auto High = readKernelWord<uint16_t>(CPU, Args[2] + 4, S.Transferred,
                                       "Ethernet address");
  if (!High)
    return High.takeError();
  if ((*Low & 1) || (!*Low && !*High))
    return failure("expected a unicast Ethernet address");
  const uint64_t Shadow = R.Address + L.Shadow;
  // Both 32-byte buffers were checked above, including the zero padding.
  if (auto E = S.storeWords(CPU, {{D.AddressBytes, *Low},
                                  {D.AddressBytes + 4, *High},
                                  {Shadow, *Low},
                                  {Shadow + 4, *High}}))
    return std::move(E);
  write32le(D.Hardware.data(), *Low);
  write16le(D.Hardware.data() + 4, *High);
  std::copy(D.Hardware.begin(), D.Hardware.end(), D.Image.data() + L.Shadow);
  D.HasAddress = true;
  return true;
}

llvm::Error KernelDrivers::finishNetDevice(KernelServices &S,
                                           ExecutionBackend &CPU,
                                           const IntegerABI &ABI,
                                           const DriverCall &Call) {
  auto &R = Records[Call.Index];
  auto &D = std::get<NetDevice>(R.Resource);
  const auto &L = D.L;
  if (!D.Ethernet || !D.HasAddress)
    return failure("incomplete net_device setup");
  if (auto E = D.checkDevice(S, CPU, R.Address))
    return E;
  // alloc_netdev_mqs publishes queue counts and the name after setup.
  auto *H = D.Image.data();
  writeName(H + L.Name, R.Symbol);
  for (unsigned Offset : {L.TX, L.RealTX, L.RX, L.RealRX})
    write32le(H + Offset, 1);
  if (auto E = S.store(CPU, R.Address, D.Image))
    return E;
  if (auto E = CPU.writeRegister(ABI.info().Result, {R.Address, 0}))
    return E;
  D.State = NetDevice::Allocated;
  ++Next;
  return llvm::Error::success();
}

llvm::Expected<bool>
KernelDrivers::netDeviceCall(KernelServices &S, ExecutionBackend &CPU,
                             const IntegerABI &ABI, llvm::StringRef Name,
                             llvm::ArrayRef<uint64_t> Args) {
  if (PendingCall)
    return failure("nested net_device operation");
  if (Name == "alloc_netdev_mqs") {
    if (Next >= Records.size())
      return registrationError(Name,
                               "driver registration observations exhausted");
    auto &R = Records[Next];
    auto *D = std::get_if<NetDevice>(&R.Resource);
    if (!D || D->State != NetDevice::Declared)
      return registrationError(Name, "expected net_device");
    auto Setup = argument(CPU, ABI, 3);
    if (!Setup)
      return Setup.takeError();
    auto TX = argument(CPU, ABI, 4);
    if (!TX)
      return TX.takeError();
    auto RX = argument(CPU, ABI, 5);
    if (!RX)
      return RX.takeError();
    auto Pattern = S.string(CPU, Args[1], NameSize);
    if (!Pattern)
      return Pattern.takeError();
    if (uint32_t(Args[0]) || *Pattern != R.Symbol || uint8_t(Args[2]) ||
        *Setup != D->Function || uint32_t(*TX) != 1 || uint32_t(*RX) != 1)
      return registrationError(Name, "net_device allocation or setup mismatch");
    if (auto E = checkUnmapped(CPU, D->HeaderOps, "Ethernet header_ops"))
      return std::move(E);
    if (auto E = D->checkOps(S, CPU))
      return std::move(E);
    auto Device =
        S.Heap.allocate(CPU, R.Size, GFPZero, S.Transferred, {}, Allocator);
    if (!Device)
      return Device.takeError();
    if (!*Device)
      return failure("insufficient guest heap for net_device");
    auto Addr = S.Heap.allocate(CPU, D->Hardware.size(), GFPZero, S.Transferred,
                                {}, Allocator);
    if (!Addr)
      return llvm::joinErrors(Addr.takeError(), release(S, CPU, *Device));
    if (!*Addr)
      return llvm::joinErrors(
          failure("insufficient guest heap for net_device address"),
          release(S, CPU, *Device));
    D->Image.resize(R.Size);
    write64le(D->Image.data() + D->L.Address, *Addr);
    write64le(D->Image.data() + D->L.Namespace, D->Net);
    write64le(D->Image.data() + D->L.Private, XmitRelease);
    if (auto E = S.store(CPU, *Device, D->Image)) {
      E = llvm::joinErrors(std::move(E), release(S, CPU, *Addr));
      return llvm::joinErrors(std::move(E), release(S, CPU, *Device));
    }
    R.Address = *Device;
    D->AddressBytes = *Addr;
    D->State = NetDevice::SettingUp;
    PendingCall =
        DriverCall{DriverCall::NetSetup, D->Function, R.Address, Next};
    return true;
  }

  auto Return = [&](uint64_t V) -> llvm::Expected<bool> {
    if (auto E = CPU.writeRegister(ABI.info().Result, {V, 0}))
      return std::move(E);
    return true;
  };
  for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
    auto *D = std::get_if<NetDevice>(&R.Resource);
    if (!D || D->State == NetDevice::Freed)
      continue;
    if (Name == "rtnl_lock" || Name == "rtnl_unlock") {
      bool Lock = Name == "rtnl_lock";
      if (D->Locked == Lock)
        return failure("unbalanced net_device RTNL lock");
      D->Locked = Lock;
      return true;
    }
    if (Args[0] != R.Address)
      continue;
    if (auto E = D->checkDevice(S, CPU, R.Address))
      return std::move(E);
    if (Name == "dev_alloc_name") {
      if (!D->Locked || D->State != NetDevice::Allocated)
        return failure("dev_alloc_name requires an unnamed device under RTNL");
      auto Pattern = S.string(CPU, Args[1], NameSize);
      if (!Pattern)
        return Pattern.takeError();
      if (*Pattern != R.Symbol)
        return failure("net_device name pattern mismatch");
      writeName(D->Image.data() + D->L.Name, D->ResolvedName);
      if (auto E = S.store(CPU, R.Address, D->Image))
        return std::move(E);
      D->State = NetDevice::Named;
      return Return(D->Unit);
    }
    if (Name == "register_netdevice" || Name == "register_netdev") {
      if (D->Locked != (Name == "register_netdevice") ||
          (D->State != NetDevice::Named && D->State != NetDevice::Allocated))
        return failure("unexpected net_device registration or RTNL state");
      // The unlocked wrapper acquires RTNL for the duration of the call.
      // A registration errno represents an early failure after naming.
      writeName(D->Image.data() + D->L.Name, D->ResolvedName);
      if (!D->Error) {
        write32le(D->Image.data() + D->L.Index, D->Index);
        D->Image[D->L.State] = 1; // NETREG_REGISTERED
      }
      if (auto E = S.store(CPU, R.Address, D->Image))
        return std::move(E);
      R.Error = D->Error;
      D->State = R.Error ? NetDevice::Rejected : NetDevice::Registered;
      return Return(uint64_t(0) - R.Error);
    }
    // The module sets needs_free_netdev. After successful registration
    // unregister_netdev owns both frees. Before registration or on error
    // the caller explicitly invokes free_netdev.
    if (D->Locked ||
        (Name == "unregister_netdev") != (D->State == NetDevice::Registered))
      return failure("invalid net_device release or RTNL state");
    if (auto E = release(S, CPU, D->AddressBytes))
      return std::move(E);
    if (auto E = release(S, CPU, R.Address))
      return std::move(E);
    D->State = NetDevice::Freed;
    R.Released = ++Releases;
    return true;
  }
  return failure("no matching live net_device for " + Name);
}
} // namespace neverd::emulation::linux_supervisor
