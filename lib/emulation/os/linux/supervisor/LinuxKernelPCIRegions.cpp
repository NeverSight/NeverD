//===- LinuxKernelPCIRegions.cpp - Guest PCI BAR reservations -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Track standard BAR ownership per guest endpoint. Preflight a multi-BAR
/// request so a conflict leaves no partially claimed resources.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
constexpr unsigned Standard = 0x3f;
constexpr unsigned IOResource = 0x100;
constexpr unsigned MemoryResource = 0x200;

bool single(llvm::StringRef Name) {
  return Name == "pci_request_region" || Name == "pci_release_region";
}
} // namespace

bool KernelPCIRegions::handles(llvm::StringRef Name) {
  return single(Name) || Name == "pci_select_bars" ||
         Name == "pci_request_regions" ||
         Name == "pci_request_regions_exclusive" ||
         Name == "pci_request_selected_regions" ||
         Name == "pci_request_selected_regions_exclusive" ||
         Name == "pci_release_regions" ||
         Name == "pci_release_selected_regions";
}

llvm::Expected<KernelPCIRegions> KernelPCIRegions::decode(const j::Value &Input,
                                                          bool I386) {
  const auto *Rows = Input.getAsArray();
  if (!Rows || Rows->empty() || Rows->size() > 64)
    return failure("pci_regions requires 1 to 64 devices");
  KernelPCIRegions Result;
  for (const auto &Item : *Rows) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return failure("expected a PCI region device");
    if (auto E = keys(*Row, {"device", "memory", "io", "busy"}))
      return std::move(E);
    uint64_t Address;
    if (auto E = positive(*Row, "device", Address,
                          (I386 ? UINT32_MAX : UINT64_MAX) - 4095))
      return std::move(E);
    if (!Row->get("memory") && !Row->get("io"))
      return failure("pci_regions requires an explicit BAR mask");
    auto [It, New] = Result.Devices.try_emplace(Address);
    if (!New)
      return failure("duplicate PCI region device");
    auto &D = It->second;
    auto Mask = [&](llvm::StringRef Key, uint8_t &Value) -> llvm::Error {
      auto N = number(Row->get(Key), Key, 0);
      if (!N)
        return N.takeError();
      if (*N > Standard)
        return failure("expected a six-bit PCI BAR mask");
      Value = uint8_t(*N);
      return llvm::Error::success();
    };
    if (auto E = Mask("memory", D.Memory))
      return std::move(E);
    if (auto E = Mask("io", D.IO))
      return std::move(E);
    if (auto E = Mask("busy", D.Busy))
      return std::move(E);
    if ((D.Memory & D.IO) || (D.Busy & ~(D.Memory | D.IO)))
      return failure("inconsistent PCI BAR masks");
  }
  return Result;
}

llvm::Error KernelPCIRegions::enter(ExecutionBackend &CPU,
                                    const IntegerABI &ABI, llvm::StringRef Name,
                                    llvm::ArrayRef<uint64_t> Args) {
  auto It = Devices.find(Args[0]);
  if (It == Devices.end())
    return failure("undeclared PCI region device");
  auto &D = It->second;
  auto Return = [&](uint64_t Value) {
    return CPU.writeRegister(ABI.info().Result,
                             {Value & ABI.info().wordMax(), 0});
  };
  if (Name == "pci_select_bars") {
    const uint64_t Flags = Args[1];
    if (Flags & ~uint64_t(IOResource | MemoryResource))
      return failure("unsupported PCI resource flags");
    return Return(((Flags & IOResource) ? D.IO : 0) |
                  ((Flags & MemoryResource) ? D.Memory : 0));
  }
  unsigned Mask = Standard;
  if (single(Name)) {
    const uint32_t Index = uint32_t(Args[1]);
    if (Index >= 6)
      return failure("expected a standard PCI BAR");
    Mask = 1u << Index;
  } else if (Name.contains("_selected_")) {
    // Linux loops over normal BARs only, including for a caller's ~0 mask.
    Mask = uint32_t(Args[1]) & Standard;
  }
  Mask &= D.IO | D.Memory;
  if (Name.starts_with("pci_release_")) {
    if (Mask & ~D.Owned)
      return failure("PCI region release requires a live reservation");
    D.Owned &= ~Mask;
    D.Exclusive &= ~Mask;
    ++Releases;
    return llvm::Error::success();
  }
  const bool Busy = Mask & (D.Owned | D.Busy);
  if (auto E = Return(Busy ? uint64_t(0) - 16 : 0))
    return E;
  ++Requests;
  if (Busy) {
    ++Conflicts;
    return llvm::Error::success();
  }
  D.Owned |= Mask;
  if (Name.ends_with("_exclusive"))
    D.Exclusive |= Mask & D.Memory;
  return llvm::Error::success();
}

j::Object KernelPCIRegions::report() const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  j::Array Rows;
  for (const auto &[Address, D] : Devices)
    Rows.push_back(j::Object{{"device", Hex(Address)},
                             {"memory", Hex(D.Memory)},
                             {"io", Hex(D.IO)},
                             {"busy", Hex(D.Busy)},
                             {"owned", Hex(D.Owned)},
                             {"exclusive", Hex(D.Exclusive)}});
  return j::Object{{"requests", Hex(Requests)},
                   {"releases", Hex(Releases)},
                   {"conflicts", Hex(Conflicts)},
                   {"devices", std::move(Rows)}};
}
} // namespace neverd::emulation::linux_supervisor
