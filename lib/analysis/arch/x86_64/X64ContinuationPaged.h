//===- X64ContinuationPaged.h - Scalar operand roles ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve original stack-reference and read-modify-write identities before
/// source lowering turns architectural registers into private state loads.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_ANALYSIS_ARCH_X86_64_X64CONTINUATIONPAGED_H
#define NEVERD_ANALYSIS_ARCH_X86_64_X64CONTINUATIONPAGED_H

#include "X64PagedSse.h"

#include "neverd/analysis/InterpreterSpecialization.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/support/X86/X86Addressing.h"

namespace neverd::analysis::detail {
inline std::optional<X64PagedLocked> x64PagedLockedOperation(const LowOp &Op) {
  using K = X64PagedLocked;
  if (Op.MemoryOrdering != NdMemoryOrdering::SequentiallyConsistent)
    return {};
  switch (Op.Opcode) {
  case NdOp::ATOMIC_ADD:
    return K::Add;
  case NdOp::ATOMIC_XCHG:
    return K::Exchange;
  case NdOp::ATOMIC_CMPXCHG:
    return K::CompareExchange;
  case NdOp::INTRINSIC:
    if (!Op.NumInputs || !Op.Inputs[0].isConst())
      return {};
    switch (static_cast<Intrinsic>(Op.Inputs[0].Offset)) {
    case Intrinsic::X86LockedAnd:
      return K::And;
    case Intrinsic::X86LockedOr:
      return K::Or;
    case Intrinsic::X86LockedXor:
      return K::Xor;
    case Intrinsic::X86LockedBts:
      return K::SetBit;
    case Intrinsic::X86LockedBtr:
      return K::ResetBit;
    case Intrinsic::X86LockedBtc:
      return K::ToggleBit;
    default:
      return {};
    }
  default:
    return {};
  }
}

struct X64PagedMemoryRoles {
  bool Supported = false;
  bool StackRead = false;
  bool StackWrite = false;
  bool ReadModifyWrite = false;
  bool Sse = false;
  bool SseMemory = false;
  bool AlignedSseMemory = false;
  bool MxcsrMemory = false;
  bool PushFlags = false;
  bool Locked = false;
  bool VerifyWrite = false;
  bool WritePrefetch = false;
};

inline X64PagedMemoryRoles
x64PagedMemoryRoles(const SpecializationInstruction &Instruction,
                    bool ReturnEntries, Decoder &Decode) {
  X64PagedMemoryRoles Roles;
  DecodedInsn Insn{};
  if (!Decode.decodeOneForLift(Instruction.NativeBytes.data(),
                               Instruction.NativeBytes.size(),
                               Instruction.Origin.Address, Insn) ||
      Insn.Size != Instruction.NativeBytes.size() || !Insn.Raw->detail)
    return Roles;
  const auto &X86 = Insn.Raw->detail->x86;
  Roles.PushFlags = ReturnEntries && Insn.Id == X86_INS_PUSHFQ && !X86.op_count;
  Roles.Sse = x64PagedSseInstruction(Insn.Id, X86, ReturnEntries);
  Roles.MxcsrMemory =
      ReturnEntries && X86.op_count == 1 &&
      X86.operands[0].type == X86_OP_MEM && X86.operands[0].size == 4 &&
      (Insn.Id == X86_INS_LDMXCSR || Insn.Id == X86_INS_STMXCSR);
  Roles.VerifyWrite = ReturnEntries && Insn.Id == X86_INS_VERW &&
                      X86.op_count == 1 && X86.operands[0].type == X86_OP_MEM &&
                      X86.operands[0].size == 2;
  Roles.WritePrefetch = ReturnEntries && Insn.Id == X86_INS_PREFETCHW &&
                        X86.op_count == 1 && X86.operands[0].type == X86_OP_MEM;
  if (ReturnEntries && X86.prefix[0] == X86_PREFIX_LOCK) {
    // XACQUIRE/XRELEASE have a separate transaction and feature domain.
    for (uint8_t Byte : Instruction.NativeBytes) {
      if (Byte == 0xf2 || Byte == 0xf3)
        return Roles;
      if (Byte != 0xf0 && Byte != 0x66 && Byte != 0x67 && Byte != 0x64 &&
          Byte != 0x65 && Byte != 0x36 && Byte != 0x3e && Byte != 0x26 &&
          Byte != 0x2e && (Byte & 0xf0) != 0x40)
        break;
    }
    Roles.Locked = true;
  }
  if (X86.prefix[0] && !Roles.Locked)
    return Roles;
  const bool StackRead = Insn.Id == X86_INS_POP || Insn.Id == X86_INS_RET ||
                         Insn.Id == X86_INS_POPFQ;
  const bool StackWrite = Insn.Id == X86_INS_PUSH || Insn.Id == X86_INS_CALL ||
                          Insn.Id == X86_INS_PUSHFQ;
  unsigned ExplicitMemory = 0;
  bool ExplicitStack = false;
  for (unsigned I = 0; I != X86.op_count; ++I) {
    const auto &Operand = X86.operands[I];
    if (Operand.type != X86_OP_MEM)
      continue;
    ++ExplicitMemory;
    ExplicitStack = X86.addr_size == 8 && Operand.mem.segment != X86_REG_FS &&
                    Operand.mem.segment != X86_REG_GS &&
                    isStackDefaultBase(Operand.mem.base);
    Roles.ReadModifyWrite = (Operand.access & (CS_AC_READ | CS_AC_WRITE)) ==
                            (CS_AC_READ | CS_AC_WRITE);
  }
  if (ExplicitMemory > 1)
    return Roles;
  unsigned Reads = 0, Writes = 0, Atomics = 0;
  for (const auto &Op : Instruction.Ops) {
    if (Op.MemoryOrdering != NdMemoryOrdering::None) {
      if (!Roles.Locked || !x64PagedLockedOperation(Op))
        return Roles;
      ++Atomics;
    }
    if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
      const bool Write = Op.Opcode == NdOp::STORE;
      const auto Bytes = Write ? Op.Inputs[1].Size : Op.Output.Size;
      if ((Bytes != 1 && Bytes != 2 && Bytes != 4 && Bytes != 8 &&
           !(Roles.Sse && Bytes == 16)) ||
          Writes)
        return Roles;
      Write ? ++Writes : ++Reads;
    }
  }
  if (Reads > 1 || Writes > 1 ||
      (Roles.Locked &&
       (Atomics != 1 || Reads || Writes || ExplicitMemory != 1)))
    return Roles;
  Roles.StackRead = StackRead || (!StackWrite && ExplicitStack);
  // PUSH/CALL read explicit memory before their implicit stack write. POP
  // reads its implicit stack before an independently addressed destination.
  if (StackWrite)
    Roles.StackRead = ExplicitStack;
  Roles.StackWrite = StackWrite || ExplicitStack;
  Roles.SseMemory = Roles.Sse && ExplicitMemory != 0;
  Roles.AlignedSseMemory = Roles.SseMemory && (Insn.Id == X86_INS_MOVAPS ||
                                               Insn.Id == X86_INS_MOVDQA);
  Roles.Supported = true;
  return Roles;
}
} // namespace neverd::analysis::detail
#endif // NEVERD_ANALYSIS_ARCH_X86_64_X64CONTINUATIONPAGED_H
