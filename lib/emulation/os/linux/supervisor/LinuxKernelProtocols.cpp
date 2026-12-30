//===- LinuxKernelProtocols.cpp - Module registration identities ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// Verify module-owned LP64 tables before registration and again on removal.
/// No socket, file or host device is opened.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"

namespace neverd::emulation::linux_supervisor {
llvm::Error KernelDrivers::Protocol::decode(llvm::StringRef Kind,
                                            llvm::StringRef Key,
                                            const llvm::json::Object &O) {
  using namespace execution_json;
  if (Key == "name") {
    auto N = text(O, Key, Kind == "proto" ? 31 : MaxNameBytes);
    if (!N)
      return N.takeError();
    Name = std::move(*N);
  } else {
    auto N = number(O.get(Key), Key);
    if (!N)
      return N.takeError();
    if (Kind == "packet_type") {
      if (*N > UINT16_MAX)
        return failure("packet ethertype must fit two bytes");
    } else if (*N > UINT8_MAX) {
      return failure("registration " + Key + " must fit one byte");
    }
    if (Kind == "sock_family" && *N >= 46)
      return failure("socket family outside the supported NPROTO range");
    Number = static_cast<uint32_t>(*N);
  }
  if (Kind == "proto") {
    auto Slab = O.getBoolean("alloc_slab");
    if (!Slab)
      return failure("proto requires boolean alloc_slab");
    AllocateSlab = *Slab;
  }
  if (Kind == "can_proto") {
    // CAN_NPROTO, distinct from the number of address families.
    if (Number >= 8)
      return failure("CAN protocol outside CAN_NPROTO");
    auto Type = number(O.get("socket_type"), "socket_type");
    if (!Type)
      return Type.takeError();
    if (*Type != 2 && *Type != 3 && *Type != 5)
      return failure("expected datagram, raw or sequenced CAN socket type");
    auto Ops = text(O, "ops", MaxNameBytes);
    if (!Ops)
      return Ops.takeError();
    auto Prot = text(O, "prot", MaxNameBytes);
    if (!Prot)
      return Prot.takeError();
    auto N = text(O, "name", 31);
    if (!N)
      return N.takeError();
    CAN = CANProtocol{uint32_t(*Type), std::move(*Ops), std::move(*Prot),
                      std::move(*N)};
  }
  if (Kind == "textsearch") {
    // Keep the five callback slots in struct ts_ops order. An omitted
    // destructor requires a null pointer in the actual module.
    for (llvm::StringRef SlotName :
         {"init", "find", "destroy", "get_pattern", "get_pattern_len"}) {
      Search.push_back({SlotName, {}});
      if (SlotName == "destroy" && !O.get(SlotName))
        continue;
      auto Symbol = text(O, SlotName, MaxNameBytes);
      if (!Symbol)
        return Symbol.takeError();
      Search.back().Symbol = std::move(*Symbol);
    }
  }
  llvm::StringRef Field;
  if (Kind == "packet_type")
    Field = "receive";
  else if (Kind == "sock_family" || Kind == "p9_transport")
    Field = "create";
  else if (O.get("id_setup"))
    Field = "id_setup";
  if (!Field.empty()) {
    auto F = text(O, Field, MaxNameBytes);
    if (!F)
      return F.takeError();
    Callback = std::move(*F);
  }
  return llvm::Error::success();
}

void KernelDrivers::Protocol::report(llvm::json::Object &O,
                                     llvm::StringRef Kind, llvm::StringRef Key,
                                     bool Called) const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  if (Key == "name")
    O[Key] = Name;
  else
    O[Key] = Number;
  if (Kind == "proto")
    O["alloc_slab"] = AllocateSlab;
  if (CAN) {
    O["socket_type"] = CAN->SocketType;
    O["ops"] = CAN->Operations;
    O["ops_address"] = Hex(CAN->OpsAddress);
    O["prot"] = CAN->Transport;
    O["prot_address"] = Hex(CAN->Address);
    O["name"] = CAN->Name;
  }
  for (const auto &Op : Search) {
    if (Op.Symbol.empty())
      continue;
    O[Op.Field] = Op.Symbol;
    O[Op.Field.str() + "_address"] = Hex(Op.Address);
  }
  if (Function) {
    if (Kind == "lowpan_nhc") {
      O["id_setup"] = Callback;
      O["id_setup_address"] = Hex(Function);
      O["setup_returned"] = Called;
    } else if (Kind == "packet_type") {
      O["receive"] = Callback;
      O["receive_address"] = Hex(Function);
    } else {
      O["create"] = Callback;
      O["create_address"] = Hex(Function);
    }
  }
}

namespace {
// In the supported LP64 struct proto layouts, the owner and the inline
// 32-byte name are in a common suffix. The slab parameters before them vary.
llvm::Error checkSocketProtocol(KernelServices &Services, ExecutionBackend &CPU,
                                uint64_t Address, uint64_t Size,
                                llvm::StringRef Expected, uint64_t Module) {
  auto Writable = CPU.canAccess(Address, Size, Read | Write);
  if (!Writable)
    return Writable.takeError();
  if (!*Writable)
    return failure("socket protocol requires writable guest data");
  auto &Bytes = Services.Transferred;
  auto Owner =
      readKernelWord(CPU, Address + Size - 64, Bytes, "protocol owner");
  if (!Owner)
    return Owner.takeError();
  if (*Owner != Module)
    return failure("protocol module owner mismatch");
  auto Name = Services.string(CPU, Address + Size - 56, 32);
  if (!Name)
    return Name.takeError();
  if (*Name != Expected)
    return failure("socket protocol name mismatch");
  const uint64_t Offset = Size == 456 ? 336 : Size - 112;
  auto ObjectSize = readKernelWord<uint32_t>(CPU, Address + Offset, Bytes,
                                             "protocol object size");
  if (!ObjectSize)
    return ObjectSize.takeError();
  if (!*ObjectSize)
    return failure("empty socket protocol object size");
  return llvm::Error::success();
}

template <typename WordType = uint64_t>
llvm::Error matchPointer(KernelServices &Services, ExecutionBackend &CPU,
                         uint64_t Address, uint64_t Expected,
                         llvm::StringRef Field) {
  auto Word =
      readKernelWord<WordType>(CPU, Address, Services.Transferred, Field);
  if (!Word)
    return Word.takeError();
  if (*Word != Expected)
    return failure(Field + " mismatch");
  return llvm::Error::success();
}

template <typename WordType = uint64_t>
llvm::Error checkName(KernelServices &Services, ExecutionBackend &CPU,
                      uint64_t Slot, llvm::StringRef Expected) {
  auto Pointer = readKernelWord<WordType>(CPU, Slot, Services.Transferred,
                                          "registration name");
  if (!Pointer)
    return Pointer.takeError();
  auto Name = Services.string(CPU, *Pointer, Expected.size() + 1);
  if (!Name)
    return Name.takeError();
  if (*Name != Expected)
    return failure("registration name mismatch");
  return llvm::Error::success();
}

// struct ts_ops in include/linux/textsearch.h has the same nine pointer
// slots on both ABIs. Validate the guest's unlinked list without inserting
// guest pointers into a host list or fabricating a kernel list head.
template <typename T, typename Operations>
llvm::Error checkSearch(KernelServices &Services, ExecutionBackend &CPU,
                        uint64_t Address, const Operations &Ops,
                        uint64_t Owner) {
  if (auto E = checkName<T>(Services, CPU, Address, Ops.Name))
    return E;
  uint64_t Slot = Address + sizeof(T);
  for (const auto &Op : Ops.Search) {
    if (auto E = matchPointer<T>(Services, CPU, Slot, Op.Address, Op.Field))
      return E;
    Slot += sizeof(T);
  }
  if (auto E = matchPointer<T>(Services, CPU, Slot, Owner, "textsearch owner"))
    return E;
  const uint64_t List = Slot + sizeof(T);
  if (auto E =
          matchPointer<T>(Services, CPU, List, List, "textsearch list.next"))
    return E;
  return matchPointer<T>(Services, CPU, List + sizeof(T), List,
                         "textsearch list.prev");
}
} // namespace

// These selectors are part of the registration identity. Read them
// again on removal, including when a guest has modified a writable table.
llvm::Error KernelDrivers::Record::checkProtocol(KernelServices &Services,
                                                 ExecutionBackend &CPU,
                                                 uint64_t Module) const {
  auto &Bytes = Services.Transferred;
  if (Kind == "textsearch")
    return Size == 36 ? checkSearch<uint32_t>(Services, CPU, Address, *Selector,
                                              Module)
                      : checkSearch<uint64_t>(Services, CPU, Address, *Selector,
                                              Module);
  if (Kind == "proto")
    return checkSocketProtocol(Services, CPU, Address, Size, Selector->Name,
                               Module);
  if (Selector->CAN) {
    const auto &C = *Selector->CAN;
    auto Type =
        readKernelWord<uint32_t>(CPU, Address, Bytes, "CAN socket type");
    if (!Type)
      return Type.takeError();
    auto Number =
        readKernelWord<uint32_t>(CPU, Address + 4, Bytes, "CAN protocol");
    if (!Number)
      return Number.takeError();
    if (*Type != C.SocketType || *Number != Selector->Number)
      return failure("CAN socket type or protocol mismatch");
    if (auto E =
            matchPointer(Services, CPU, Address + 8, C.OpsAddress, "CAN ops"))
      return E;
    if (auto E =
            matchPointer(Services, CPU, Address + 16, C.Address, "CAN prot"))
      return E;
    auto Family =
        readKernelWord<uint32_t>(CPU, C.OpsAddress, Bytes, "CAN family");
    if (!Family)
      return Family.takeError();
    if (*Family != 29) // PF_CAN
      return failure("expected CAN protocol operations");
    return checkSocketProtocol(Services, CPU, C.Address, C.Size, C.Name,
                               Module);
  }
  if (Kind == "packet_type") {
    // packet_type.type is __be16 on both guest architectures. The supported
    // wildcard form has no net_device, so it cannot retain a device reference.
    auto Type = readKernelWord<uint16_t>(CPU, Address, Bytes, "packet type");
    if (!Type)
      return Type.takeError();
    if (llvm::byteswap(*Type) != Selector->Number)
      return failure("packet ethertype mismatch");
    if (auto E = matchPointer(Services, CPU, Address + 8, 0, "packet device"))
      return E;
    return matchPointer(Services, CPU, Address + 16, Selector->Function,
                        "packet receive callback");
  }
  const bool NHC = Kind == "lowpan_nhc";
  const bool Diag = Kind == "sock_diag";
  const bool Socket = Kind == "sock_family";
  const bool P9 = Kind == "p9_transport";
  if (P9) {
    // p9_trans_module begins with list_head followed by the transport name.
    if (auto E = checkName(Services, CPU, Address + 16, Selector->Name))
      return E;
  } else if (NHC || Diag) {
    unsigned Offset =
        NHC ? (Selector->Function ? 32 : 8) : (Size == 40 ? 8 : 0);
    auto N = readKernelWord<uint8_t>(CPU, Address + Offset, Bytes,
                                     "protocol selector");
    if (!N)
      return N.takeError();
    if (*N != Selector->Number)
      return failure("protocol selector mismatch");
  } else {
    unsigned Offset = Kind == "tty_ldisc" ? 8 : 0;
    auto N = readKernelWord<uint32_t>(CPU, Address + Offset, Bytes,
                                      "protocol selector");
    if (!N)
      return N.takeError();
    if (*N != Selector->Number)
      return failure("protocol selector mismatch");
  }
  // The flags preceding owner occupy an extra word in the 104-byte
  // p9_trans_module. The create function always follows owner.
  const unsigned P9Owner = Size == 96 ? 32 : 40;
  if (P9 || Socket || Kind == "ppp_compressor" || (Diag && Size == 40)) {
    unsigned Offset = P9 ? P9Owner : Socket ? 16 : Diag ? 0 : 112;
    auto Owner = readKernelWord(CPU, Address + Offset, Bytes, "protocol owner");
    if (!Owner)
      return Owner.takeError();
    if (*Owner != Module)
      return failure("protocol module owner mismatch");
  }
  if (P9 || Socket) {
    auto Fn = readKernelWord(CPU, Address + (P9 ? P9Owner + 8 : 8), Bytes,
                             "protocol create");
    if (!Fn)
      return Fn.takeError();
    if (*Fn != Selector->Function)
      return failure("protocol create callback mismatch");
  }
  if (NHC && Selector->Function) {
    auto Fn = readKernelWord(CPU, Address + 72, Bytes, "6LoWPAN idsetup");
    if (!Fn)
      return Fn.takeError();
    if (*Fn != Selector->Function)
      return failure("6LoWPAN ID setup callback mismatch");
    auto Length = readKernelWord(CPU, Address + 64, Bytes, "6LoWPAN idlen");
    if (!Length)
      return Length.takeError();
    if (*Length != 1)
      return failure("expected a one-byte 6LoWPAN ID");
    uint64_t ID = 0;
    for (unsigned Offset : {48, 56}) {
      auto Ptr =
          readKernelWord(CPU, Address + Offset, Bytes, "6LoWPAN ID buffer");
      if (!Ptr)
        return Ptr.takeError();
      auto Access = CPU.canAccess(*Ptr, 1, Read | Write);
      if (!Access)
        return Access.takeError();
      if (!*Access || *Ptr == ID || (*Ptr >= Address && *Ptr < Address + Size))
        return failure("6LoWPAN requires separate writable ID and mask bytes");
      ID = *Ptr;
    }
  }
  return llvm::Error::success();
}

llvm::Error KernelDrivers::finishIDSetup(KernelServices &Services,
                                         ExecutionBackend &CPU,
                                         const IntegerABI &ABI) {
  if (auto E = Records[Next].checkProtocol(Services, CPU, Owner))
    return E;
  if (auto E = CPU.writeRegister(ABI.info().Result,
                                 {uint64_t(0) - Records[Next].Error, 0}))
    return E;
  ++Next;
  return llvm::Error::success();
}

// A single notifier on an otherwise empty chain keeps next == NULL.
// No notification is dispatched and the bus is used for identity only.
llvm::Error KernelDrivers::NotifierBlock::check(KernelServices &Services,
                                                ExecutionBackend &CPU,
                                                uint64_t BusArg,
                                                uint64_t Address) const {
  if (!Bus.empty() && BusArg != BusAddress)
    return failure("bus notifier bus mismatch");
  // A priority (int) follows the two pointers. Do not combine next and
  // priority into a single word when reading an i386 notifier.
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  auto Call =
      readKernelPointer(CPU, Address, Services.Transferred, "notifier_call");
  if (!Call)
    return Call.takeError();
  if (*Call != Function)
    return failure(Bus.empty() ? "notifier callback mismatch"
                               : "bus notifier callback mismatch");
  auto Next = readKernelPointer(CPU, Address + (I386 ? 4 : 8),
                                Services.Transferred, "notifier next");
  if (!Next)
    return Next.takeError();
  if (*Next)
    return failure(Bus.empty() ? "notifier requires an empty chain"
                               : "bus notifier requires an empty chain");
  return llvm::Error::success();
}

llvm::Error KernelDrivers::DriverFile::check(KernelServices &Services,
                                             ExecutionBackend &CPU,
                                             uint64_t ParentArg,
                                             uint64_t Address,
                                             uint64_t Size) const {
  if (ParentArg != Parent + Offset)
    return failure("driver_file parent mismatch");
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned W = I386 ? 4 : 8;
  if (auto E = I386 ? checkName<uint32_t>(Services, CPU, Address, Name)
                    : checkName(Services, CPU, Address, Name))
    return E;
  auto &Bytes = Services.Transferred;
  auto Perm =
      readKernelWord<uint16_t>(CPU, Address + W, Bytes, "driver_file mode");
  if (!Perm)
    return Perm.takeError();
  if (*Perm != Mode)
    return failure("driver_file mode mismatch");
  auto Reader =
      readKernelPointer(CPU, Address + Size - 2 * W, Bytes, "driver_file show");
  if (!Reader)
    return Reader.takeError();
  auto Writer =
      readKernelPointer(CPU, Address + Size - W, Bytes, "driver_file store");
  if (!Writer)
    return Writer.takeError();
  if (*Reader != ShowFunction || *Writer != StoreFunction)
    return failure("driver_file callback mismatch");
  return llvm::Error::success();
}

// The 64- and 72-byte bin_attribute layouts have a common prefix. The
// latter adds llseek before mmap. Accept only a read-only attribute whose
// reader and parent have both been declared by the caller.
llvm::Error KernelDrivers::BinaryAttribute::check(
    KernelServices &Services, ExecutionBackend &CPU, uint64_t ParentArg,
    uint64_t Address, uint64_t Size, bool Removing) {
  auto &Transferred = Services.Transferred;
  auto Object = readKernelWord(CPU, ParentSlot, Transferred, "sysfs parent");
  if (!Object)
    return Object.takeError();
  if (!ParentArg || ParentArg != *Object || (Removing && ParentArg != Parent))
    return failure("sysfs binary attribute parent mismatch");
  if (auto E = checkUnmapped(CPU, ParentArg, "sysfs parent"))
    return E;
  if (auto E = checkName(Services, CPU, Address, Name))
    return E;
  auto Mode =
      readKernelWord<uint16_t>(CPU, Address + 8, Transferred, "sysfs mode");
  if (!Mode)
    return Mode.takeError();
  if (*Mode != 0444)
    return failure("expected read-only sysfs mode 0444");
  // CONFIG_DEBUG_LOCK_ALLOC expands the embedded attribute from 16 to
  // 40 bytes. The 56-byte bin_attribute predates the f_mapping callback.
  const unsigned AttrSize = Size >= 88 ? 40 : 16;
  const unsigned ReadOffset = Size == 56 ? 32 : AttrSize + 24;
  auto Extent =
      readKernelWord(CPU, Address + AttrSize, Transferred, "sysfs size");
  if (!Extent)
    return Extent.takeError();
  if (!*Extent || *Extent > INT64_MAX || (Removing && *Extent != Bytes))
    return failure("invalid or changed sysfs binary size");
  auto Private = readKernelWord(CPU, Address + AttrSize + 8, Transferred,
                                "sysfs private data");
  if (!Private)
    return Private.takeError();
  if (Removing && *Private != Data)
    return failure("sysfs binary attribute data changed");
  if (ReadCallback == "sysfs_bin_attr_simple_read") {
    if (!*Private || *Extent > UINT64_MAX - *Private)
      return failure("invalid sysfs binary data extent");
    auto Access = CPU.canAccess(*Private, *Extent, Read);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return failure("sysfs binary data must be readable");
  }
  for (uint64_t Offset = AttrSize + 16; Offset < Size; Offset += 8) {
    auto Slot =
        readKernelWord(CPU, Address + Offset, Transferred, "sysfs callback");
    if (!Slot)
      return Slot.takeError();
    if (*Slot != (Offset == ReadOffset ? Function : 0))
      return failure("sysfs binary callback mismatch");
  }
  Parent = ParentArg;
  Bytes = *Extent;
  Data = *Private;
  return llvm::Error::success();
}

// The sysfs caller supplies a bounded offset and count. Model only a
// currently registered simple reader. The file token is never dereferenced.
llvm::Expected<bool>
KernelDrivers::readBinaryAttribute(KernelServices &Services,
                                   ExecutionBackend &CPU, const IntegerABI &ABI,
                                   llvm::ArrayRef<uint64_t> Args) {
  for (auto &R : llvm::MutableArrayRef<Record>(Records).take_front(Next)) {
    if (!R.Attribute || !R.active() || R.Address != Args[2])
      continue;
    auto &A = *R.Attribute;
    if (A.ReadCallback != "sysfs_bin_attr_simple_read")
      break;
    if (auto E = A.check(Services, CPU, Args[1], R.Address, R.Size, true))
      return std::move(E);
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    uint64_t Tail[3];
    for (unsigned I = 0; I < 3; ++I) {
      auto V = ABI.readArgument(CPU, (*SP)[0], I + 3);
      if (!V)
        return V.takeError();
      Tail[I] = *V;
    }
    const auto [Dest, Offset, Count] = Tail;
    if (Offset > A.Bytes || Count > A.Bytes - Offset ||
        Count > limits::emulation::kLinuxKernelMaxServiceBytes -
                    Services.Transferred)
      return failure("sysfs binary read outside the declared extent or budget");
    if (Count) {
      const uint64_t Source = A.Data + Offset;
      if ((Dest < Source ? Source - Dest : Dest - Source) < Count)
        return failure("overlapping sysfs binary read");
      std::vector<uint8_t> Buffer(Count);
      if (auto E = CPU.read(Source, Buffer))
        return std::move(E);
      if (auto E = Services.store(CPU, Dest, Buffer))
        return std::move(E);
    }
    if (auto E = CPU.writeRegister(ABI.info().Result, {Count, 0}))
      return std::move(E);
    return true;
  }
  return failure("sysfs binary read requires an active simple attribute");
}
} // namespace neverd::emulation::linux_supervisor
