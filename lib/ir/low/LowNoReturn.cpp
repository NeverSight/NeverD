//===- LowNoReturn.cpp - LowIR terminating-path proof --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/LowNoReturn.h"

#include "neverd/ir/intrinsics/IntrinsicTermination.h"

#include <map>
#include <set>
#include <vector>

namespace neverd {

bool isArchitecturalNoReturn(const LowOp &Op) {
  if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs < 1 ||
      !Op.Inputs[0].isConst())
    return false;
  return intrinsicNeverReturns(
      static_cast<Intrinsic>(Op.Inputs[0].Offset),
      Op.NumInputs >= 2 && Op.Inputs[1].isConst()
          ? std::optional<uint64_t>(Op.Inputs[1].Offset)
          : std::nullopt);
}

bool lowFunctionNeverReturns(
    const LowFunc &Func, Arch TheArch,
    llvm::function_ref<bool(va_t)> TailCalleeNeverReturns) {
  if (hasUnmodeledRegistrationResumption(Func.ExceptionMetadata,
                                         Func.RegistrationStates))
    return false;
  // A registration node the function links itself, as clang-cl's i386 C++
  // code does with no table naming its handler, catches its own throws.
  if (!Func.RegistrationStates || !Func.RegistrationStates->Complete)
    for (const LowBlock &Block : Func.Blocks)
      for (const LowOp &Op : Block.Ops)
        if (const auto Memory = lowMemoryOperands(Op);
            Op.Opcode == NdOp::STORE && Memory.Address &&
            mayLinkX86ExceptionRegistration(TheArch, Op.MemoryAddressSpace,
                                            Memory.Address->isConst(),
                                            Memory.Address->Offset))
          return false;
  // A tail call stands for `call target; ret`: the return is reached only
  // if the target returns.
  const auto endsInTailCall = [&](const LowInstructionBoundary &Insn) {
    return TailCalleeNeverReturns &&
           Insn.Control == LowInstructionControl::TailCall &&
           !hasLowInstructionControlFlag(Insn.ControlFlags,
                                         LowInstructionControlFlag::Indirect) &&
           Insn.Immediate && TailCalleeNeverReturns(*Insn.Immediate);
  };
  std::map<int, const LowBlock *> BlocksById;
  const LowBlock *Entry = nullptr;
  for (const LowBlock &Block : Func.Blocks) {
    BlocksById.emplace(Block.Id, &Block);
    if (!Entry && Block.StartAddr == Func.Entry)
      Entry = &Block;
  }
  if (!Entry)
    return false;
  std::vector<const LowBlock *> Pending{Entry};
  std::set<int> Visited{Entry->Id};
  bool SawTerminator = false;
  while (!Pending.empty()) {
    const LowBlock &Block = *Pending.back();
    Pending.pop_back();
    // Each instruction in order: a return ends the proof, a call marked as
    // not returning or an architectural trap ends the path.
    bool PathEnds = false;
    for (const LowInstructionBoundary &Insn : Block.InstructionBoundaries) {
      if (isUnconditionalNoReturn(Insn) || endsInTailCall(Insn)) {
        PathEnds = true;
        break;
      }
      for (uint64_t K = Insn.FirstOp;
           K < Insn.FirstOp + Insn.OpCount && K < Block.Ops.size(); ++K) {
        const LowOp &Op = Block.Ops[K];
        if (Op.Opcode == NdOp::RETURN)
          return false;
        if (isArchitecturalNoReturn(Op)) {
          if (terminalMayResumeCaller(
                  static_cast<Intrinsic>(Op.Inputs[0].Offset)))
            return false;
          // The inverse edge of a guarded instruction skips this operation.
          // It must still lead to a non-returning continuation.
          if (!hasLowInstructionControlFlag(
                  Insn.ControlFlags,
                  LowInstructionControlFlag::InstructionGuard))
            PathEnds = true;
        }
      }
      if (PathEnds)
        break;
    }
    // Without instruction boundaries no call can be told apart as final.
    if (!Block.hasInstructionBoundaries())
      for (const LowOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::RETURN)
          return false;
    // No-return applies to the ordinary call continuation. The call can
    // still throw into a handler that returns from this enclosing function.
    std::vector<int> Next;
    for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs) {
      // A handler outside the lifted body may return normally.
      if (Edge.BlockId < 0)
        return false;
      Next.push_back(Edge.BlockId);
    }
    if (PathEnds)
      SawTerminator = true;
    else
      Next.insert(Next.end(), Block.Succs.begin(), Block.Succs.end());
    // A path that stops without a terminator (an unresolved jump, a decode
    // failure) proves nothing.
    if (Next.empty() && !PathEnds)
      return false;
    for (int Id : Next) {
      auto It = BlocksById.find(Id);
      if (It == BlocksById.end())
        return false;
      if (Visited.insert(Id).second)
        Pending.push_back(It->second);
    }
  }
  // Every reachable path either reached a terminator or returned to a visited
  // block; an unresolved jump, decode failure or escaping path already
  // returned false above.  An explicit terminator proves no-return on its own.
  // A function whose paths all loop forever (SawTerminator stays false) never
  // returns either, but only read a terminator-less walk that way for a
  // complete lift: an unread byte, a path out of the image or a jump table
  // with unproven targets could leave the cycle where the walk cannot see.
  return hasNoReturnPathEvidence(
      TheArch, SawTerminator,
      Func.hasCompleteLiftCoverage() &&
          Func.UnsafeIndirectBranchAddresses.empty());
}

} // namespace neverd
