//===- LinuxKernelPCIDevice.cpp - Guest PCI enable and master state
//--------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep imported helpers and inline pci_is_enabled() on the same guest object.
/// Hardware initialization results are explicit observations.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
using namespace llvm::support::endian;
namespace j = llvm::json;

bool isEnable(llvm::StringRef Name) {
  return Name == "pci_enable_device" || Name == "pci_enable_device_mem";
}

llvm::Error decodeCall(const j::Object &O, KernelPCIDevice::Transaction &T,
                       uint64_t Limit) {
  if (auto E = keys(O, {"op", "device", "count", "errno"}))
    return E;
  auto Op = text(O, "op", 48);
  if (!Op)
    return Op.takeError();
  T.Function = std::move(*Op);
  if (!KernelPCIDevice::handles(T.Function))
    return failure("unsupported PCI device operation");
  if (auto E = positive(O, "device", T.Device, Limit))
    return E;
  if (T.Device % 4)
    return failure("unaligned PCI device");
  if (auto *V = O.get("count")) {
    auto Count = number(V, "count");
    if (!Count)
      return Count.takeError();
    if (*Count > INT32_MAX)
      return failure("invalid PCI enable count");
    T.ExpectedCount = uint32_t(*Count);
  }
  if (O.get("errno")) {
    auto Err = number(O.get("errno"), "errno");
    if (!Err)
      return Err.takeError();
    if (!isEnable(T.Function) || !*Err || *Err > 4095 ||
        T.ExpectedCount.value_or(0))
      return failure("PCI errno requires a first enable and a positive error");
    T.Error = uint32_t(*Err);
  }
  return llvm::Error::success();
}
} // namespace

bool KernelPCIDevice::handles(llvm::StringRef Name) {
  return isEnable(Name) || Name == "pci_disable_device" ||
         Name == "pci_set_master" || Name == "pci_clear_master";
}

llvm::Expected<KernelPCIDevice> decodePCIDevice(const j::Value &Input,
                                                bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("pci_device requires an object");
  if (auto E = keys(*O, {"layout", "transactions"}))
    return std::move(E);
  const auto *L = O->getObject("layout");
  if (!L)
    return failure("pci_device requires a pci_dev layout");
  if (auto E = keys(*L, {"enable_cnt", "is_busmaster_bit"}))
    return std::move(E);
  auto Offset = number(L->get("enable_cnt"), "enable_cnt");
  if (!Offset)
    return Offset.takeError();
  auto Bit = number(L->get("is_busmaster_bit"), "is_busmaster_bit");
  if (!Bit)
    return Bit.takeError();
  if (*Offset > 65532 || *Offset % 4 || *Bit >= 65536 * 8 ||
      *Bit / 32 == *Offset / 4)
    return failure("invalid or overlapping PCI device fields");
  const auto *Rows = O->getArray("transactions");
  if (!Rows || Rows->empty() || Rows->size() > 4096)
    return failure("pci_device requires 1 to 4096 transactions");
  KernelPCIDevice Result;
  Result.EnableCount = uint32_t(*Offset);
  Result.MasterBit = uint32_t(*Bit);
  const uint64_t Limit =
      (I386 ? UINT32_MAX : UINT64_MAX) - 4095 - std::max(*Offset + 3, *Bit / 8);
  for (const auto &Item : *Rows) {
    const auto *Row = Item.getAsObject();
    if (!Row)
      return failure("PCI device transaction requires an object");
    if (auto E = decodeCall(*Row, Result.Transactions.emplace_back(), Limit))
      return std::move(E);
  }
  return Result;
}

llvm::Error KernelServices::pciDeviceCall(ExecutionBackend &CPU,
                                          const IntegerABI &ABI,
                                          llvm::StringRef Name,
                                          uint64_t Device) {
  auto &State = PCIDevice;
  if (State.Next == State.Transactions.size())
    return failure("PCI device transactions exhausted");
  const auto &T = State.Transactions[State.Next];
  if (Name != T.Function || Device != T.Device)
    return failure("PCI device operation or target mismatch");

  uint8_t CountBytes[4], Master;
  const uint64_t CountAddress = Device + State.EnableCount;
  const uint64_t MasterAddress = Device + State.MasterBit / 8;
  auto Load = [&](uint64_t Address,
                  llvm::MutableArrayRef<uint8_t> Bytes) -> llvm::Error {
    if (Bytes.size() >
        limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    auto OK = CPU.canAccess(Address, Bytes.size(), Read);
    if (!OK)
      return OK.takeError();
    if (!*OK)
      return failure("PCI device field is not readable");
    if (auto E = CPU.read(Address, Bytes))
      return E;
    Transferred += Bytes.size();
    return llvm::Error::success();
  };
  if (auto E = Load(CountAddress, CountBytes))
    return E;
  const uint32_t Before = read32le(CountBytes);
  if (Before > INT32_MAX || (T.ExpectedCount && *T.ExpectedCount != Before))
    return failure("invalid or unexpected PCI enable count");
  const bool Enable = isEnable(Name);
  uint32_t After = Before;
  std::optional<bool> SetMaster;
  if (Enable) {
    if (Before == INT32_MAX)
      return failure("PCI enable count overflow");
    // A repeated enable takes a reference without touching hardware.
    if (T.Error && Before)
      return failure("repeated PCI enable cannot fail");
    if (!T.Error)
      ++After;
  } else if (Name == "pci_disable_device") {
    if (!Before)
      return failure("unbalanced PCI disable");
    if (!--After)
      SetMaster = false;
  } else {
    SetMaster = Name == "pci_set_master";
  }

  llvm::SmallVector<BackingPatch, 2> Updates;
  if (After != Before) {
    write32le(CountBytes, After);
    Updates.push_back({CountAddress, CountBytes});
  }
  if (SetMaster) {
    if (auto E = Load(MasterAddress, {&Master, 1}))
      return E;
    const auto Mask = uint8_t(1u << (State.MasterBit % 8));
    Master = *SetMaster ? Master | Mask : Master & ~Mask;
    Updates.push_back({MasterAddress, {&Master, 1}});
  }
  if (auto E = storePatches(CPU, Updates))
    return E;
  if (Enable)
    if (auto E = CPU.writeRegister(
            ABI.info().Result,
            {(uint64_t(0) - T.Error) & ABI.info().wordMax(), 0}))
      return E;
  ++State.Next;
  State.Errors += T.Error != 0;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
