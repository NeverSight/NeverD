//===- LinuxKernelGenericNetlink.cpp - Guest family registration ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the module's initialized genl_family and publish the supplied
/// family and group numbers. No sockets, packets or host registry are used.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

bool validID(llvm::StringRef Name, uint64_t ID) {
  // include/uapi/linux/genetlink.h reserves 16..18. Only the kernel
  // registers the controller. The two legacy drivers have fixed IDs.
  if (Name == "VFS_DQUOT")
    return ID == 17;
  if (Name == "pmcraid")
    return ID == 18;
  return ID >= 19 && ID <= 1023;
}

bool validGroups(llvm::StringRef Name, uint64_t ID, uint64_t First,
                 size_t Count) {
  if (Name == "NET_DM")
    return First == 1 && Count == 1;
  if (ID == 17 || ID == 18)
    return First == ID && Count == 1;
  if (First < 2 || First > uint64_t(INT32_MAX) - (Count - 1))
    return false;
  return First > 18 || First + Count <= 16;
}
} // namespace

llvm::Error KernelDrivers::GenlFamily::decode(const j::Object &O,
                                              unsigned Error) {
  auto Family = text(O, "name", 15);
  if (!Family)
    return Family.takeError();
  Name = std::move(*Family);
  if (Name == "nlctrl")
    return failure("the generic netlink controller is not a module family");
  auto V = number(O.get("version"), "version");
  if (!V)
    return V.takeError();
  if (*V > UINT8_MAX)
    return failure("invalid genl_family version");
  Version = uint32_t(*V);
  auto Offset = number(O.get("module_offset"), "module_offset");
  if (!Offset)
    return Offset.takeError();
  if (!*Offset || *Offset > 112 || *Offset % 4)
    return failure("invalid genl_family module_offset");
  ModuleOffset = unsigned(*Offset);

  if (O.get("groups")) {
    const auto *List = O.getArray("groups");
    if (!List || List->empty() || List->size() > 64)
      return failure("expected 1 to 64 generic netlink groups");
    for (const auto &Item : *List) {
      auto S = Item.getAsString();
      if (!S || S->empty() || S->size() > 15 || S->contains('\0') ||
          llvm::is_contained(Groups, *S))
        return failure("invalid or duplicate generic netlink group name");
      Groups.push_back(S->str());
    }
    auto Stride = number(O.get("group_size"), "group_size");
    if (!Stride)
      return Stride.takeError();
    if (*Stride < 16 || *Stride > 18)
      return failure("invalid generic netlink group_size");
    GroupSize = unsigned(*Stride);
  } else if (O.get("group_size") || O.get("mcgrp_offset"))
    return failure("group_size and mcgrp_offset require groups");

  // Only model errors returned before the ID allocator changes the family.
  if (Error) {
    if ((Error != 17 && Error != 22) || O.get("id") || O.get("mcgrp_offset"))
      return failure(
          "genl_family requires an early error without assigned numbers");
    return llvm::Error::success();
  }
  auto Assigned = number(O.get("id"), "id");
  if (!Assigned)
    return Assigned.takeError();
  if (!validID(Name, *Assigned))
    return failure("invalid generic netlink family id");
  ID = uint32_t(*Assigned);
  if (!Groups.empty()) {
    auto First = number(O.get("mcgrp_offset"), "mcgrp_offset");
    if (!First)
      return First.takeError();
    if (!validGroups(Name, ID, *First, Groups.size()))
      return failure("invalid generic netlink multicast range");
    FirstGroup = uint32_t(*First);
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::GenlFamily::bind(uint64_t Size, unsigned WordSize) {
  // The module pointer disambiguates equally sized layouts. Older kernels
  // keep the private ID first. Newer ones place both fields near the end.
  if (WordSize == 4) {
    if (Size != 72 || ModuleOffset != 68 || (GroupSize && GroupSize != 17))
      return failure("unsupported i386 genl_family layout");
  } else {
    const bool Legacy = Size == 104 && ModuleOffset == 88;
    const bool Small = (Size == 104 || Size == 112) && ModuleOffset == 96;
    const bool Split = Size == 120 && ModuleOffset == 96;
    SocketPrivate = (Size == 160 || Size == 168) && ModuleOffset == 112;
    if (!(Legacy || Small || Split || SocketPrivate))
      return failure("unsupported genl_family layout");
    if (GroupSize &&
        (Legacy ? GroupSize > 17 : GroupSize != (Split ? 18u : 17u)))
      return failure(
          "generic netlink group_size does not match the family layout");
    if (Split || SocketPrivate) {
      NameOffset = 4;
      IDOffset = Split ? 104 : 144;
      FirstOffset = IDOffset + 4;
      return llvm::Error::success();
    }
  }
  NameOffset = 8;
  IDOffset = 0;
  FirstOffset = 32;
  return llvm::Error::success();
}

bool KernelDrivers::GenlFamily::overlaps(const GenlFamily &Other) const {
  return ID == Other.ID || Name == Other.Name ||
         (FirstGroup && Other.FirstGroup &&
          FirstGroup < Other.FirstGroup + Other.Groups.size() &&
          Other.FirstGroup < FirstGroup + Groups.size());
}

llvm::Error KernelDrivers::GenlFamily::check(KernelServices &Services,
                                             ExecutionBackend &CPU,
                                             uint64_t Address, uint64_t Owner,
                                             bool Removing) const {
  auto &Used = Services.Transferred;
  auto Module = readKernelPointer(CPU, Address + ModuleOffset, Used,
                                  "generic netlink module");
  if (!Module)
    return Module.takeError();
  auto Family = Services.string(CPU, Address + NameOffset, 16);
  if (!Family)
    return Family.takeError();
  auto V = readKernelWord<uint32_t>(CPU, Address + NameOffset + 16, Used,
                                    "generic netlink version");
  if (!V)
    return V.takeError();
  if (*Module != Owner || *Family != Name || *V != Version)
    return failure("generic netlink family name, version or module mismatch");
  if (SocketPrivate) {
    auto Size = readKernelWord(CPU, Address + 120, Used, "socket private size");
    if (!Size)
      return Size.takeError();
    if (*Size)
      return failure("generic netlink socket-private data is unsupported");
  }

  auto Number = readKernelWord<uint32_t>(CPU, Address + IDOffset, Used,
                                         "generic netlink family id");
  if (!Number)
    return Number.takeError();
  auto Base = readKernelWord<uint32_t>(CPU, Address + FirstOffset, Used,
                                       "generic netlink group offset");
  if (!Base)
    return Base.takeError();
  if (*Number != (Removing ? ID : 0) || *Base != (Removing ? FirstGroup : 0))
    return failure("unexpected generic netlink family or group number");

  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned W = I386 ? 4 : 8;
  auto Count =
      readKernelWord<uint8_t>(CPU, Address + (NameOffset == 8 ? 39 : 32), Used,
                              "generic netlink group count");
  if (!Count)
    return Count.takeError();
  auto Table = readKernelPointer(CPU, Address + ModuleOffset - W, Used,
                                 "generic netlink group array");
  if (!Table)
    return Table.takeError();
  if (*Count != Groups.size() || bool(*Table) != !Groups.empty())
    return failure("generic netlink group array mismatch");
  const auto Bytes = Groups.size() * GroupSize;
  if (Bytes) {
    if (*Table > (I386 ? UINT32_MAX : UINT64_MAX) - (Bytes - 1))
      return failure("invalid generic netlink group array range");
    auto Readable = CPU.canAccess(*Table, Bytes, Read);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return failure("unreadable generic netlink group array");
    for (size_t I = 0; I < Groups.size(); ++I) {
      auto G = Services.string(CPU, *Table + I * GroupSize, 16);
      if (!G)
        return G.takeError();
      if (*G != Groups[I])
        return failure("generic netlink multicast group name mismatch");
    }
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::GenlFamily::publish(KernelServices &Services,
                                               ExecutionBackend &CPU,
                                               uint64_t Address) const {
  const KernelServices::WordOutput Outputs[] = {
      {Address + IDOffset, ID}, {Address + FirstOffset, FirstGroup}};
  return Services.storeWords(
      CPU, llvm::ArrayRef(Outputs).take_front(FirstGroup ? 2 : 1));
}

void KernelDrivers::GenlFamily::report(j::Object &O) const {
  O["name"] = Name;
  O["version"] = Version;
  O["module_offset"] = ModuleOffset;
  if (ID)
    O["id"] = ID;
  if (!Groups.empty()) {
    j::Array Rows;
    for (const auto &G : Groups)
      Rows.push_back(G);
    O["groups"] = std::move(Rows);
    O["group_size"] = GroupSize;
    if (FirstGroup)
      O["mcgrp_offset"] = FirstGroup;
  }
}
} // namespace neverd::emulation::linux_supervisor
