//===- UnicornResourcePause.cpp - Admit proven restart shapes -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Admit proven restart shapes.
///

#include "UnicornResourcePause.h"

#include "../../arch/aarch64/AArch64Machine.h"
#include "../../core/MemoryProjection.h"

#include "llvm/ADT/ScopeExit.h"

#include <array>
#include <capstone/capstone.h>

namespace neverd::emulation {
namespace {
bool integerRegister(unsigned R) {
  switch (R) {
#define NEVERD_RESOURCE_GPR(Name)                                              \
  case X86_REG_##Name:                                                         \
    return true;
#include "UnicornResourceRegisters.def"
#undef NEVERD_RESOURCE_GPR
  default:
    return false;
  }
}

unsigned armScalarBytes(unsigned Reg) {
  switch (Reg) {
#define NEVERD_AARCH64_OPERAND(Name, Bits)                                     \
  case AARCH64_REG_##Name:                                                     \
    return Bits / 8;
#include "../../arch/aarch64/AArch64OperandRegisters.def"
#undef NEVERD_AARCH64_OPERAND
  default:
    return 0;
  }
}

// A single integer destination, no base writeback, and no earlier transfer
// to replay. A partial fault from a split access is not the original load.
bool armLoad(const cs_insn &I, uint64_t Size) {
  const auto &A = I.detail->aarch64;
  if (I.detail->writeback || A.op_count != 2 ||
      A.operands[0].type != AARCH64_OP_REG ||
      (A.operands[1].type != AARCH64_OP_MEM &&
       A.operands[1].type != AARCH64_OP_IMM))
    return false;
  const auto Bytes = armScalarBytes(A.operands[0].reg);
  if (!Bytes)
    return false;
  switch (I.id) {
  case AARCH64_INS_LDR:
  case AARCH64_INS_LDUR:
    return Size == Bytes;
  case AARCH64_INS_LDRB:
  case AARCH64_INS_LDRSB:
  case AARCH64_INS_LDURB:
  case AARCH64_INS_LDURSB:
    return Size == 1;
  case AARCH64_INS_LDRH:
  case AARCH64_INS_LDRSH:
  case AARCH64_INS_LDURH:
  case AARCH64_INS_LDURSH:
    return Size == 2;
  case AARCH64_INS_LDRSW:
  case AARCH64_INS_LDURSW:
    return Size == 4;
  default:
    return false;
  }
}
} // namespace
std::optional<ResourcePause> classifyUnicornResourcePause(
    MemoryProjection &Memory, GuestArchitecture Architecture,
    uint64_t InstructionPC, const BackendFault &Fault, bool InstructionWrote,
    bool InstructionTouchedMMIO) {
  const bool I386 = Architecture == GuestArchitecture::X86;
  const bool Arm = Architecture == GuestArchitecture::AArch64;
  if ((!Arm && !I386 && Architecture != GuestArchitecture::X64) ||
      Fault.Kind != BackendFaultKind::UnmappedMemory || !Fault.Address ||
      !Fault.Size || !*Fault.Size || !Fault.Access || InstructionTouchedMMIO)
    return std::nullopt;
  // A multi-byte access beyond the last i386 byte cannot be repaired by
  // another 32-bit mapping. Do not publish an impossible resource request.
  const uint64_t Last = I386 ? UINT32_MAX : UINT64_MAX;
  if (InstructionPC > Last || Fault.PC > Last || *Fault.Address > Last ||
      *Fault.Size - 1 > Last - *Fault.Address)
    return std::nullopt;
  if (Arm && Fault.PC % aarch64::InstructionBytes)
    return std::nullopt;
  if (*Fault.Access == BackendAccessKind::Execute) {
    if (Arm && (*Fault.Address != Fault.PC ||
                *Fault.Size != aarch64::InstructionBytes))
      return std::nullopt;
    return ResourcePause{Fault,         Fault.PC,
                         InstructionPC, ResourceRestartKind::FetchBoundary,
                         true,          Execute};
  }
  if (Fault.PC != InstructionPC ||
      (Arm && (InstructionWrote || *Fault.Access != BackendAccessKind::Read ||
               *Fault.Address % *Fault.Size)))
    return std::nullopt;
  std::array<uint8_t, 15> Bytes{};
  size_t Size = Arm ? aarch64::InstructionBytes : Bytes.size();
  if (Size - 1 > Last - InstructionPC)
    Size = Last - InstructionPC + 1;
  if (auto Missing = Memory.firstAccessFailure(InstructionPC, Size, Execute))
    Size = Missing->Address - InstructionPC;
  if (!Size)
    return std::nullopt;
  if (auto E =
          Memory.read(InstructionPC,
                      llvm::MutableArrayRef(Bytes).take_front(Size), Execute)) {
    llvm::consumeError(std::move(E));
    return std::nullopt;
  }
  csh Decoder = 0;
  const auto ISA = Arm ? CS_ARCH_AARCH64 : CS_ARCH_X86;
  const auto Mode = Arm ? CS_MODE_ARM : I386 ? CS_MODE_32 : CS_MODE_64;
  if (cs_open(ISA, Mode, &Decoder) != CS_ERR_OK)
    return std::nullopt;
  auto Close = llvm::scope_exit([&] { cs_close(&Decoder); });
  if (cs_option(Decoder, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK)
    return std::nullopt;
  cs_insn *Instruction = nullptr;
  if (cs_disasm(Decoder, Bytes.data(), Size, InstructionPC, 1, &Instruction) !=
      1)
    return std::nullopt;
  auto Free = llvm::scope_exit([&] { cs_free(Instruction, 1); });
  const auto &I = *Instruction;
  if (Arm) {
    if (!armLoad(I, *Fault.Size))
      return std::nullopt;
    return ResourcePause{Fault,         Fault.PC,
                         InstructionPC, ResourceRestartKind::ArchitecturalRetry,
                         false,         Read};
  }
  const auto &X = I.detail->x86;
  // Byte iterations have no partially written element. RAM reads can be
  // repeated without a device effect; the counter and both indices retain
  // progress.
  if (I.id == X86_INS_MOVSB && I.size == 2 && I.bytes[0] == 0xF3 &&
      I.bytes[1] == 0xA4 && *Fault.Size == 1)
    return ResourcePause{
        Fault,         Fault.PC,
        InstructionPC, ResourceRestartKind::RepeatProgress,
        true,          *Fault.Access == BackendAccessKind::Read ? Read : Write};
  // These scalar loads have one memory input and one integer destination;
  // no memory or implicit stack/flag effect precedes a failed read. Other
  // forms require their own admission evidence and remain terminal.
  if ((I.id == X86_INS_MOV || I.id == X86_INS_MOVZX || I.id == X86_INS_MOVSX ||
       I.id == X86_INS_MOVSXD) &&
      *Fault.Access == BackendAccessKind::Read && !InstructionWrote &&
      X.op_count == 2 && X.operands[0].type == X86_OP_REG &&
      integerRegister(X.operands[0].reg) && X.operands[0].size <= 8 &&
      X.operands[1].type == X86_OP_MEM && X.operands[1].size <= 8 &&
      X.prefix[0] == 0)
    return ResourcePause{Fault,         Fault.PC,
                         InstructionPC, ResourceRestartKind::ArchitecturalRetry,
                         false,         Read};
  return std::nullopt;
}
} // namespace neverd::emulation
