//===- LinuxKernelX86CPU.cpp - Guest x86 CPU ID tables ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match guest x86_cpu_id entries against an explicit boot CPU description.
/// Stable kernels can backport fields independently of the release string.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::emulation::linux_supervisor {
namespace {
namespace j = llvm::json;
using namespace execution_json;
using Layout = KernelX86CPU::IDLayout;
constexpr std::pair<llvm::StringLiteral, Layout> Layouts[] = {
    {"legacy", Layout::Legacy},
    {"flags", Layout::Flags},
    {"typed", Layout::Typed},
    {"platform", Layout::Platform}};
constexpr unsigned MaxEntries = 4096;
} // namespace

llvm::Expected<KernelX86CPU> KernelX86CPU::decode(const j::Value &Input) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("expected an x86_cpu object");
  if (auto E = keys(*O, {"id_layout", "vendor", "family", "model", "stepping",
                         "features", "cpu_type", "hybrid", "platform_id"}))
    return std::move(E);
  KernelX86CPU C;
  auto LayoutName = O->getString("id_layout");
  auto *Entry = llvm::find_if(Layouts, [&](const auto &L) {
    return LayoutName && *LayoutName == L.first;
  });
  if (Entry == std::end(Layouts))
    return failure(
        "x86_cpu.id_layout requires legacy, flags, typed or platform");
  C.Format = Entry->second;
  auto Field = [&](llvm::StringRef Key, unsigned &Result,
                   unsigned Limit = 255) -> llvm::Error {
    auto V = O->getInteger(Key);
    if (!V || *V < 0 || uint64_t(*V) > Limit)
      return failure("missing or invalid x86_cpu." + Key);
    Result = unsigned(*V);
    return llvm::Error::success();
  };
  if (auto E = Field("vendor", C.Vendor))
    return std::move(E);
  if (auto E = Field("family", C.Family))
    return std::move(E);
  if (auto E = Field("model", C.Model))
    return std::move(E);
  if (auto E = Field("stepping", C.Stepping, 15))
    return std::move(E);
  if (C.Format == Layout::Platform) {
    if (auto E = Field("platform_id", C.PlatformID, 7))
      return std::move(E);
  } else if (O->get("platform_id"))
    return failure("x86_cpu.platform_id requires the platform layout");
  if (C.typed()) {
    if (auto E = Field("cpu_type", C.Type))
      return std::move(E);
    auto V = O->getBoolean("hybrid");
    if (!V)
      return failure("x86_cpu.hybrid requires a boolean");
    C.Hybrid = *V;
  } else if (O->get("cpu_type") || O->get("hybrid"))
    return failure("x86_cpu.cpu_type and hybrid require typed or platform");
  const auto *Bits = O->getArray("features");
  if (!Bits || Bits->size() > UINT16_MAX)
    return failure("x86_cpu.features requires an array of CPU feature indices");
  for (const auto &Bit : *Bits) {
    auto N = Bit.getAsInteger();
    if (!N || *N <= 0 || *N > UINT16_MAX ||
        !C.Features.insert(unsigned(*N)).second)
      return failure("x86_cpu.features requires distinct indices in 1..65535");
  }
  return C;
}

j::Object KernelX86CPU::report() const {
  j::Object O{{"vendor", Vendor},
              {"family", Family},
              {"model", Model},
              {"stepping", Stepping}};
  for (auto [Label, Mode] : Layouts)
    if (Format == Mode)
      O["id_layout"] = Label;
  if (typed()) {
    O["cpu_type"] = Type;
    O["hybrid"] = Hybrid;
  }
  if (Format == Layout::Platform)
    O["platform_id"] = PlatformID;
  j::Array Bits;
  for (auto Feature : Features)
    Bits.emplace_back(Feature);
  O["features"] = std::move(Bits);
  return O;
}

llvm::Expected<uint64_t> KernelX86CPU::match(ExecutionBackend &CPU,
                                             uint64_t Address,
                                             uint64_t &Transferred) const {
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const uint64_t Max = I386 ? uint64_t(UINT32_MAX) : UINT64_MAX;
  // kernel_ulong_t driver_data is not dereferenced. Its alignment
  // determines the stride after the optional byte fields.
  const unsigned Stride = I386 ? (typed() ? 20 : 16) : 24;
  for (unsigned I = 0; I < MaxEntries; ++I) {
    if (Address > Max - (Stride - 1))
      return failure("x86 CPU ID table address overflow");
    auto Field = [&](unsigned Offset) {
      return readKernelWord<uint16_t>(CPU, Address + Offset, Transferred,
                                      "x86 CPU ID");
    };
    if (Format != Layout::Legacy) {
      auto Flags = Field(10);
      if (!Flags)
        return Flags.takeError();
      if (!(*Flags & 1))
        return 0;
    }
    uint16_t Fields[5];
    unsigned Offset = 0;
    for (auto &V : Fields) {
      auto F = Field(Offset);
      if (!F)
        return F.takeError();
      V = *F;
      Offset += 2;
    }
    const auto [V, F, M, Steps, Feature] = Fields;
    if (Format == Layout::Legacy && !(V | F | M | Steps | Feature))
      return 0;
    bool Match = (V == UINT16_MAX || V == Vendor) && (!F || F == Family) &&
                 (!M || M == Model) && (!Steps || (Steps & (1u << Stepping))) &&
                 (!Feature || Features.contains(Feature));
    if (Match && Format == Layout::Platform) {
      auto Mask = readKernelWord<uint8_t>(CPU, Address + 12, Transferred,
                                          "x86 CPU platform mask");
      if (!Mask)
        return Mask.takeError();
      Match = !*Mask || (*Mask & (1u << PlatformID));
    }
    if (Match && typed()) {
      auto Desired = readKernelWord<uint8_t>(
          CPU, Address + (Format == Layout::Platform ? 13 : 12), Transferred,
          "x86 CPU type");
      if (!Desired)
        return Desired.takeError();
      // The kernel handles type IDs for Intel (0) and AMD (2).
      Match = !*Desired || Hybrid ||
              ((Vendor == 0 || Vendor == 2) && Type == *Desired);
    }
    if (Match)
      return Address;
    if (Address > Max - Stride)
      return failure("x86 CPU ID table address overflow");
    Address += Stride;
  }
  return failure("x86 CPU ID table entry limit exhausted");
}
} // namespace neverd::emulation::linux_supervisor
