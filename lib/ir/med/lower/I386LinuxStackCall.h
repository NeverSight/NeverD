//===- I386LinuxStackCall.h - IRQ stack transfers ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Prove one source assembly statement without changing physical LowIR.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_LOWER_I386LINUXSTACKCALL_H
#define NEVERD_IR_MED_LOWER_I386LINUXSTACKCALL_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::detail {

struct I386LinuxStackCall {
  const LowOp *Read = nullptr;
  const LowOp *Exchange = nullptr;
  const LowOp *Call = nullptr;
  const LowOp *Restore = nullptr;
  const LowOp *InPlace = nullptr;
  const LowOp *SaveSP = nullptr;
};

/// Only the callee saves may be read after the original ESP comes back.
/// The callback's scratch registers, flags and exchanged EBX are dead.
inline bool popsAndReturns(llvm::ArrayRef<LowOp> Ops) {
  const auto SP = NdVar::reg(x86reg::RSP, 4);
  bool RestoresBX = false;
  while (Ops.size() >= 5 && Ops.front().Opcode == NdOp::LOAD) {
    const auto &Load = Ops[0], &Add = Ops[1], &Step = Ops[2], &Pop = Ops[3];
    if (Load.NumInputs != 1 ||
        Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Load.Inputs[0] != SP || !Load.Output.isTemp() ||
        Load.Output.Size != 4 || Add.Opcode != NdOp::INT_ADD ||
        Add.NumInputs != 2 || Add.Inputs[0] != SP || !Add.Inputs[1].isConst() ||
        Add.Inputs[1].Offset != 4 || !Add.Output.isTemp() ||
        Step.Opcode != NdOp::COPY || Step.NumInputs != 1 || Step.Output != SP ||
        Step.Inputs[0] != Add.Output || Pop.Opcode != NdOp::COPY ||
        Pop.NumInputs != 1 || Pop.Inputs[0] != Load.Output ||
        Pop.Addr != Load.Addr || Step.Addr != Load.Addr ||
        Add.Addr != Load.Addr)
      return false;
    if (Pop.Output == NdVar::reg(x86reg::RBX, 4))
      RestoresBX = true;
    else if (Pop.Output != NdVar::reg(x86reg::RDI, 4) &&
             Pop.Output != NdVar::reg(x86reg::RSI, 4) &&
             Pop.Output != NdVar::reg(x86reg::RBP, 4))
      return false;
    Ops = Ops.drop_front(4);
  }
  return RestoresBX && Ops.size() == 1 && Ops[0].Opcode == NdOp::RETURN;
}

/// A load from the same descriptor member on both arms proves which
/// indirect call is generic_handle_irq_desc(desc). Its offset varies by
/// configuration. Do not infer an ABI from the thunk register alone.
inline std::optional<uint64_t> handlerMember(llvm::ArrayRef<LowOp> Ops,
                                             uint64_t Reg) {
  if (Ops.size() < 5)
    return std::nullopt;
  const auto Tail = Ops.take_back(5);
  const auto &Base = Tail[0], &Add = Tail[1], &Address = Tail[2],
             &Load = Tail[3], &Move = Tail[4];
  if (Base.Addr != Move.Addr || Add.Addr != Move.Addr ||
      Address.Addr != Move.Addr || Load.Addr != Move.Addr ||
      Base.NumInputs != 1 || Add.NumInputs != 2 || Address.NumInputs != 1 ||
      Load.NumInputs != 1 || Move.NumInputs != 1 || Base.Opcode != NdOp::COPY ||
      Base.Inputs[0] != NdVar::reg(x86reg::RAX, 4) ||
      Add.Opcode != NdOp::INT_ADD || Add.Inputs[0] != Base.Output ||
      !Add.Inputs[1].isConst() || Address.Opcode != NdOp::INT_ZEXT ||
      Address.Inputs[0] != Add.Output || Load.Opcode != NdOp::LOAD ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.Inputs[0] != Address.Output || Load.Output.Size != 4 ||
      Move.Opcode != NdOp::COPY || Move.Inputs[0] != Load.Output ||
      Move.Output != NdVar::reg(Reg, 4))
    return std::nullopt;
  return Add.Inputs[1].Offset;
}

/// do_softirq_own_stack stores the live ESP in the alternate stack's
/// unwind slot, not the address of a reconstructed C local. Keep the store
/// itself and its original effective address. An optional frame setup may
/// stand between the store and the direct call using EDX as the stack top.
inline I386LinuxStackCall i386SoftIRQStack(const LowFunc &F,
                                           const X86LinuxCalls &Calls) {
  if (F.Blocks.size() != 1)
    return {};
  const auto SP = NdVar::reg(x86reg::RSP, 4);
  const llvm::ArrayRef<LowOp> Ops(F.Blocks.front().Ops);
  for (size_t I = 4; I < Ops.size(); ++I) {
    const auto &Call = Ops[I];
    if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
        !Call.Inputs[0].isConst())
      continue;
    const auto It = Calls.Direct.find(Call.Inputs[0].Offset);
    if (It == Calls.Direct.end() ||
        It->second.Transfer != X86LinuxCall::Stack::Callback)
      continue;
    auto Prefix = Ops.take_front(I);
    const auto &Last = Prefix.back();
    if (Last.Opcode == NdOp::COPY && Last.NumInputs == 1 &&
        Last.Output == NdVar::reg(x86reg::RBP, 4) && Last.Inputs[0] == SP)
      Prefix = Prefix.drop_back();
    if (Prefix.size() < 4)
      return {};
    const auto Tail = Prefix.take_back(4);
    const auto &Base = Tail[0], &Add = Tail[1], &Address = Tail[2],
               &Store = Tail[3];
    if (Base.Addr == Store.Addr && Add.Addr == Store.Addr &&
        Address.Addr == Store.Addr && Base.Opcode == NdOp::COPY &&
        Base.NumInputs == 1 && Base.Inputs[0] == NdVar::reg(x86reg::RDX, 4) &&
        Add.Opcode == NdOp::INT_ADD && Add.NumInputs == 2 &&
        Add.Inputs[0] == Base.Output && Add.Inputs[1].isConst() &&
        Address.Opcode == NdOp::INT_ZEXT && Address.NumInputs == 1 &&
        Address.Inputs[0] == Add.Output && Store.Opcode == NdOp::STORE &&
        Store.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Store.NumInputs == 2 && Store.Inputs[0] == Address.Output &&
        Store.Inputs[1] == SP)
      return {.SaveSP = &Store};
  }
  return {};
}

inline I386LinuxStackCall i386LinuxStackCall(const LowFunc &F,
                                             const X86LinuxCalls &Calls) {
  const auto It = Calls.Direct.find(F.Entry);
  using Stack = X86LinuxCall::Stack;
  if (It == Calls.Direct.end() || It->second.Transfer == Stack::None ||
      F.CalleePopBytes || !F.hasCompleteLiftCoverage())
    return {};
  if (It->second.Transfer == Stack::SoftIRQ)
    return i386SoftIRQStack(F, Calls);
  const auto SP = NdVar::reg(x86reg::RSP, 4);
  const auto BX = NdVar::reg(x86reg::RBX, 4);
  const auto CX = NdVar::reg(x86reg::RCX, 4);
  const auto Copy = [](const LowOp &Op, NdVar Dst, NdVar Src) {
    return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
           Op.Inputs[0] == Src && Op.Output == Dst;
  };
  for (const auto &B : F.Blocks) {
    if (!B.Succs.empty() || !B.ExceptionalSuccs.empty())
      continue;
    const llvm::ArrayRef<LowOp> Ops(B.Ops);
    for (size_t I = 3; I + 1 < Ops.size(); ++I) {
      const auto &Call = Ops[I];
      if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs != 1 ||
          Call.Inputs[0] != NdVar::reg(x86reg::RDI, 4) ||
          Call.Output != NdVar::reg(x86reg::RAX, 4))
        continue;
      // Both operand orders of XCHG: save A; A = B; B = saved A.
      const auto &Save = Ops[I - 3], &Swap = Ops[I - 2], &End = Ops[I - 1];
      const auto Tmp = Save.Output;
      if (!Tmp.isTemp() || Tmp.Size != 4 || Save.Addr != Swap.Addr ||
          Save.Addr != End.Addr || !Copy(Save, Tmp, Swap.Output) ||
          !Copy(End, End.Output, Tmp) ||
          !((Copy(Swap, SP, BX) && End.Output == BX) ||
            (Copy(Swap, BX, SP) && End.Output == SP)))
        continue;
      size_t J = I + 1;
      while (J < Ops.size() && Ops[J].Opcode == NdOp::NOP)
        ++J;
      if (J == Ops.size() || !Copy(Ops[J], SP, BX) ||
          !popsAndReturns(Ops.drop_front(J + 1)))
        throw LowToMedConversionError(
            "i386 Linux stack callback has no proved stack restoration");
      I386LinuxStackCall Result{nullptr, &Save, &Call, &Ops[J]};
      if (It->second.Transfer == Stack::Callback)
        return Result;
      // execute_on_irq_stack compares the *physical* cursor with the per-CPU
      // stack and saves it for unwinding. A C local's address is not ESP.
      // Follow the sole incoming edge; no intervening change to either
      // register is allowed between the snapshot and XCHG.
      const auto Member = handlerMember(Ops.take_front(I - 3), x86reg::RDI);
      if (!Member || B.Preds.size() != 1 || !B.ExceptionalPreds.empty())
        return {};
      const auto Pred = llvm::find_if(
          F.Blocks, [&](const LowBlock &P) { return P.Id == B.Preds.front(); });
      if (Pred == F.Blocks.end())
        return {};
      auto Changes = [&](const LowOp &Op) {
        return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
               Op.Opcode == NdOp::INTRINSIC ||
               (Op.Output.isReg() && (Op.Output.Offset - CX.Offset < 4 ||
                                      Op.Output.Offset - SP.Offset < 4));
      };
      if (llvm::any_of(Ops.take_front(I - 3), Changes))
        return {};
      for (const auto &Op : llvm::reverse(Pred->Ops)) {
        if (Copy(Op, CX, SP)) {
          Result.Read = &Op;
          for (const auto &Other : F.Blocks) {
            if (Other.Id == B.Id || !Pred->hasSucc(Other.Id) ||
                !Other.Succs.empty() || !Other.ExceptionalSuccs.empty())
              continue;
            const llvm::ArrayRef<LowOp> Path(Other.Ops);
            for (size_t K = 5; K < Path.size(); ++K)
              if ((Path[K].Opcode == NdOp::CALL ||
                   Path[K].Opcode == NdOp::INDIR_CALL) &&
                  handlerMember(Path.take_front(K), x86reg::RDX) == Member &&
                  popsAndReturns(Path.drop_front(K + 1)))
                Result.InPlace = &Path[K];
          }
          return Result;
        }
        if (Changes(Op))
          break;
      }
      return {};
    }
  }
  return {};
}

} // namespace neverd::detail

#endif // NEVERD_IR_MED_LOWER_I386LINUXSTACKCALL_H
