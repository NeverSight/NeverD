//===- LinuxKernelCharacter.cpp - Character devices and classes ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Model a single major's minor range and the guest-visible class object.
/// Registration never opens devices or installs file operations on the host.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelPrint.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace llvm::support::endian;
namespace j = llvm::json;

constexpr unsigned MinorBits = 20, MinorCount = 1u << MinorBits;
constexpr unsigned MajorLimit = 512, MajorBuckets = 255;
constexpr size_t MaxDeviceName = 63;
constexpr uint32_t GFPZero = 0x100;

bool knownClassSize(uint64_t Size) {
  return Size == 96 || Size == 128 || Size == 120 || Size == 152;
}

bool dynamicMajor(uint64_t Major) {
  return (Major >= 234 && Major < MajorBuckets) ||
         (Major >= 384 && Major < MajorLimit);
}
} // namespace

llvm::Error KernelDrivers::decodeCharacter(const j::Object &O) {
  Record R;
  auto Err = number(O.get("errno"), "errno");
  if (!Err)
    return Err.takeError();
  if (*Err > 4095)
    return failure("invalid character device or class errno");
  R.Error = static_cast<unsigned>(*Err);
  if (O.get("heap_class")) {
    if (auto E = keys(O, {"heap_class", "class_size", "class_release",
                          "dev_release", "errno"}))
      return E;
    auto Name = text(O, "heap_class", MaxNameBytes);
    if (!Name)
      return Name.takeError();
    auto Size = number(O.get("class_size"), "class_size");
    if (!Size)
      return Size.takeError();
    if (!knownClassSize(*Size))
      return failure("unsupported LP64 class_size");
    auto Release = text(O, "class_release", MaxNameBytes);
    if (!Release)
      return Release.takeError();
    auto Dev = text(O, "dev_release", MaxNameBytes, false);
    if (!Dev)
      return Dev.takeError();
    if (*Release == *Dev)
      return failure("heap_class requires distinct release callbacks");
    HeapClass C;
    C.Bytes = static_cast<uint32_t>(*Size);
    C.ClassRelease = std::move(*Release);
    C.DevRelease = std::move(*Dev);
    R.Kind = "class";
    R.Size = C.Bytes;
    R.DynamicClass = std::move(C);
    R.Symbol = std::move(*Name);
  } else if (O.get("device_create")) {
    if (auto E = keys(O, {"device_create", "class_record", "major", "minor",
                          "device", "errno"}))
      return E;
    auto Name = text(O, "device_create", MaxNameBytes);
    if (!Name)
      return Name.takeError();
    if (*Name == "." || *Name == ".." || llvm::StringRef(*Name).contains('/'))
      return failure("expected one class device name");
    auto Index = number(O.get("class_record"), "class_record");
    if (!Index)
      return Index.takeError();
    if (*Index >= Records.size() ||
        (Records[*Index].Kind != "class" &&
         !std::holds_alternative<DeviceClass>(Records[*Index].Resource)))
      return failure("class_record requires the index of an earlier class");
    auto Major = number(O.get("major"), "major");
    if (!Major)
      return Major.takeError();
    auto Minor = number(O.get("minor"), "minor");
    if (!Minor)
      return Minor.takeError();
    if (*Major > UINT32_MAX >> MinorBits || *Minor >= MinorCount)
      return failure("class device number exceeds dev_t");
    uint64_t Handle = 0;
    if (!R.Error) {
      auto Address = number(O.get("device"), "device");
      if (!Address)
        return Address.takeError();
      if (!*Address)
        return failure("device_create requires a nonzero device handle");
      if (auto E = checkHandle(*Address, "class device"))
        return E;
      Handle = *Address;
    } else if (O.get("device"))
      return failure("failed device_create cannot have a device handle");
    R.Symbol = std::move(*Name);
    R.Resource = ClassDevice{unsigned(*Index),
                             uint32_t((*Major << MinorBits) | *Minor), Handle};
  } else if (O.get("class_create")) {
    if (auto E = keys(O, {"class_create", "class_size", "class_release",
                          "class_private", "dev_kobj", "errno"}))
      return E;
    auto Name = text(O, "class_create", MaxNameBytes);
    if (!Name)
      return Name.takeError();
    auto Bytes = number(O.get("class_size"), "class_size");
    if (!Bytes)
      return Bytes.takeError();
    if (!knownClassSize(*Bytes))
      return failure("unsupported LP64 class_size");
    DeviceClass D;
    D.Bytes = static_cast<uint32_t>(*Bytes);
    auto Identity = [&](llvm::StringRef Key, uint64_t &Field,
                        bool Required) -> llvm::Error {
      if (!Required)
        return O.get(Key) ? failure("unexpected class handle " + Key)
                          : llvm::Error::success();
      auto Value = number(O.get(Key), Key);
      if (!Value)
        return Value.takeError();
      if (!*Value || *Value % 8 || *Value >= uint64_t(-4095))
        return failure("invalid class handle " + Key);
      for (const auto &Other : Records)
        if (Other.usesHandle(*Value))
          return failure("class handle aliases a driver resource");
      Field = *Value;
      return llvm::Error::success();
    };
    if (auto E = Identity("class_release", D.Release, !R.Error))
      return E;
    if (auto E = Identity("class_private", D.Private, D.legacy() && !R.Error))
      return E;
    if (auto E = Identity("dev_kobj", D.DeviceKObj, D.legacy() && !R.Error))
      return E;
    if (D.Private && (D.Private == D.Release || D.Private == D.DeviceKObj ||
                      D.DeviceKObj == D.Release))
      return failure("overlapping class handles");
    R.Symbol = std::move(*Name);
    R.Resource = D;
  } else {
    const bool Region = O.get("chrdev_region") != nullptr;
    if (Region) {
      if (auto E = keys(O, {"chrdev_region", "major", "minor_start", "count",
                            "devt", "assigned_major", "errno"}))
        return E;
    } else if (auto E =
                   keys(O, {"chrdev", "major", "minor_start", "count", "ops",
                            "owner_is_null", "assigned_major", "errno"}))
      return E;
    auto Name = text(O, Region ? "chrdev_region" : "chrdev", MaxDeviceName);
    if (!Name)
      return Name.takeError();
    auto Major = number(O.get("major"), "major");
    if (!Major)
      return Major.takeError();
    auto Minor = number(O.get("minor_start"), "minor_start");
    if (!Minor)
      return Minor.takeError();
    auto Count = number(O.get("count"), "count");
    if (!Count)
      return Count.takeError();
    if (*Major >= MajorLimit || *Minor >= MinorCount || !*Count ||
        *Count > MinorCount - *Minor)
      return failure("invalid single-major character device range");
    CharacterDevice D;
    D.Major = static_cast<uint32_t>(*Major);
    D.Minor = static_cast<uint32_t>(*Minor);
    D.Count = static_cast<uint32_t>(*Count);
    if (!D.Major && !R.Error) {
      auto Assigned = number(O.get("assigned_major"), "assigned_major");
      if (!Assigned)
        return Assigned.takeError();
      if (!dynamicMajor(*Assigned))
        return failure("invalid dynamic character device major");
      D.Assigned = static_cast<uint32_t>(*Assigned);
    } else if (O.get("assigned_major"))
      return failure(
          "assigned_major requires a successful dynamic registration");
    if (!Region) {
      auto Ops = text(O, "ops", MaxNameBytes);
      if (!Ops)
        return Ops.takeError();
      D.Operations = std::move(*Ops);
      if (auto E = boolean(O, "owner_is_null", R.NullOwner))
        return E;
    } else if (O.get("devt")) {
      if (D.Major)
        return failure("devt names the output of alloc_chrdev_region only");
      auto Output = text(O, "devt", MaxNameBytes);
      if (!Output)
        return Output.takeError();
      D.Output = std::move(*Output);
    }
    R.Symbol = std::move(*Name);
    R.Resource = std::move(D);
  }
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::Record::reportCharacter(j::Object &O) const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  O["errno"] = Error;
  if (const auto *D = std::get_if<ClassDevice>(&Resource)) {
    O["device_create"] = Symbol;
    O["class_record"] = D->ClassIndex;
    O["major"] = D->Number >> MinorBits;
    O["minor"] = D->Number & (MinorCount - 1);
    if (D->Handle)
      O["device"] = Hex(D->Handle);
    if (Address)
      O["class_address"] = Hex(Address);
    return;
  }
  if (const auto *C = std::get_if<DeviceClass>(&Resource)) {
    O["class_create"] = Symbol;
    O["class_size"] = C->Bytes;
    if (C->Release)
      O["class_release"] = Hex(C->Release);
    if (C->Private) {
      O["class_private"] = Hex(C->Private);
      O["dev_kobj"] = Hex(C->DeviceKObj);
    }
    if (Address)
      O["class_address"] = Hex(Address);
    if (LockKey)
      O["lock_class_key"] = Hex(LockKey);
    return;
  }
  const auto &D = std::get<CharacterDevice>(Resource);
  O[D.region() ? "chrdev_region" : "chrdev"] = Symbol;
  O["major"] = D.Major;
  O["minor_start"] = D.Minor;
  O["count"] = D.Count;
  if (D.Assigned)
    O["assigned_major"] = D.Assigned;
  if (!D.Operations.empty()) {
    O["ops"] = D.Operations;
    O["ops_address"] = Hex(Address);
  }
  if (!D.Output.empty())
    O["devt"] = D.Output;
  if (D.OutputAddress)
    O["devt_address"] = Hex(D.OutputAddress);
}

bool KernelDrivers::characterRangeAvailable(uint32_t Major, uint32_t Minor,
                                            uint32_t Count,
                                            bool Dynamic) const {
  // The first dynamic pool requires an empty hash bucket. The extended
  // pool requires an unused major. Fixed majors can share disjoint ranges.
  auto Conflicts = [&](uint32_t M, uint32_t Start, uint32_t Lines) {
    if (Dynamic)
      return Major < MajorBuckets ? M % MajorBuckets == Major : M == Major;
    return M == Major && Minor < Start + Lines && Start < Minor + Count;
  };
  for (const auto &R : llvm::ArrayRef(Records).take_front(Next)) {
    if (!R.active())
      continue;
    if (const auto *D = std::get_if<CharacterDevice>(&R.Resource)) {
      if (Conflicts(D->majorNumber(), D->Minor, D->Count))
        return false;
    } else if (const auto *T = std::get_if<TTYRegistration>(&R.Resource))
      if (Conflicts(T->majorNumber(), T->Minor, T->Lines))
        return false;
  }
  return true;
}

llvm::Expected<bool>
KernelDrivers::handleCharacter(KernelServices &Services, ExecutionBackend &CPU,
                               const IntegerABI &ABI, llvm::StringRef Name,
                               llvm::ArrayRef<uint64_t> Args) {
  const bool WithOps =
      Name == "__register_chrdev" || Name == "__unregister_chrdev";
  const bool Allocate = Name == "alloc_chrdev_region";
  const bool Release =
      Name == "__unregister_chrdev" || Name == "unregister_chrdev_region";
  const auto First = static_cast<uint32_t>(Args[0]);
  const auto Major = WithOps ? First : Allocate ? 0u : First >> MinorBits;
  const auto Minor = WithOps || Allocate ? static_cast<uint32_t>(Args[1])
                                         : First & (MinorCount - 1);
  const auto Count = static_cast<uint32_t>(Args[WithOps || Allocate ? 2 : 1]);
  uint64_t NamePointer = Args[2], Ops = 0;
  if (WithOps || Allocate) {
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto P = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!P)
      return P.takeError();
    NamePointer = *P;
    if (WithOps && !Release) {
      auto Object = ABI.readArgument(CPU, (*SP)[0], 4);
      if (!Object)
        return Object.takeError();
      Ops = *Object;
    }
  }
  if (Release) {
    for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
      auto *D = std::get_if<CharacterDevice>(&R.Resource);
      if (!D || !R.active() || WithOps == D->region() ||
          Major != D->majorNumber() || Minor != D->Minor || Count != D->Count)
        continue;
      if (WithOps) {
        auto Actual = Services.string(CPU, NamePointer, MaxDeviceName + 1);
        if (!Actual)
          return Actual.takeError();
        if (*Actual != R.Symbol)
          return failure("character device release name mismatch");
      }
      R.Released = ++Releases;
      return true;
    }
    return failure("no matching active character device range for " + Name);
  }
  if (Next == Records.size())
    return registrationError(Name, "missing character device registration");
  auto &R = Records[Next];
  auto *D = std::get_if<CharacterDevice>(&R.Resource);
  if (!D || WithOps == D->region() || (!WithOps && !Allocate && !Major) ||
      Major != D->Major || Minor != D->Minor || Count != D->Count)
    return registrationError(
        Name, "character device range or order mismatch (major=" +
                  llvm::Twine(Major) + ", minor=" + llvm::Twine(Minor) +
                  ", count=" + llvm::Twine(Count) + ")");
  auto Actual = Services.string(CPU, NamePointer, MaxDeviceName + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Symbol)
    return registrationError(Name, "character device name mismatch");
  if (WithOps) {
    if (Ops != R.Address)
      return registrationError(Name,
                               "character device file_operations mismatch");
    auto Module = readKernelPointer(CPU, Ops, Services.Transferred,
                                    "file_operations owner");
    if (!Module)
      return Module.takeError();
    if (*Module != (R.NullOwner ? 0 : Owner))
      return registrationError(Name, "file_operations owner mismatch");
  }
  if (Allocate && (!Args[0] || Args[0] % 4 ||
                   (D->OutputAddress && D->OutputAddress != Args[0])))
    return registrationError(Name, "alloc_chrdev_region dev_t output mismatch");
  if (!R.Error) {
    if (!characterRangeAvailable(D->majorNumber(), Minor, Count,
                                 D->Assigned != 0))
      return failure("character device numbers already in use");
    if (Allocate) {
      uint8_t Bytes[4];
      write32le(Bytes, D->device());
      if (auto E = Services.store(CPU, Args[0], Bytes))
        return std::move(E);
      D->OutputAddress = Args[0];
    }
  }
  const uint64_t Result = R.Error   ? uint64_t(0) - R.Error
                          : WithOps ? D->Assigned
                                    : 0;
  if (auto E = CPU.writeRegister(ABI.info().Result,
                                 {Result & ABI.info().wordMax(), 0}))
    return std::move(E);
  ++Next;
  return true;
}

llvm::Error KernelDrivers::HeapClass::check(KernelServices &Services,
                                            ExecutionBackend &CPU,
                                            uint64_t Address,
                                            llvm::StringRef Label,
                                            bool Removing) {
  const auto &Live = Services.Heap.Live;
  auto A = Live.find(Address);
  using Source = KernelHeap::Allocator;
  if (A == Live.end() || A->second.Requested != Bytes || A->second.Device ||
      A->second.Source != (Removing ? Source::DeviceClass : Source::Guest))
    return failure("heap_class requires a matching live module allocation");
  auto Pointer =
      readKernelWord(CPU, Address, Services.Transferred, "heap_class name");
  if (!Pointer)
    return Pointer.takeError();
  if (!*Pointer || (Removing && *Pointer != Name))
    return failure("heap_class name pointer mismatch");
  auto Text = Services.string(CPU, *Pointer, Label.size() + 1);
  if (!Text)
    return Text.takeError();
  if (*Text != Label)
    return failure("heap_class name mismatch");
  // Only support a zero-initialized class with the named callbacks.
  // Owner, device lists, groups and private state are never invented.
  std::vector<uint8_t> Expected(Bytes);
  write64le(Expected.data(), *Pointer);
  write64le(Expected.data() + releaseOffset(), Release);
  write64le(Expected.data() + releaseOffset() + 8, DevFunction);
  auto Match = Services.matchesInput(CPU, Address, Expected, "heap_class");
  if (!Match)
    return Match.takeError();
  if (!*Match)
    return failure("heap_class fields or callbacks mismatch");
  Name = *Pointer;
  return llvm::Error::success();
}

bool KernelDrivers::hasActiveDevice(const Record &Class) const {
  for (const auto &R : llvm::ArrayRef(Records).take_front(Next))
    if (const auto *D = std::get_if<ClassDevice>(&R.Resource))
      if (R.active() && &Records[D->ClassIndex] == &Class)
        return true;
  return false;
}

llvm::Expected<bool> KernelDrivers::handleClassDevice(
    KernelServices &Services, ExecutionBackend &CPU, const IntegerABI &ABI,
    llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args) {
  if (Name == "device_destroy") {
    for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
      auto *D = std::get_if<ClassDevice>(&R.Resource);
      if (D && R.active() && Args[0] == R.Address &&
          uint32_t(Args[1]) == D->Number) {
        R.Released = ++Releases;
        return true;
      }
    }
    return failure("device_destroy requires an active class and device number");
  }
  if (Next == Records.size())
    return registrationError(Name, "missing class device record");
  auto &R = Records[Next];
  auto *D = std::get_if<ClassDevice>(&R.Resource);
  if (!D)
    return registrationError(Name, "expected device_create record");
  const auto &Class = Records[D->ClassIndex];
  // The entire variadic call uses the stack on i386, including its
  // four fixed arguments. device_destroy uses the ordinary regparm ABI.
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  KernelVarArgs Words(CPU, ABI, (*SP)[0]);
  uint64_t Fixed[4];
  for (auto &Arg : Fixed) {
    auto V = Words();
    if (!V)
      return V.takeError();
    Arg = *V;
  }
  if (!Class.active() || Fixed[0] != Class.Address)
    return registrationError(Name, "inactive or mismatched device class");
  if (Fixed[1] || Fixed[3])
    return registrationError(
        Name, "device_create requires null parent and driver data");
  if (uint32_t(Fixed[2]) != D->Number)
    return registrationError(Name, "class device number mismatch");
  auto Actual = renderNext(Services, CPU, Words);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Symbol)
    return registrationError(Name, "class device name mismatch");
  uint64_t Result = uint64_t(0) - R.Error;
  if (!R.Error) {
    for (const auto &P : llvm::ArrayRef(Records).take_front(Next)) {
      const auto *Other = std::get_if<ClassDevice>(&P.Resource);
      if (Other && P.active() && Other->ClassIndex == D->ClassIndex &&
          (P.Symbol == R.Symbol || Other->Number == D->Number))
        return failure("duplicate live class device name or number");
    }
    if (auto E = checkUnmapped(CPU, D->Handle, "class device"))
      return std::move(E);
    Result = D->Handle;
  }
  if (auto E = CPU.writeRegister(ABI.info().Result,
                                 {Result & ABI.info().wordMax(), 0}))
    return std::move(E);
  R.Address = Class.Address;
  ++Next;
  return true;
}

llvm::Expected<bool> KernelDrivers::handleClass(KernelServices &Services,
                                                ExecutionBackend &CPU,
                                                const IntegerABI &ABI,
                                                llvm::StringRef Name,
                                                llvm::ArrayRef<uint64_t> Args) {
  constexpr auto Source = KernelHeap::Allocator::DeviceClass;
  if (Name == "class_destroy") {
    for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
      auto *C = std::get_if<DeviceClass>(&R.Resource);
      if (!C || !R.active() || R.Address != Args[0])
        continue;
      if (hasActiveDevice(R))
        return failure("class_destroy still has an active device");
      auto Check = [&](unsigned Offset, uint64_t Expected) -> llvm::Error {
        auto Field = readKernelWord(CPU, R.Address + Offset,
                                    Services.Transferred, "device class field");
        if (!Field)
          return Field.takeError();
        if (*Field != Expected)
          return failure("device class identity changed");
        return llvm::Error::success();
      };
      if (auto E = Check(0, C->Name))
        return std::move(E);
      if (auto E = Check(C->releaseOffset(), C->Release))
        return std::move(E);
      if (C->legacy()) {
        if (auto E = Check(8, Owner))
          return std::move(E);
        if (auto E = Check(112, C->Private))
          return std::move(E);
      }
      if (auto E = Services.Heap.release(CPU, R.Address, 0,
                                         Services.Transferred, {}, Source))
        return std::move(E);
      R.Released = ++Releases;
      return true;
    }
    return failure("class_destroy requires an active created class");
  }
  if (Next == Records.size())
    return registrationError(Name, "missing class creation record");
  auto &R = Records[Next];
  auto *C = std::get_if<DeviceClass>(&R.Resource);
  const bool Legacy = Name == "__class_create";
  if (!C || C->legacy() != Legacy ||
      (Legacy && (Args[0] != Owner || !Args[2] || Args[2] >= uint64_t(-4095))))
    return registrationError(
        Name, "class creation order, layout, owner or lock key mismatch");
  const uint64_t NamePointer = Args[Legacy ? 1 : 0];
  auto Actual = Services.string(CPU, NamePointer, R.Symbol.size() + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Symbol)
    return registrationError(Name, "class creation name mismatch");
  uint64_t Result = uint64_t(0) - R.Error;
  if (!R.Error) {
    for (const auto &P : llvm::ArrayRef(Records).take_front(Next)) {
      const auto *Previous = std::get_if<DeviceClass>(&P.Resource);
      if (Previous && P.active() &&
          (P.Symbol == R.Symbol ||
           (C->Private && C->Private == Previous->Private)))
        return failure("duplicate live device class");
    }
    for (auto V : {C->Release, C->Private, C->DeviceKObj})
      if (auto E = checkUnmapped(CPU, V, "device class"))
        return std::move(E);
    auto Storage = Services.Heap.allocate(CPU, C->Bytes, GFPZero,
                                          Services.Transferred, {}, Source);
    if (!Storage)
      return Storage.takeError();
    if (!*Storage)
      return failure("class creation exceeds the declared heap");
    // Keep the name pointer supplied by the guest. The release function and
    // the legacy sysfs objects are opaque identities, never host callbacks.
    uint8_t Data[152] = {};
    write64le(Data, NamePointer);
    write64le(Data + C->releaseOffset(), C->Release);
    if (Legacy) {
      write64le(Data + 8, Owner);
      write64le(Data + 32, C->DeviceKObj);
      write64le(Data + 112, C->Private);
    }
    if (auto E = Services.store(CPU, *Storage,
                                llvm::ArrayRef(Data).take_front(C->Bytes)))
      return std::move(E);
    R.Address = *Storage;
    C->Name = NamePointer;
    Result = *Storage;
  }
  if (Legacy)
    R.LockKey = Args[2];
  if (auto E = CPU.writeRegister(ABI.info().Result, {Result, 0}))
    return std::move(E);
  ++Next;
  return true;
}
} // namespace neverd::emulation::linux_supervisor
