//===- X64LinuxStackCall.h - IRQ entry on a per-CPU stack ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_LOWER_X64LINUXSTACKCALL_H
#define NEVERD_IR_MED_LOWER_X64LINUXSTACKCALL_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstddef>

namespace neverd::detail {

/// run_irq_on_irqstack_cond switches to the address of the saved RSP
/// itself. C cannot spill a local or prepare one of the three calls while
/// on that stack. Keep the whole balanced interval in one statement.
inline llvm::ArrayRef<LowOp> x64LinuxIRQStack(
    const LowFunc &F,
    llvm::function_ref<bool(const LowOp &, llvm::StringRef)> IsCall) {
  using namespace x86reg;
  if (F.Name != "common_interrupt" || !F.hasCompleteLiftCoverage())
    return {};
  const auto SP = NdVar::reg(RSP, 8);
  const auto Top = NdVar::reg(R11, 8);
  const auto Copy = [](const LowOp &Op, NdVar Dst, NdVar Src) {
    return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
           Op.Inputs[0] == Src && Op.Output == Dst;
  };
  const auto Saved = [](const NdVar &V) {
    return V.Offset == RBX || V.Offset == RBP || V.Offset == RSP ||
           (V.Offset >= R12 && V.Offset <= R15 && V.Offset % 8 == 0);
  };
  for (const auto &B : F.Blocks) {
    if (!B.Succs.empty() || !B.ExceptionalSuccs.empty())
      continue;
    const llvm::ArrayRef<LowOp> Ops(B.Ops);
    for (size_t I = 0; I + 12 < Ops.size(); ++I) {
      const auto Seq = Ops.slice(I, 12);
      const auto &Base = Seq[0], &Store = Seq[1], &Load = Seq[8], &Add = Seq[9];
      if (!Copy(Seq[2], SP, Top) || !Copy(Base, Base.Output, Top) ||
          !Base.Output.isTemp() || Base.Output.Size != 8 ||
          Base.Addr != Store.Addr || Store.Opcode != NdOp::STORE ||
          Store.NumInputs != 2 || Store.Inputs[0] != Base.Output ||
          Store.Inputs[1] != SP ||
          Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !IsCall(Seq[3], "irq_enter_rcu") ||
          !Copy(Seq[4], NdVar::reg(RSI, 8), NdVar::reg(RBP, 8)) ||
          !Copy(Seq[5], NdVar::reg(RDI, 8), NdVar::reg(RBX, 8)) ||
          !IsCall(Seq[6], "__common_interrupt") ||
          !IsCall(Seq[7], "irq_exit_rcu"))
        continue;
      // POP RSP reads the saved cursor from the alternate stack. Its
      // intermediate increment cannot escape the instruction.
      if (Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
          Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Load.Inputs[0] != SP || !Load.Output.isTemp() ||
          Load.Output.Size != 8 || Add.Opcode != NdOp::INT_ADD ||
          Add.NumInputs != 2 || Add.Inputs[0] != SP ||
          !Add.Inputs[1].isConst() || Add.Inputs[1].Offset != 8 ||
          !Add.Output.isTemp() || Add.Output.Size != 8 ||
          Add.Output == Load.Output || !Copy(Seq[10], SP, Add.Output) ||
          !Copy(Seq[11], SP, Load.Output) || Load.Addr != Add.Addr ||
          Load.Addr != Seq[10].Addr || Load.Addr != Seq[11].Addr)
        continue;

      // The normal arm keeps source references to the same three
      // linked functions. A same-named but different target is not enough.
      bool Peer = false;
      for (const auto &Other : F.Blocks) {
        if (&Other == &B)
          continue;
        unsigned Next = 0;
        for (const auto &Op : Other.Ops) {
          if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1)
            continue;
          if (Op.Inputs[0] != Seq[Next == 0 ? 3 : Next == 1 ? 6 : 7].Inputs[0])
            break;
          if (++Next == 3) {
            Peer = true;
            break;
          }
        }
        if (Peer)
          break;
      }
      if (!Peer)
        return {};
      // No caller-saved register or flags may flow out of the three
      // calls. The exit helper receives a fresh pair from saved registers.
      bool Regs = false, State = false;
      for (size_t J = I + Seq.size(); J < Ops.size(); ++J) {
        const auto &Op = Ops[J];
        if (Op.Opcode == NdOp::RETURN)
          return J + 1 == Ops.size() ? Seq : llvm::ArrayRef<LowOp>{};
        if (Op.Opcode == NdOp::CALL)
          return J + 2 == Ops.size() && Ops.back().Opcode == NdOp::RETURN &&
                         Regs && State && IsCall(Op, "irqentry_exit")
                     ? Seq
                     : llvm::ArrayRef<LowOp>{};
        if (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC)
          return {};
        for (unsigned K = 0; K < Op.NumInputs; ++K) {
          const auto &V = Op.Inputs[K];
          if (V.isReg() && !Saved(V) &&
              !(V.Offset == RSI && State && V.Size == 4 &&
                Op.Opcode == NdOp::INT_ZEXT))
            return {};
        }
        if (Op.Output.isReg()) {
          if (Op.Output.Offset == RSI)
            State = (Op.Output.Size == 4 && Op.Opcode == NdOp::COPY) ||
                    (State && Op.Opcode == NdOp::INT_ZEXT);
          if (Op.Output.Offset == RDI)
            Regs = Op.Output.Size == 8 && Op.Opcode == NdOp::COPY;
        }
      }
    }
  }
  return {};
}

} // namespace neverd::detail

#endif // NEVERD_IR_MED_LOWER_X64LINUXSTACKCALL_H
