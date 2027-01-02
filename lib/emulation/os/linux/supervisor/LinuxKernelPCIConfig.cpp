//===- LinuxKernelPCIConfig.cpp - PCI configuration observations ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Ordered driver calls on opaque guest device and bus identities. No host
/// configuration space is accessed.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
bool PCIConfigTransaction::isLookup(llvm::StringRef Name) {
  return Name == "pci_find_capability" || Name == "pci_find_next_capability" ||
         Name == "pci_bus_find_capability" ||
         Name == "pci_find_ext_capability" ||
         Name == "pci_find_next_ext_capability";
}

namespace {
using namespace execution_json;
namespace j = llvm::json;
constexpr uint8_t BadRegister = 0x87;

uint32_t mask(unsigned Width) { return UINT32_MAX >> (32 - 8 * Width); }

llvm::Error decodeDevFn(const j::Object &O, PCIConfigTransaction &T) {
  auto DevFn = number(O.get("devfn"), "devfn");
  if (!DevFn)
    return DevFn.takeError();
  if (*DevFn > UINT8_MAX)
    return failure("invalid PCI devfn");
  T.DevFn = uint8_t(*DevFn);
  return llvm::Error::success();
}

llvm::Error decodeLookup(const j::Object &O, PCIConfigTransaction &T,
                         uint64_t Max) {
  const llvm::StringRef Name = T.Function;
  const bool Bus = Name == "pci_bus_find_capability";
  const bool Next = Name.starts_with("pci_find_next_");
  const bool Extended = Name.ends_with("_ext_capability");
  if (Bus) {
    if (auto E = keys(O, {"op", "bus", "devfn", "cap", "value"}))
      return E;
    if (auto E = decodeDevFn(O, T))
      return E;
  } else if (auto E = keys(O, {"op", "device", "cap", "start", "value"}))
    return E;
  if (auto E = positive(O, Bus ? "bus" : "device", T.Target, Max))
    return E;
  auto ID = number(O.get("cap"), "cap");
  if (!ID)
    return ID.takeError();
  if (*ID > (Extended ? UINT16_MAX : UINT8_MAX))
    return failure("invalid PCI capability ID");
  T.Capability = uint16_t(*ID);
  auto Position = [Extended](uint64_t V) {
    return V % 4 == 0 && (Extended ? V >= 256 && V < 4096 : V >= 64 && V < 256);
  };
  if (Next) {
    auto Start = number(O.get("start"), "start");
    if (!Start)
      return Start.takeError();
    if (!Position(*Start) && !(Extended && !*Start))
      return failure("invalid PCI capability start");
    T.Offset = uint16_t(*Start);
  } else if (O.get("start"))
    return failure("unexpected PCI capability start");
  auto Result = number(O.get("value"), "value");
  if (!Result)
    return Result.takeError();
  if (*Result && (!Position(*Result) || *Result == T.Offset))
    return failure("invalid PCI capability position");
  T.Value = uint32_t(*Result);
  return llvm::Error::success();
}

llvm::Error decode(const j::Object &O, PCIConfigTransaction &T, uint64_t Max) {
  auto Function = text(O, "op", 48);
  if (!Function)
    return Function.takeError();
  T.Function = std::move(*Function);
  llvm::StringRef Op = T.Function;
  if (PCIConfigTransaction::isLookup(Op))
    return decodeLookup(O, T, Max);
  if (!Op.consume_front("pci_"))
    return failure("unsupported PCI configuration operation");
  const bool Bus = Op.consume_front("bus_");
  T.IsWrite = Op.consume_front("write_config_");
  if (!T.IsWrite && !Op.consume_front("read_config_"))
    return failure("unsupported PCI configuration operation");
  T.Width = llvm::StringSwitch<unsigned>(Op)
                .Case("byte", 1)
                .Case("word", 2)
                .Case("dword", 4)
                .Default(0);
  if (!T.Width)
    return failure("unsupported PCI configuration width");

  if (Bus) {
    if (auto E = keys(O, {"op", "bus", "devfn", "offset", "status", "value"}))
      return E;
    if (auto E = decodeDevFn(O, T))
      return E;
  } else if (auto E = keys(O, {"op", "device", "offset", "status", "value"}))
    return E;
  if (auto E = positive(O, Bus ? "bus" : "device", T.Target, Max))
    return E;
  auto Offset = number(O.get("offset"), "offset");
  if (!Offset)
    return Offset.takeError();
  if (*Offset >= 4096)
    return failure("invalid PCI configuration offset");
  T.Offset = uint16_t(*Offset);
  auto Status = number(O.get("status"), "status");
  if (!Status)
    return Status.takeError();
  switch (*Status) {
  case 0:
  case 0x81:
  case 0x83:
  case 0x86:
  case BadRegister:
  case 0x88:
  case 0x89:
    T.Status = uint8_t(*Status);
    break;
  default:
    return failure("invalid PCI BIOS status");
  }

  // The alignment check precedes bus access and leaves the output alone.
  if (T.Offset % T.Width) {
    if (T.Status != BadRegister)
      return failure(
          "unaligned PCI access requires PCIBIOS_BAD_REGISTER_NUMBER");
    if (!T.IsWrite) {
      if (O.get("value"))
        return failure("unaligned PCI read cannot return a value");
      return llvm::Error::success();
    }
  }
  // Current Linux fills failed reads with ones. Older bus implementations
  // can supply different observed data, including zero.
  if (!T.IsWrite && T.Status && !O.get("value")) {
    T.Value = mask(T.Width);
    return llvm::Error::success();
  }
  auto Value = number(O.get("value"), "value");
  if (!Value)
    return Value.takeError();
  if (*Value > mask(T.Width))
    return failure("PCI configuration value exceeds access width");
  T.Value = uint32_t(*Value);
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::vector<PCIConfigTransaction>>
decodePCIConfig(const j::Value &Input, bool I386) {
  const auto *Items = Input.getAsArray();
  if (!Items || Items->empty() || Items->size() > 4096)
    return failure("pci_config requires 1 to 4096 transactions");
  std::vector<PCIConfigTransaction> Result;
  Result.reserve(Items->size());
  for (const auto &Item : *Items) {
    const auto *O = Item.getAsObject();
    if (!O)
      return failure("PCI configuration transaction requires an object");
    if (auto E = decode(*O, Result.emplace_back(),
                        (I386 ? UINT32_MAX : UINT64_MAX) - 4095))
      return std::move(E);
  }
  return Result;
}

llvm::Expected<uint64_t>
KernelServices::pciConfigCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                              llvm::StringRef Name,
                              llvm::ArrayRef<uint64_t> Args) {
  if (NextPCIConfig >= PCIConfig.size())
    return failure("PCI configuration observations exhausted");
  const auto &T = PCIConfig[NextPCIConfig];
  if (Name != T.Function || Args[0] != T.Target)
    return failure("PCI configuration operation or target mismatch");
  if (T.DevFn && uint32_t(Args[1]) != *T.DevFn)
    return failure("PCI devfn mismatch");
  if (T.Capability) {
    const bool Next = Name.starts_with("pci_find_next_");
    if (Next) {
      const uint32_t Start = Name.ends_with("_ext_capability")
                                 ? uint16_t(Args[1])
                                 : uint8_t(Args[1]);
      if (Start != T.Offset)
        return failure("PCI capability start mismatch");
    }
    if (uint32_t(Args[Next || T.DevFn ? 2 : 1]) != *T.Capability)
      return failure("PCI capability ID mismatch");
    ++NextPCIConfig;
    ++PCILookups;
    return *T.Value;
  }
  if (uint32_t(Args[T.DevFn ? 2 : 1]) != T.Offset)
    return failure("PCI configuration offset mismatch");

  uint64_t Operand = Args[2];
  if (T.DevFn) {
    auto SP = CPU.readRegister(ABI.info().StackPointer);
    if (!SP)
      return SP.takeError();
    auto Last = ABI.readArgument(CPU, (*SP)[0], 3);
    if (!Last)
      return Last.takeError();
    Operand = *Last;
  }
  if (T.IsWrite) {
    if ((Operand & mask(T.Width)) != *T.Value)
      return failure("PCI configuration write mismatch");
  } else if (T.Value) {
    uint8_t Bytes[4];
    llvm::support::endian::write32le(Bytes, *T.Value);
    if (auto E = store(CPU, Operand, llvm::ArrayRef(Bytes).take_front(T.Width)))
      return std::move(E);
  }
  ++NextPCIConfig;
  PCIReads += !T.IsWrite;
  PCIErrors += T.Status != 0;
  return T.Status;
}
} // namespace neverd::emulation::linux_supervisor
