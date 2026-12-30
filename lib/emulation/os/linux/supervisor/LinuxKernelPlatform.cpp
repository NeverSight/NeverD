//===- LinuxKernelPlatform.cpp - Platform device lifetime ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Track the guest's platform device reference and the order of its helper
/// calls. The opaque handles have no bus, driver binding or host resources.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <array>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

// Keep the name and its pointer on the same read-only page. The pointer is
// the last word so reading subsequent platform_device fields hits a guard.
constexpr uint64_t NameBase = 0x36000000;
static_assert(OpaqueBase +
                  limits::emulation::kLinuxKernelMaxImports * PageSize <=
              NameBase);

// platform_device_register_full takes a platform_device_info. Support
// only the fields filled by platform_device_register_simple() and
// platform_device_register_resndata() without a parent or payload.
// The LP64 and i386 layouts have the same word indices up to dma_mask.
// Trailing Android KABI reserve fields have no meaning to this helper.
llvm::Expected<uint64_t> platformName(KernelServices &S, ExecutionBackend &CPU,
                                      uint64_t Base, int32_t ID, uint64_t Array,
                                      uint32_t Count) {
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned W = I386 ? 4 : 8;
  if (!Base || Base % W ||
      Base > (I386 ? UINT32_MAX : UINT64_MAX) - (10 * W + 7))
    return failure("invalid platform_device_info");
  auto Word = [&](unsigned Offset) {
    return readKernelPointer(CPU, Base + Offset, S.Transferred,
                             "platform_device_info");
  };
  for (unsigned Offset : {0u, W, 7 * W, 8 * W, 9 * W + 8}) {
    auto Value = Word(Offset);
    if (!Value)
      return Value.takeError();
    if (*Value)
      return failure("unsupported platform parent, data or properties");
  }
  auto Reused = readKernelWord<uint8_t>(CPU, Base + 2 * W, S.Transferred,
                                        "platform of_node_reused");
  if (!Reused)
    return Reused.takeError();
  auto Mask =
      readKernelWord(CPU, Base + 9 * W, S.Transferred, "platform dma_mask");
  if (!Mask)
    return Mask.takeError();
  if (*Reused || *Mask)
    return failure("unsupported platform node or DMA mask");
  auto ActualID =
      readKernelWord<uint32_t>(CPU, Base + 4 * W, S.Transferred, "platform id");
  if (!ActualID)
    return ActualID.takeError();
  auto Resources = Word(5 * W);
  if (!Resources)
    return Resources.takeError();
  auto N = readKernelWord<uint32_t>(CPU, Base + 6 * W, S.Transferred,
                                    "platform num_res");
  if (!N)
    return N.takeError();
  if (*ActualID != uint32_t(ID) || *Resources != Array || *N != Count)
    return failure("platform_device_info id or resource array mismatch");
  return Word(3 * W);
}
} // namespace

bool KernelDrivers::platformHelper(llvm::StringRef Name) {
  return Name == "__platform_register_drivers" ||
         Name == "platform_unregister_drivers" ||
         Name == "platform_device_register" || Name == "platform_add_devices" ||
         Name == "platform_device_register_full" ||
         Name == "platform_device_alloc" ||
         Name == "platform_device_add_resources" ||
         Name == "platform_device_add_data" || Name == "platform_device_add" ||
         Name == "platform_device_del" || Name == "platform_device_put" ||
         Name == "platform_device_unregister";
}

llvm::Error KernelDrivers::decodePlatformGroup(const j::Object &O) {
  PlatformGroup G;
  G.Drivers = O.get("platform_drivers") != nullptr;
  const char *Key = G.Drivers ? "platform_drivers" : "platform_devices";
  if (auto E = keys(O, {Key, "array", "errno"}))
    return E;
  auto *Names = O.getArray(Key);
  if (!Names || Names->empty() || Names->size() > MaxRegistrations)
    return failure("expected a nonempty bounded platform object list");
  for (const auto &V : *Names) {
    auto S = V.getAsString();
    if (!S || S->empty() || S->size() > MaxNameBytes || S->contains('\0'))
      return failure("invalid platform object name");
    G.Members.push_back({S->str()});
  }
  Record R;
  if (G.Drivers || Names->size() > 1 || O.get("array")) {
    auto Symbol = text(O, "array", MaxNameBytes);
    if (!Symbol)
      return Symbol.takeError();
    R.Symbol = std::move(*Symbol);
  }
  auto Error = number(O.get("errno"), "errno");
  if (!Error)
    return Error.takeError();
  if (*Error > 4095)
    return failure("invalid platform group errno");
  R.Error = static_cast<unsigned>(*Error);
  R.Resource = std::move(G);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

llvm::Error KernelDrivers::checkPlatformGroup(KernelServices &Services,
                                              ExecutionBackend &CPU,
                                              const Record &R,
                                              llvm::ArrayRef<uint64_t> Args,
                                              bool Unregister) const {
  const auto &G = std::get<PlatformGroup>(R.Resource);
  if (R.Address &&
      (Args[0] != R.Address || uint32_t(Args[1]) != G.Members.size()))
    return failure("platform pointer array or count mismatch");
  if (G.Drivers && !Unregister && Args[2] != Owner)
    return failure("platform driver array owner mismatch");
  const unsigned W = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  for (auto [I, M] : llvm::enumerate(G.Members)) {
    uint64_t Actual = Args[0];
    if (R.Address) {
      auto Word = readKernelPointer(CPU, R.Address + I * W,
                                    Services.Transferred, "platform object");
      if (!Word)
        return Word.takeError();
      Actual = *Word;
    }
    if (Actual != M.Address)
      return failure("platform object mismatch for " + M.Symbol);
    auto Accessible = CPU.canAccess(M.Address, M.Size, Read | Write);
    if (!Accessible)
      return Accessible.takeError();
    if (!*Accessible)
      return failure("platform object must be writable");
  }
  if (!Unregister)
    for (const auto &Other : llvm::ArrayRef(Records).take_front(Next)) {
      if (!Other.active())
        continue;
      if (R.Address && Other.overlaps(R.Address, R.Size))
        return failure("overlapping active platform table");
      for (const auto &M : G.Members)
        if (Other.overlaps(M.Address, M.Size))
          return failure("overlapping active platform object");
    }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::PlatformDevice::checkPorts(KernelServices &Services,
                                                      ExecutionBackend &CPU,
                                                      uint64_t Address) const {
  const unsigned Word = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
  const unsigned ResourceWord = ResourceSize == 32 ? 4 : 8;
  const uint64_t Extent = uint64_t(Ports.size()) * ResourceSize;
  if (!Address || Address % Word ||
      Address > (Word == 4 ? UINT32_MAX : UINT64_MAX) - (Extent - 1))
    return failure("invalid platform I/O resource array address");

  // A module may build the array on its own stack. Check the complete
  // initialized entries and resolve each name while the array is still live.
  // Only detached IORESOURCE_IO leaves with a zero descriptor are modeled.
  for (const auto &Port : Ports) {
    std::vector<uint8_t> Bytes(ResourceSize);
    uint8_t *Name = Bytes.data() + 2 * ResourceWord;
    llvm::support::endian::write32le(Bytes.data(), Port.Start);
    llvm::support::endian::write32le(Bytes.data() + ResourceWord,
                                     Port.Start + Port.Length - 1);
    llvm::support::endian::write32le(Name + Word, 0x100);
    if (Port.Name) {
      auto Pointer = readKernelPointer(CPU, Address + 2 * ResourceWord,
                                       Services.Transferred, "resource.name");
      if (!Pointer)
        return Pointer.takeError();
      auto Actual = Services.string(CPU, *Pointer, MaxNameBytes + 1);
      if (!Actual)
        return Actual.takeError();
      if (*Port.Name != *Actual)
        return failure("platform I/O resource name mismatch");
      if (Word == 4)
        llvm::support::endian::write32le(Name, uint32_t(*Pointer));
      else
        llvm::support::endian::write64le(Name, *Pointer);
    }
    auto Match =
        Services.matchesInput(CPU, Address, Bytes, "platform I/O resource");
    if (!Match)
      return Match.takeError();
    if (!*Match)
      return failure("platform I/O resource contents mismatch");
    Address += ResourceSize;
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::bindPlatformViews(
    const std::optional<KernelDriverPolicy> &Policy, unsigned WordSize) {
  for (auto &R : Records) {
    auto *P = std::get_if<PlatformDevice>(&R.Resource);
    if (!P || !P->ViewPage)
      continue;
    if (P->AddedPrefix.size() % WordSize)
      return failure("platform added_prefix_hex requires whole guest words");
    const auto Bytes =
        P->AddedPrefix.empty() ? WordSize : P->AddedPrefix.size();
    P->Handle = P->ViewPage + PageSize - Bytes;
    auto Aliases = [&](uint64_t V) {
      return V >= P->ViewPage && V - P->ViewPage < 2 * PageSize;
    };
    if (Policy && llvm::any_of(Policy->IdleQueues, Aliases))
      return failure("idle workqueue overlaps platform name page");
    for (const auto &Other : Records) {
      if (&R == &Other)
        continue;
      if (Aliases(Other.handle().value_or(0)) ||
          (Other.Serial &&
           (Aliases(Other.Serial->State) || Aliases(Other.Serial->TTY))))
        return failure("driver handle overlaps platform name page");
      if (const auto *D = std::get_if<Directory>(&Other.Resource);
          D && Aliases(D->Parent))
        return failure("directory parent overlaps platform name page");
      if (const auto *C = std::get_if<DeviceClass>(&Other.Resource))
        if (Aliases(C->Release) || Aliases(C->Private) ||
            Aliases(C->DeviceKObj))
          return failure("class handle overlaps platform name page");
    }
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::PlatformDevice::mapView(ExecutionBackend &CPU,
                                                   llvm::StringRef Name) const {
  // The rest of this private page is zero padding, never module or host data.
  std::array<uint8_t, PageSize> Bytes{};
  auto *First = Bytes.data() + (Handle - ViewPage);
  if (!AddedPrefix.empty())
    llvm::copy(AddedPrefix, First);
  else {
    llvm::copy(Name, Bytes.begin());
    if (CPU.architecture() == GuestArchitecture::X86)
      llvm::support::endian::write32le(First, uint32_t(ViewPage));
    else
      llvm::support::endian::write64le(First, ViewPage);
  }
  const InitializedMapping Mapping{ViewPage, Read, Bytes};
  auto Transaction = CPU.addressSpace()->prepareMappings(Mapping);
  if (!Transaction)
    return Transaction.takeError();
  return (*Transaction)->commit();
}

llvm::Error KernelDrivers::decodePlatform(const j::Object &O) {
  const bool Full = O.get("platform_device_full") != nullptr;
  const char *Key = Full ? "platform_device_full" : "platform_device";
  if (Full) {
    if (auto E = keys(O, {Key, "id", "device", "resources", "resource_count",
                          "resource_size", "errno"}))
      return E;
  } else if (auto E =
                 keys(O, {Key, "id", "device", "resources", "resource_count",
                          "resource_size", "resource_errno", "add_errno",
                          "io_resources", "data_hex", "data_errno",
                          "name_pointer", "added_prefix_hex"}))
    return E;
  auto Name = text(O, Key, MaxNameBytes);
  if (!Name)
    return Name.takeError();
  auto ID = O.getInteger("id");
  // PLATFORM_DEVID_AUTO and PLATFORM_DEVID_NONE are -2 and -1.
  if (!ID || *ID < -2 || *ID > INT32_MAX)
    return failure("invalid platform device id");
  std::optional<uint64_t> Page;
  const auto *Prefix = O.get("added_prefix_hex");
  if (O.get("name_pointer") || Prefix) {
    if (O.get("name_pointer") &&
        (O.getBoolean("name_pointer") != true || Prefix || O.get("device")))
      return failure("name_pointer requires true and replaces device and "
                     "added_prefix_hex");
    if (Prefix && O.get("device"))
      return failure("added_prefix_hex replaces device");
    static_assert(NameBase + 2 * MaxRegistrations * PageSize <=
                  KernelFirmware::Base);
    static_assert(MaxNameBytes + 1 + 8 <= PageSize);
    Page = NameBase + 2 * Records.size() * PageSize;
  }
  auto Handle = number(O.get("device"), "device", Page);
  if (!Handle)
    return Handle.takeError();
  if (auto E = checkHandle(*Handle, "platform device"))
    return E;
  Record R;
  if (Full) {
    auto Error = number(O.get("errno"), "errno");
    if (!Error)
      return Error.takeError();
    if (*Error > 4095 || bool(*Handle) == bool(*Error))
      return failure(
          "platform_device_register_full requires either a handle or an errno");
    R.Error = static_cast<unsigned>(*Error);
  }
  auto Add = number(O.get("add_errno"), "add_errno", 0);
  if (!Add)
    return Add.takeError();
  if (*Add > 4095 || (!*Handle && *Add))
    return failure("invalid platform device add_errno");
  PlatformDevice P;
  P.Full = Full;
  P.Handle = *Handle;
  P.ViewPage = Page.value_or(0);
  P.ID = static_cast<int32_t>(*ID);
  P.AddError = static_cast<uint32_t>(*Add);
  if (auto *V = O.get("data_hex")) {
    auto Bytes = V->getAsString();
    if (!*Handle || !Bytes || Bytes->empty() || Bytes->size() % 2 ||
        Bytes->size() > 8192 || !llvm::all_of(*Bytes, llvm::isHexDigit))
      return failure("platform data_hex requires a device and 1 to 4096 bytes");
    auto Error = number(O.get("data_errno"), "data_errno", 0);
    if (!Error)
      return Error.takeError();
    if (*Error && (*Error != 12 || *Add))
      return failure("invalid platform device data_errno");
    P.DataError = uint32_t(*Error);
    auto Data = llvm::fromHex(*Bytes);
    P.Data.assign(Data.begin(), Data.end());
  } else if (O.get("data_errno"))
    return failure("platform data_errno requires data_hex");
  if (auto *V = O.get("io_resources")) {
    const auto *Rows = V->getAsArray();
    if (!*Handle || !Rows || Rows->empty() || Rows->size() > 64 ||
        !O.get("resource_size") || O.get("resources") ||
        O.get("resource_count"))
      return failure("platform io_resources requires a device, resource_size "
                     "and 1 to 64 port ranges without a symbol");
    for (const auto &Row : *Rows) {
      const auto *Range = Row.getAsObject();
      if (!Range)
        return failure("expected a platform I/O resource");
      if (auto E = keys(*Range, {"start", "length", "name"}))
        return E;
      auto Start = number(Range->get("start"), "start");
      if (!Start)
        return Start.takeError();
      auto Length = number(Range->get("length"), "length");
      if (!Length)
        return Length.takeError();
      if (!*Length || *Start >= 65536 || *Length > 65536 - *Start)
        return failure("invalid platform I/O resource range");
      PlatformDevice::PortRange Port{uint32_t(*Start), uint32_t(*Length),
                                     std::nullopt};
      if (Range->get("name")) {
        auto Label = text(*Range, "name", MaxNameBytes);
        if (!Label)
          return Label.takeError();
        Port.Name = std::move(*Label);
      }
      P.Ports.push_back(std::move(Port));
    }
    P.Count = P.Ports.size();
  } else if (O.get("resources")) {
    auto Resources = text(O, "resources", MaxNameBytes);
    if (!Resources)
      return Resources.takeError();
    auto Count = number(O.get("resource_count"), "resource_count");
    if (!Count)
      return Count.takeError();
    if ((!*Handle && !Full) || !*Count || *Count > UINT32_MAX)
      return failure(
          "platform resources require a device and a positive count");
    P.Resources = std::move(*Resources);
    P.Count = static_cast<uint32_t>(*Count);
  }
  if (P.Count) {
    if (O.get("resource_size")) {
      auto Size = number(O.get("resource_size"), "resource_size");
      if (!Size)
        return Size.takeError();
      if (!*Size || *Size > UINT32_MAX)
        return failure("invalid platform resource size");
      P.ResourceSize = static_cast<uint32_t>(*Size);
    }
    auto Error = number(O.get("resource_errno"), "resource_errno", 0);
    if (!Error)
      return Error.takeError();
    // A failed copy in platform_device_add_resources returns -ENOMEM.
    if (*Error && (*Error != 12 || *Add))
      return failure("invalid platform device resource_errno");
    P.ResourceError = static_cast<uint32_t>(*Error);
  } else if (O.get("resource_count") || O.get("resource_size") ||
             O.get("resource_errno"))
    return failure("missing platform resource array");
  if (Prefix) {
    auto Hex = Prefix->getAsString();
    if (!Hex || Hex->empty() || Hex->size() % 2 || Hex->size() > 2 * PageSize ||
        !llvm::all_of(*Hex, llvm::isHexDigit) || P.AddError ||
        P.ResourceError || P.DataError)
      return failure(
          "added_prefix_hex requires a successful add and at most one page");
    auto Data = llvm::fromHex(*Hex);
    P.AddedPrefix.assign(Data.begin(), Data.end());
  }
  R.Symbol = std::move(*Name);
  if (P.ViewPage)
    ViewBytes += PageSize;
  R.Resource = std::move(P);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::Record::reportPlatform(j::Object &O) const {
  if (auto *G = std::get_if<PlatformGroup>(&Resource)) {
    j::Array Names, Addresses, Orders;
    for (const auto &M : G->Members) {
      Names.emplace_back(M.Symbol);
      Addresses.emplace_back("0x" + llvm::utohexstr(M.Address));
      Orders.emplace_back(M.Released);
    }
    if (!Symbol.empty()) {
      O["array"] = Symbol;
      O["array_address"] = "0x" + llvm::utohexstr(Address);
    }
    O[G->Drivers ? "platform_drivers" : "platform_devices"] = std::move(Names);
    O["addresses"] = std::move(Addresses);
    O["unregister_order"] = std::move(Orders);
    O["errno"] = Error;
    return;
  }
  const auto &P = std::get<PlatformDevice>(Resource);
  O[P.Full ? "platform_device_full" : "platform_device"] = Symbol;
  O["id"] = P.ID;
  O["device"] = "0x" + llvm::utohexstr(P.Handle);
  if (!P.AddedPrefix.empty()) {
    O["added_prefix_size"] = P.AddedPrefix.size();
    O["prefix_mapped"] = P.AddCalled && !P.Deleted && !Released;
  } else if (P.ViewPage) {
    O["name_pointer"] = true;
    O["name_address"] = "0x" + llvm::utohexstr(P.ViewPage);
  }
  if (!P.Data.empty()) {
    O["data_size"] = P.Data.size();
    O["data_errno"] = P.DataError;
    if (P.DataCalled)
      O["data_status"] = -int(P.DataError);
  }
  if (P.Count) {
    if (P.Ports.empty()) {
      O["resources"] = P.Resources;
      O["resource_address"] = "0x" + llvm::utohexstr(Address);
    } else {
      j::Array Ports;
      for (const auto &Port : P.Ports) {
        j::Object Row{{"start", Port.Start}, {"length", Port.Length}};
        if (Port.Name)
          Row["name"] = *Port.Name;
        Ports.emplace_back(std::move(Row));
      }
      O["io_resources"] = std::move(Ports);
    }
    O["resource_count"] = P.Count;
    O["resource_size"] = P.ResourceSize;
    if (!P.Full)
      O["resource_errno"] = P.ResourceError;
    if (P.ResourcesCalled)
      O["resource_status"] = -int(P.ResourceError);
  }
  if (P.Deleted)
    O["deleted"] = true;
  if (P.Full) {
    O["errno"] = Error;
    return;
  }
  O["add_errno"] = P.AddError;
  if (P.AddCalled)
    O["add_status"] = -int(P.AddError);
}

llvm::Expected<bool>
KernelDrivers::handlePlatform(KernelServices &Services, ExecutionBackend &CPU,
                              const IntegerABI &ABI, llvm::StringRef Name,
                              llvm::ArrayRef<uint64_t> Args) {
  auto Return = [&](uint64_t Value) {
    return CPU.writeRegister(ABI.info().Result,
                             {Value & ABI.info().wordMax(), 0});
  };
  const bool Drivers = Name == "__platform_register_drivers";
  if (Drivers || Name == "platform_add_devices" ||
      Name == "platform_device_register") {
    if (Next == Records.size())
      return registrationError(Name, "missing platform group");
    const auto &R = Records[Next];
    const auto *G = std::get_if<PlatformGroup>(&R.Resource);
    if (!G || G->Drivers != Drivers ||
        bool(R.Address) != (Name != "platform_device_register"))
      return registrationError(Name,
                               "platform registration kind or order mismatch");
    if (auto E = checkPlatformGroup(Services, CPU, R, Args, false))
      return std::move(E);
    if (auto E = Return(uint64_t(0) - R.Error))
      return std::move(E);
    ++Next;
    return true;
  }
  const bool Full = Name == "platform_device_register_full";
  if (Full || Name == "platform_device_alloc") {
    if (Next == Records.size())
      return registrationError(Name, "missing platform device allocation");
    const auto &R = Records[Next];
    const auto *P = std::get_if<PlatformDevice>(&R.Resource);
    if (!P || P->Full != Full ||
        (!Full && uint32_t(Args[1]) != uint32_t(P->ID)))
      return registrationError(Name, "platform device id or order mismatch");
    uint64_t Key = Args[0];
    if (Full) {
      auto Ptr =
          platformName(Services, CPU, Args[0], P->ID, R.Address, P->Count);
      if (!Ptr)
        return Ptr.takeError();
      Key = *Ptr;
      if (P->Count) {
        auto CanRead = CPU.canAccess(R.Address, R.Size, Read);
        if (!CanRead)
          return CanRead.takeError();
        if (!*CanRead)
          return failure("unreadable platform device resource array");
      }
    }
    auto Actual = Services.string(CPU, Key, MaxNameBytes + 1);
    if (!Actual)
      return Actual.takeError();
    if (*Actual != R.Symbol)
      return registrationError(Name, "platform device name mismatch");
    if (auto E = checkUnmapped(CPU, P->Handle, "platform device"))
      return std::move(E);
    if (P->ViewPage && P->AddedPrefix.empty())
      if (auto E = P->mapView(CPU, R.Symbol))
        return std::move(E);
    if (auto E = Return(R.Error ? uint64_t(0) - R.Error : P->Handle))
      return std::move(E);
    ++Next;
    return true;
  }

  const bool Put = Name == "platform_device_put";
  const bool Unregister = Name == "platform_device_unregister";
  if ((Put || Unregister) && !Args[0])
    return true;
  for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
    if (auto *G = std::get_if<PlatformGroup>(&R.Resource); G && R.active()) {
      if (G->Drivers && Name == "platform_unregister_drivers" &&
          Args[0] == R.Address) {
        if (auto E = checkPlatformGroup(Services, CPU, R, Args, true))
          return std::move(E);
        for (auto &M : llvm::reverse(G->Members))
          M.Released = ++G->Removed;
        R.Released = ++Releases;
        return true;
      }
      if (!G->Drivers && Unregister)
        for (auto &M : G->Members)
          if (!M.Released && M.Address == Args[0]) {
            M.Released = ++G->Removed;
            if (G->Removed == G->Members.size())
              R.Released = ++Releases;
            return true;
          }
      continue;
    }
    auto *P = std::get_if<PlatformDevice>(&R.Resource);
    if (!P || !R.active() || P->Handle != Args[0] ||
        Name == "platform_unregister_drivers")
      continue;
    const bool Added =
        !P->Deleted && (P->Full || (P->AddCalled && !P->AddError));
    if (Name == "platform_device_del") {
      if (!Added)
        return failure("platform_device_del requires an added device");
      if (!P->AddedPrefix.empty())
        if (auto E = CPU.addressSpace()->unmap(P->ViewPage, PageSize))
          return std::move(E);
      // The allocation reference survives del until the matching put.
      P->Deleted = true;
      return true;
    }
    if (Put || Unregister) {
      if (Unregister != Added)
        return failure("platform device release does not match add status");
      if (P->ViewPage && (P->AddedPrefix.empty() || Added))
        if (auto E = CPU.addressSpace()->unmap(P->ViewPage, PageSize))
          return std::move(E);
      R.Released = ++Releases;
      return true;
    }
    if (P->Full || P->AddCalled)
      return failure("platform device add already attempted");
    if (Name == "platform_device_add_resources") {
      if (P->ResourcesCalled || !P->Count || uint32_t(Args[2]) != P->Count)
        return failure("platform device resource array mismatch");
      if (!P->Ports.empty()) {
        if (auto E = P->checkPorts(Services, CPU, Args[1]))
          return std::move(E);
      } else {
        if (Args[1] != R.Address)
          return failure("platform device resource array mismatch");
        auto Readable = CPU.canAccess(R.Address, R.Size, Read);
        if (!Readable)
          return Readable.takeError();
        if (!*Readable)
          return failure("unreadable platform device resource array");
      }
      if (auto E = Return(uint64_t(0) - P->ResourceError))
        return std::move(E);
      P->ResourcesCalled = true;
      return true;
    }
    if (P->Count && (!P->ResourcesCalled || P->ResourceError))
      return failure("platform device add requires the declared resources");
    if (Name == "platform_device_add_data") {
      if (P->DataCalled || P->Data.empty() || Args[2] != P->Data.size())
        return failure("platform device data size or order mismatch");
      auto Match =
          Services.matchesInput(CPU, Args[1], P->Data, "platform data");
      if (!Match)
        return Match.takeError();
      if (!*Match)
        return failure("platform device data mismatch");
      if (auto E = Return(uint64_t(0) - P->DataError))
        return std::move(E);
      P->DataCalled = true;
      return true;
    }
    if (!P->Data.empty() && (!P->DataCalled || P->DataError))
      return failure("platform device add requires the declared data");
    // The byte observation starts at the returned device pointer. Its
    // first unavailable byte is on the following unmapped guard page.
    if (!P->AddedPrefix.empty())
      if (auto E = P->mapView(CPU, R.Symbol))
        return std::move(E);
    if (auto E = Return(uint64_t(0) - P->AddError))
      return std::move(E);
    P->AddCalled = true;
    return true;
  }
  return failure("no matching active platform device for " + Name);
}
} // namespace neverd::emulation::linux_supervisor
