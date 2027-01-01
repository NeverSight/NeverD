//===- LinuxKernelIORegions.cpp - Guest I/O port reservations ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Track request_region and request_muxed_region on a declared ioport_resource.
/// The returned resource is an opaque guest handle, never host memory.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
constexpr uint32_t Muxed = 0x00400000; // IORESOURCE_MUXED
} // namespace

llvm::Error KernelDrivers::decodeIORegion(const llvm::json::Object &O) {
  if (auto E = keys(O, {"io_region", "start", "length", "flags", "region",
                        "address_bits"}))
    return E;
  auto Name = text(O, "io_region", MaxNameBytes);
  if (!Name)
    return Name.takeError();
  auto Start = number(O.get("start"), "start");
  if (!Start)
    return Start.takeError();
  auto Length = number(O.get("length"), "length");
  if (!Length)
    return Length.takeError();
  auto Flags = number(O.get("flags"), "flags");
  if (!Flags)
    return Flags.takeError();
  auto Handle = number(O.get("region"), "region");
  if (!Handle)
    return Handle.takeError();
  if (!*Length || *Start >= 65536 || *Length > 65536 - *Start ||
      (*Flags != 0 && *Flags != Muxed))
    return failure("invalid io_region range or flags");
  if (auto E = checkHandle(*Handle, "io_region"))
    return E;
  if (*Handle >= CacheHandleBase && *Handle - CacheHandleBase < PageSize)
    return failure("io_region handle aliases cache handles");
  if (O.get("address_bits")) {
    auto Bits = number(O.get("address_bits"), "address_bits");
    if (!Bits)
      return Bits.takeError();
    if ((*Bits != 32 && *Bits != 64) || (RegionBits && *Bits != RegionBits))
      return failure("inconsistent io_region address_bits");
    RegionBits = unsigned(*Bits);
  }
  Record R;
  R.Kind = "io_region";
  R.Symbol = std::move(*Name);
  R.Resource =
      IORegion{*Handle, uint32_t(*Start), uint32_t(*Length), uint32_t(*Flags)};
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

llvm::Error KernelDrivers::bindIORegions(const KernelLayout &Layout, bool I386,
                                         unsigned MappingBits) {
  if (!llvm::any_of(Records, [](const Record &R) {
        return std::holds_alternative<IORegion>(R.Resource);
      }))
    return llvm::Error::success();
  const auto Root = Layout.DeclaredImports.find("ioport_resource");
  if (Root == Layout.DeclaredImports.end() ||
      Root->second.Kind != ImportKind::Opaque)
    return failure("io_region requires an opaque ioport_resource import");
  PortRoot = Root->second.Address;
  if (!RegionBits)
    RegionBits = I386 ? MappingBits : 64;
  if (!RegionBits || (!I386 && RegionBits != 64) ||
      (MappingBits && MappingBits != RegionBits))
    return failure("io_region requires matching resource_size_t address_bits");
  for (auto &R : Records)
    if (auto *Region = std::get_if<IORegion>(&R.Resource)) {
      if (Region->Handle == PortRoot)
        return failure("io_region aliases ioport_resource");
      Region->Bits = RegionBits;
    }
  return llvm::Error::success();
}

llvm::Expected<bool>
KernelDrivers::handleIORegion(KernelServices &Services, ExecutionBackend &CPU,
                              const IntegerABI &ABI, llvm::StringRef Name,
                              llvm::ArrayRef<uint64_t> Args) {
  if (!PortRoot || Args[0] != PortRoot)
    return failure("I/O region parent does not match ioport_resource");
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  const auto Word = [&](unsigned I) {
    return ABI.readArgument(CPU, (*SP)[0], I);
  };
  uint64_t Start = Args[1], Length = Args[2];
  const bool Wide =
      CPU.architecture() == GuestArchitecture::X86 && RegionBits == 64;
  if (Wide) {
    // The parent consumes EAX. The start address uses ECX:EDX, followed
    // by both length words on the stack.
    Start |= Args[2] << 32;
    auto Low = Word(3);
    if (!Low)
      return Low.takeError();
    auto High = Word(4);
    if (!High)
      return High.takeError();
    Length = *Low | (*High << 32);
  }
  auto Live = llvm::MutableArrayRef(Records).take_front(Next);
  const bool Release = Name == "__release_region";
  if (Release) {
    for (auto &R : Live) {
      const auto *A = std::get_if<IORegion>(&R.Resource);
      if (!A || !R.active() || A->Start != Start || A->Length != Length)
        continue;
      R.Released = ++Releases;
      return true;
    }
    return failure("no matching active I/O region");
  }
  if (Next == Records.size())
    return failure("I/O region requests exhausted");
  const auto &R = Records[Next];
  const auto *A = std::get_if<IORegion>(&R.Resource);
  if (!A || A->Start != Start || A->Length != Length)
    return failure("I/O region range or order mismatch");
  auto Pointer = Word(Wide ? 5 : 3);
  if (!Pointer)
    return Pointer.takeError();
  auto Flags = Word(Wide ? 6 : 4);
  if (!Flags)
    return Flags.takeError();
  auto Actual = Services.string(CPU, *Pointer, MaxNameBytes + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != R.Symbol || uint32_t(*Flags) != A->Flags)
    return failure("I/O region name or flags mismatch");
  if (A->Handle) {
    if (auto E = checkUnmapped(CPU, A->Handle, "io_region"))
      return std::move(E);
    for (const auto &Other : Live) {
      const auto *B = std::get_if<IORegion>(&Other.Resource);
      if (B && Other.active() && Start < B->Start + B->Length &&
          B->Start < Start + Length)
        return failure("overlapping active I/O regions");
    }
  }
  if (auto E = CPU.writeRegister(ABI.info().Result, {A->Handle, 0}))
    return std::move(E);
  ++Next;
  return true;
}

} // namespace neverd::emulation::linux_supervisor
