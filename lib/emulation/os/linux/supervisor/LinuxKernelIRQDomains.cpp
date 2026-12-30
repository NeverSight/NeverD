//===- LinuxKernelIRQDomains.cpp - Guest IRQ domain ownership ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Named firmware nodes and empty ACPI IRQ domain hierarchies. Neither
/// handle is mapped. This model never allocates an interrupt or enters a
/// controller callback. A live domain retains its guest private allocation.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

namespace neverd::emulation::linux_supervisor {
using namespace execution_json;

bool KernelDrivers::irqDomainHelper(llvm::StringRef Name) {
  return Name == "__irq_domain_alloc_fwnode" ||
         Name == "irq_domain_free_fwnode" ||
         Name == "acpi_irq_create_hierarchy" || Name == "irq_domain_remove";
}

llvm::Error KernelDrivers::decodeIRQ(const llvm::json::Object &O) {
  const bool Domain = O.get("acpi_irq_domain") != nullptr;
  Record R;
  R.Kind = Domain ? "acpi_irq_domain" : "irq_fwnode";
  if (Domain) {
    if (auto E = keys(O, {"acpi_irq_domain", "node", "domain", "size",
                          "host_size", "alloc", "free", "activate"}))
      return E;
  } else if (auto E = keys(O, {"irq_fwnode", "node"}))
    return E;
  auto Name = text(O, R.Kind, MaxNameBytes);
  if (!Name)
    return Name.takeError();
  auto Node = number(O.get("node"), "node");
  if (!Node)
    return Node.takeError();
  R.Symbol = std::move(*Name);
  IRQController Controller;
  Controller.Handle = *Node;
  if (Domain) {
    if (!*Node || !llvm::any_of(Records, [&](const auto &Prior) {
          return Prior.Kind == "irq_fwnode" && Prior.handle() == *Node;
        }))
      return failure("IRQ hierarchy needs an earlier nonnull irq_fwnode");
    Controller.Node = *Node;
    auto Handle = number(O.get("domain"), "domain");
    if (!Handle)
      return Handle.takeError();
    Controller.Handle = *Handle;
    auto Size = number(O.get("size"), "size");
    if (!Size)
      return Size.takeError();
    auto Host = number(O.get("host_size"), "host_size");
    if (!Host)
      return Host.takeError();
    if (!*Size || *Size > UINT32_MAX || !*Host || *Host > UINT32_MAX)
      return failure("expected nonzero IRQ domain size and host_size");
    Controller.Count = uint32_t(*Size);
    Controller.HostSize = uint32_t(*Host);
    for (auto [I, M] : llvm::enumerate(Controller.Methods)) {
      auto Symbol = text(O, IRQController::Names[I], MaxNameBytes);
      if (!Symbol)
        return Symbol.takeError();
      M.Symbol = std::move(*Symbol);
    }
  }
  if (auto E = checkHandle(Controller.Handle, R.Kind))
    return E;
  if (Controller.Handle >= CacheHandleBase &&
      Controller.Handle - CacheHandleBase < PageSize)
    return failure("IRQ handle aliases kmalloc_caches");
  R.Resource = std::move(Controller);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

llvm::Expected<bool> KernelDrivers::handleIRQ(KernelServices &Services,
                                              ExecutionBackend &CPU,
                                              const IntegerABI &ABI,
                                              llvm::StringRef Name,
                                              llvm::ArrayRef<uint64_t> Args) {
  auto Live = llvm::MutableArrayRef(Records).take_front(Next);
  auto Find = [&](uint64_t Handle, bool Domain) -> Record * {
    for (auto &R : Live)
      if (auto *I = std::get_if<IRQController>(&R.Resource);
          I && R.active() && I->Handle == Handle && I->isDomain() == Domain)
        return &R;
    return nullptr;
  };
  if (Name == "irq_domain_remove" || Name == "irq_domain_free_fwnode") {
    const bool Remove = Name == "irq_domain_remove";
    auto *R = Find(Args[0], Remove);
    if (!R)
      return failure("no matching active IRQ resource for " + Name);
    if (Remove) {
      auto Host = std::get<IRQController>(R->Resource).Host;
      auto A = Services.Heap.Live.find(Host);
      if (A == Services.Heap.Live.end() ||
          A->second.Source != KernelHeap::Allocator::IRQDomain)
        return failure("lost IRQ domain private data");
      A->second.Source = KernelHeap::Allocator::Guest;
    } else {
      for (const auto &Other : Live)
        if (auto *I = std::get_if<IRQController>(&Other.Resource);
            I && Other.active() && I->Node == Args[0])
          return failure("irq_fwnode is still in use");
    }
    R->Released = ++Releases;
    return true;
  }

  if (Next == Records.size())
    return registrationError(Name,
                             "driver registration observations exhausted");
  Record &R = Records[Next];
  auto *I = std::get_if<IRQController>(&R.Resource);
  if (!I || I->isDomain() != (Name == "acpi_irq_create_hierarchy"))
    return registrationError(Name, "unexpected IRQ registration order");
  if (auto E = checkUnmapped(CPU, I->Handle, R.Kind))
    return std::move(E);
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  auto Fourth = ABI.readArgument(CPU, (*SP)[0], 3);
  if (!Fourth)
    return Fourth.takeError();
  uint64_t Data = 0;
  if (!I->isDomain()) {
    // IRQCHIP_FWNODE_NAMED, no numeric suffix and no physical address.
    if (uint32_t(Args[0]) != 1 || uint32_t(Args[1]) || *Fourth)
      return registrationError(Name, "expected a named irq_fwnode");
    auto Label = Services.string(CPU, Args[2], MaxNameBytes + 1);
    if (!Label)
      return Label.takeError();
    if (*Label != R.Symbol)
      return registrationError(Name, "irq_fwnode name mismatch");
  } else {
    if (uint32_t(Args[0]) || uint32_t(Args[1]) != I->Count ||
        Args[2] != I->Node || !Find(Args[2], false) || *Fourth != R.Address)
      return registrationError(
          Name, "ACPI hierarchy flags, size, node or ops mismatch");
    auto Host = ABI.readArgument(CPU, (*SP)[0], 4);
    if (!Host)
      return Host.takeError();
    auto A = Services.Heap.Live.find(*Host);
    if (A == Services.Heap.Live.end() || A->second.Requested != I->HostSize ||
        A->second.Source != KernelHeap::Allocator::Guest || A->second.Device)
      return registrationError(
          Name, "expected live IRQ private data of the declared size");
    Data = *Host;
    // The ten- or eleven-pointer irq_domain_ops layout has alloc, free
    // and activate at indices 5..7. Reject additional callbacks here.
    unsigned W = CPU.architecture() == GuestArchitecture::X86 ? 4 : 8;
    for (unsigned J = 0; J < R.Size / W; ++J) {
      auto Entry = readKernelPointer(CPU, R.Address + J * W,
                                     Services.Transferred, "irq_domain_ops");
      if (!Entry)
        return Entry.takeError();
      if (*Entry != (J >= 5 && J <= 7 ? I->Methods[J - 5].Address : 0))
        return registrationError(Name, "irq_domain_ops callback mismatch");
    }
  }
  if (auto E = CPU.writeRegister(ABI.info().Result, {I->Handle, 0}))
    return std::move(E);
  I->Host = Data;
  if (Data && I->Handle)
    Services.Heap.Live.find(Data)->second.Source =
        KernelHeap::Allocator::IRQDomain;
  ++Next;
  return true;
}
} // namespace neverd::emulation::linux_supervisor
