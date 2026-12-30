//===- LinuxKernelIOMappings.cpp - Guest I/O memory snapshots -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match ioremap calls to bounded input snapshots. "physical" is a guest
/// identifier and page offset only. There is no host device or RAM access.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

constexpr uint64_t MaxBytes = 16ULL << 20;
constexpr unsigned MaxRequests = 64;
static_assert(KernelIOMappings::Base + MaxBytes + MaxRequests * 65536 <
              LowModuleBase);

bool withProtection(llvm::StringRef Name) {
  return Name == "ioremap_prot" || Name == "__ioremap_prot";
}

bool mapsIO(llvm::StringRef Name) {
  return Name == "ioremap" || Name == "ioremap_cache" || Name == "ioremap_uc" ||
         Name == "ioremap_wc" || Name == "ioremap_wt" || Name == "ioremap_np" ||
         withProtection(Name);
}
} // namespace

bool KernelIOMappings::handles(llvm::StringRef Name) {
  return Name == "iounmap" || mapsIO(Name);
}

bool KernelIOMappings::contains(uint64_t Address) const {
  return llvm::any_of(Requests, [&](const Request &R) {
    return R.Active && Address >= R.Page && Address - R.Page < R.Storage.size();
  });
}

llvm::Expected<KernelIOMappings> KernelIOMappings::decode(const j::Value &V,
                                                          GuestArchitecture ISA,
                                                          uint32_t Granule) {
  const auto *O = V.getAsObject();
  if (!O)
    return failure("io_mappings requires an object");
  if (auto E = keys(*O, {"address_bits", "requests"}))
    return std::move(E);
  const bool I386 = ISA == GuestArchitecture::X86;
  if (I386 && !O->get("address_bits"))
    return failure(
        "i386 io_mappings requires address_bits for resource_size_t");
  auto Bits = number(O->get("address_bits"), "address_bits", 64);
  if (!Bits)
    return Bits.takeError();
  if (*Bits != 64 && (!I386 || *Bits != 32))
    return failure("invalid io_mappings.address_bits");
  const auto *Requests = O->getArray("requests");
  if (!Requests || Requests->empty() || Requests->size() > MaxRequests)
    return failure("io_mappings requires 1 to 64 requests");

  KernelIOMappings Result;
  Result.AddressBits = *Bits;
  const uint64_t Limit = *Bits == 32 ? UINT32_MAX : UINT64_MAX;
  uint64_t Cursor = Base;
  for (const auto &Item : *Requests) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return failure("expected an I/O mapping request");
    if (auto E =
            keys(*Row, {"op", "physical", "size", "prot", "fail", "bytes_hex"}))
      return std::move(E);
    auto Name = Row->getString("op");
    if (!Name || !mapsIO(*Name) ||
        (*Name == "__ioremap_prot" && ISA != GuestArchitecture::AArch64))
      return failure("unsupported I/O mapping operation");
    auto Physical = number(Row->get("physical"), "physical");
    if (!Physical)
      return Physical.takeError();
    auto Size = number(Row->get("size"), "size");
    if (!Size)
      return Size.takeError();
    if (!*Size || *Size > MaxBytes || *Physical > Limit ||
        *Size - 1 > Limit - *Physical)
      return failure("invalid I/O mapping range");
    Request R{};
    R.Function = Name->str();
    R.Physical = *Physical;
    R.Size = *Size;
    R.Offset = R.Physical % Granule;
    if (withProtection(*Name)) {
      auto Prot = number(Row->get("prot"), "prot");
      if (!Prot)
        return Prot.takeError();
      if (I386 && *Prot > UINT32_MAX)
        return failure("i386 ioremap_prot requires a 32-bit prot argument");
      R.Protection = *Prot;
    } else if (Row->get("prot")) {
      return failure("prot requires ioremap_prot or __ioremap_prot");
    }
    if (Row->get("fail")) {
      if (Row->getBoolean("fail") != true || Row->get("bytes_hex"))
        return failure(
            "failed I/O mapping requires fail=true without bytes_hex");
    } else {
      // Require every byte made visible to the guest, including prefixes
      // and suffixes around an unaligned physical range.
      const uint64_t Length = llvm::alignTo(R.Offset + R.Size, Granule);
      const auto Bytes = Row->getString("bytes_hex");
      if (Length > MaxBytes - Result.Reserved || !Bytes ||
          Bytes->size() != Length * 2 ||
          !llvm::all_of(*Bytes, llvm::isHexDigit))
        return failure("io_mappings.bytes_hex requires complete guest pages "
                       "within 16 MiB");
      R.Page = Cursor;
      auto Data = llvm::fromHex(*Bytes);
      R.Storage.assign(Data.begin(), Data.end());
      Result.Reserved += Length;
      Cursor += Length + Granule;
    }
    Result.Requests.push_back(std::move(R));
  }
  return Result;
}

llvm::Error KernelIOMappings::enter(ExecutionBackend &CPU,
                                    const IntegerABI &ABI, llvm::StringRef Name,
                                    const uint64_t (&Args)[3]) {
  if (Name == "iounmap") {
    for (auto &R : Requests) {
      if (!R.Active || R.address() != Args[0])
        continue;
      if (auto E = CPU.addressSpace()->unmap(R.Page, R.Storage.size()))
        return E;
      R.Active = false;
      ++Released;
      return llvm::Error::success();
    }
    return failure("iounmap requires an active mapping address");
  }
  if (Next == Requests.size())
    return failure("I/O mapping requests exhausted");
  auto &R = Requests[Next];
  const auto &Info = ABI.info();
  // With a 64-bit resource_size_t i386 passes the address in EDX:EAX,
  // the size in ECX and an optional protection word on the stack.
  const bool Split =
      Info.Architecture == GuestArchitecture::X86 && AddressBits == 64;
  const uint64_t Physical = Split ? Args[0] | (Args[1] << 32) : Args[0];
  if (R.Function != Name || R.Physical != Physical ||
      R.Size != Args[Split ? 2 : 1])
    return failure("I/O mapping operation or range mismatch");
  if (R.Protection) {
    uint64_t Value = Args[2];
    if (Split) {
      auto SP = CPU.readRegister(Info.StackPointer);
      if (!SP)
        return SP.takeError();
      auto Prot = ABI.readArgument(CPU, (*SP)[0], 3);
      if (!Prot)
        return Prot.takeError();
      Value = *Prot;
    }
    if (Value != *R.Protection)
      return failure("I/O mapping protection mismatch");
  }

  if (!R.Storage.empty()) {
    const auto Start = R.Physical - R.Offset;
    for (const auto &Other : Requests) {
      if (!Other.Active)
        continue;
      const auto Old = Other.Physical - Other.Offset;
      if (Start >= Old ? Start - Old < Other.Storage.size()
                       : Old - Start < R.Storage.size())
        return failure("simultaneous I/O mappings overlap physical pages");
    }
    const InitializedMapping Mapping{R.Page, Read, R.Storage};
    auto Transaction = CPU.addressSpace()->prepareMappings(Mapping);
    if (!Transaction)
      return Transaction.takeError();
    if (auto E = (*Transaction)->commit())
      return E;
    R.Active = true;
  }
  if (auto E = CPU.writeRegister(Info.Result, {R.address(), 0}))
    return E;
  ++Next;
  return llvm::Error::success();
}

j::Object KernelIOMappings::report() const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  j::Array Records;
  size_t Active = 0;
  for (size_t I = 0; I < Requests.size(); ++I) {
    const auto &R = Requests[I];
    const char *Status = I >= Next           ? "pending"
                         : R.Storage.empty() ? "failed"
                         : R.Active          ? "active"
                                             : "released";
    Active += R.Active;
    j::Object O{{"op", R.Function},
                {"physical", Hex(R.Physical)},
                {"size", Hex(R.Size)},
                {"status", Status},
                {"mapped_bytes", Hex(R.Storage.size())}};
    if (I < Next)
      O["address"] = Hex(R.address());
    if (R.Protection)
      O["prot"] = Hex(*R.Protection);
    Records.push_back(std::move(O));
  }
  return j::Object{
      {"address_bits", AddressBits},     {"consumed", Hex(Next)},
      {"reserved_bytes", Hex(Reserved)}, {"active", Hex(Active)},
      {"released", Hex(Released)},       {"records", std::move(Records)}};
}

} // namespace neverd::emulation::linux_supervisor
