//===- LinuxKernelX86Instructions.cpp - Guest x86 supervisor inputs ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match only the guest's declared CPUID leaves. Native instructions and
/// indirect pv_ops calls cannot query the machine running the emulator.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelImports.h"
#include "LinuxKernelReader.h"

#include "neverd/decode/X86/X86PortEncoding.h"
#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;

// Also identify noncanonical prefixes in 32-bit software execution. Never
// forward an unmodeled port operation to the CPU's default device behavior.
bool prefix(uint8_t B, bool LongMode) {
  return B == 0x66 || B == 0x67 || B == 0xf0 || B == 0xf2 || B == 0xf3 ||
         B == 0x26 || B == 0x2e || B == 0x36 || B == 0x3e || B == 0x64 ||
         B == 0x65 || (LongMode && (B & 0xf0) == 0x40);
}
} // namespace

llvm::Expected<std::optional<KernelX86Instruction>>
KernelX86Instruction::inspect(ExecutionBackend &CPU, uint64_t PC,
                              uint32_t Size) {
  uint8_t Bytes[15];
  if (!Size || Size > sizeof(Bytes))
    return std::nullopt;
  if (auto E = CPU.fetch(PC, llvm::MutableArrayRef(Bytes).take_front(Size)))
    return std::move(E);
  const bool LongMode = CPU.architecture() == GuestArchitecture::X64;
  unsigned P = 0;
  while (P != Size && prefix(Bytes[P], LongMode))
    ++P;
  if (P == Size)
    return std::nullopt;
  if (P + 2 == Size && Bytes[P] == 0x0f && Bytes[P + 1] == 0xa2) {
    if (P)
      return failure("unsupported prefix on x86 kernel CPUID");
    return std::optional{
        KernelX86Instruction{Kind::CPUID, Size, 0, std::nullopt}};
  }
  const bool Operand16 = P == 1 && Bytes[0] == 0x66;
  auto Op = x86PortOpcode(Bytes[P], Operand16);
  if (!Op)
    return std::nullopt;
  // Linux uses only the canonical accumulator forms with an immediate or DX.
  if (Op->String || (P && (!Operand16 || Op->Bytes != 2)) ||
      P + 1 + unsigned(Op->Immediate) != Size)
    return failure("unsupported x86 kernel port instruction");
  KernelX86Instruction I{Op->Input ? Kind::In : Kind::Out, Size, Op->Bytes,
                         std::nullopt};
  if (Op->Immediate)
    I.Immediate = Bytes[P + 1];
  return std::optional{I};
}

llvm::Error KernelX86Instruction::advance(ExecutionBackend &CPU,
                                          uint64_t &PC) const {
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const uint64_t NextPC = I386 ? uint32_t(PC + Size) : PC + Size;
  if (auto E = CPU.writeRegister(programCounterRegister(CPU.architecture()),
                                 {NextPC, 0}))
    return E;
  PC = NextPC;
  return llvm::Error::success();
}

llvm::Expected<KernelCPUID>
KernelCPUID::decode(const j::Value &Input, KernelImports &Imports, bool I386) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("expected an x86_cpuid object");
  if (auto E = keys(*O, {"queries", "pv_ops_offset"}))
    return std::move(E);
  const auto *Rows = O->getArray("queries");
  if (!Rows || Rows->empty() || Rows->size() > 4096)
    return failure("x86_cpuid requires 1 to 4096 queries");

  KernelCPUID Result;
  bool PV = false;
  for (const auto &V : *Rows) {
    const auto *Row = V.getAsObject();
    if (!Row)
      return failure("expected an x86_cpuid query");
    if (auto E =
            keys(*Row, {"op", "leaf", "subleaf", "eax", "ebx", "ecx", "edx"}))
      return std::move(E);
    auto Op = Row->getString("op");
    if (!Op || (*Op != "cpuid" && *Op != "pv_cpuid"))
      return failure("x86_cpuid requires cpuid or pv_cpuid");
    Query Q{};
    Q.PV = *Op == "pv_cpuid";
    PV |= Q.PV;
    for (auto [Key, Field] : {std::pair{"leaf", &Q.Leaf},
                              {"subleaf", &Q.Subleaf},
                              {"eax", &Q.A},
                              {"ebx", &Q.B},
                              {"ecx", &Q.C},
                              {"edx", &Q.D}}) {
      auto Value = number(Row->get(Key), Key);
      if (!Value)
        return Value.takeError();
      if (*Value > UINT32_MAX)
        return failure("expected an unsigned 32-bit x86_cpuid value");
      *Field = uint32_t(*Value);
    }
    Result.Queries.push_back(Q);
  }
  if (!PV) {
    if (O->get("pv_ops_offset"))
      return failure("pv_ops_offset requires a pv_cpuid query");
    return Result;
  }

  // Use the offset of pv_ops.cpu.cpuid in this exact kernel. Nothing else
  // in the table is synthesized. The guest must import that table as data.
  auto Offset = number(O->get("pv_ops_offset"), "pv_ops_offset");
  if (!Offset)
    return Offset.takeError();
  auto Page = Imports.Pages.find("pv_ops");
  auto Entry = Imports.Declarations.find("pv_ops");
  if (I386 || Page == Imports.Pages.end() ||
      Entry == Imports.Declarations.end() ||
      Entry->second.Kind != ImportKind::Data || Entry->second.Writable ||
      !*Offset || *Offset % 8 || *Offset > PageSize - 8 ||
      *Offset + 8 > Page->second.size())
    return failure("pv_cpuid requires an aligned x86-64 slot in read-only "
                   "pv_ops import_data");
  auto *Target = Page->second.data() + *Offset;
  if (llvm::support::endian::read64le(Target))
    return failure("pv_cpuid requires an empty pv_ops slot");
  llvm::support::endian::write64le(Target, ReturnGate);
  Result.Slot = *Offset;
  return Result;
}

j::Object KernelCPUID::report() const {
  j::Object O{{"queries", "0x" + llvm::utohexstr(Queries.size())},
              {"consumed", "0x" + llvm::utohexstr(Next)}};
  if (Slot)
    O["pv_ops_offset"] = *Slot;
  return O;
}

llvm::Expected<KernelCPUID::Query> KernelCPUID::match(bool PV, uint32_t Leaf,
                                                      uint32_t Subleaf) const {
  if (Next == Queries.size())
    return failure("x86_cpuid queries exhausted");
  const auto &Q = Queries[Next];
  if (Q.PV != PV || Q.Leaf != Leaf || Q.Subleaf != Subleaf)
    return failure("x86_cpuid query mismatch at index " + llvm::Twine(Next));
  return Q;
}

llvm::Error KernelCPUID::execute(ExecutionBackend &CPU,
                                 const KernelX86Instruction &I, uint64_t &PC) {
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  using R = CPURegister;
  const auto AX = I386 ? R::X86EAX : R::X64AX;
  const auto CX = I386 ? R::X86ECX : R::X64CX;
  auto A = CPU.readRegister(AX);
  if (!A)
    return A.takeError();
  auto C = CPU.readRegister(CX);
  if (!C)
    return C.takeError();
  auto Q = match(false, uint32_t((*A)[0]), uint32_t((*C)[0]));
  if (!Q)
    return Q.takeError();
  // CPUID zero-extends all four results in long mode and preserves flags.
  const auto BX = I386 ? R::X86EBX : R::X64BX;
  const auto DX = I386 ? R::X86EDX : R::X64DX;
  for (auto [Register, Value] :
       {std::pair{AX, Q->A}, {BX, Q->B}, {CX, Q->C}, {DX, Q->D}})
    if (auto E = CPU.writeRegister(Register, {Value, 0}))
      return E;
  if (auto E = I.advance(CPU, PC))
    return E;
  ++Next;
  return llvm::Error::success();
}

llvm::Error KernelCPUID::call(KernelServices &Services, ExecutionBackend &CPU,
                              const IntegerABI &ABI) {
  if (!Slot || CPU.architecture() != GuestArchitecture::X64)
    return failure("missing x86-64 pv_cpuid slot");
  // The PV ABI takes four u32 pointers. Only EAX and ECX are inputs.
  uint64_t P[4];
  for (unsigned I = 0; I < 4; ++I) {
    auto A = CPU.readRegister(ABI.info().Arguments[I]);
    if (!A)
      return A.takeError();
    P[I] = (*A)[0];
  }
  auto A =
      readKernelWord<uint32_t>(CPU, P[0], Services.Transferred, "CPUID leaf");
  if (!A)
    return A.takeError();
  auto C = readKernelWord<uint32_t>(CPU, P[2], Services.Transferred,
                                    "CPUID subleaf");
  if (!C)
    return C.takeError();
  auto Q = match(true, *A, *C);
  if (!Q)
    return Q.takeError();
  if (auto E = Services.storeWords(
          CPU, {{P[0], Q->A}, {P[1], Q->B}, {P[2], Q->C}, {P[3], Q->D}}))
    return E;
  ++Next;
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
