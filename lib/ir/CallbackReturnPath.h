//===- CallbackReturnPath.h - Return after a callback -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_CALLBACKRETURNPATH_H
#define NEVERD_IR_CALLBACKRETURNPATH_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <cstddef>
#include <optional>
#include <utility>

namespace neverd::detail {

/// In a single block with no way back to the call, a later definition
/// of an argument register cannot reach it.
template <class Block>
bool isolatedWin64Return(const BinaryImage &Img, const Block &B) {
  return Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF &&
         B.Preds.empty() && B.Succs.empty() && B.ExceptionalPreds.empty() &&
         B.ExceptionalSuccs.empty() && !B.Ops.empty() &&
         B.Ops.back().Opcode == NdOp::RETURN;
}

/// The only argument-register write in this sequence sets the next
/// call's first word from the callback's full result. Check the same
/// three operations before and after SSA, including the value version.
template <class Block, class InRegister, class Address>
bool callsWithCallbackResult(const BinaryImage &Img, const Block &B,
                             size_t Next, const InRegister &In,
                             const Address &AddressOf,
                             bool MayBindResult = false) {
  if (Next < 2 || Next >= B.Ops.size() || !isolatedWin64Return(Img, B))
    return false;
  const auto &Callback = B.Ops[Next - 2];
  const auto &Copy = B.Ops[Next - 1];
  const auto &Call = B.Ops[Next];
  if (Callback.Opcode != NdOp::INDIR_CALL || Callback.NumInputs != 1 ||
      Copy.Opcode != NdOp::COPY || Copy.NumInputs != 1 ||
      Copy.Inputs[0] != Callback.Output || Call.Opcode != NdOp::CALL ||
      !Call.NumInputs || !Call.Inputs[0].isConst())
    return false;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const auto First =
      TRI.integerArgumentLayout(Img.abiFormat()).Registers.front();
  const va_t Target = AddressOf(Call.Inputs[0]);
  // SSA may already have bound the first argument and propagated its
  // copy. Only the two definitions above can account for that input.
  if (Call.NumInputs != 1) {
    if (!MayBindResult || Call.NumInputs != 2)
      return false;
    const auto &Arg = Call.Inputs[1];
    if (!(Arg == Callback.Output &&
          In(Arg, TRI.IntReturnReg, TRI.PointerSize)) &&
        !(Arg == Copy.Output && In(Arg, First, TRI.PointerSize)))
      return false;
  }
  return Callback.Inputs[0].Size == TRI.PointerSize &&
         Call.Inputs[0].Size == TRI.PointerSize &&
         In(Callback.Output, TRI.IntReturnReg, TRI.PointerSize) &&
         In(Copy.Inputs[0], TRI.IntReturnReg, TRI.PointerSize) &&
         In(Copy.Output, First, TRI.PointerSize) &&
         In(Call.Output, TRI.IntReturnReg, TRI.PointerSize) &&
         Target != B.StartAddr &&
         (Target < B.StartAddr || Target >= B.EndAddr) &&
         Img.isCodeAddress(Target);
}

template <class Block> struct CallbackReturnPath {
  const Block &Update;
  const Block &Exit;
};

/// After checking the return or callbackReturnPath, the operations from
/// the call to the exit cannot feed the call if those blocks form the
/// entire function and the call is in its predecessor-free entry.
template <class Body, class Block>
bool wholeWin64CallbackReturn(const BinaryImage &Img, const Body &Blocks,
                              const Block &Call) {
  if (Blocks.size() == 1)
    return isolatedWin64Return(Img, Call);
  return Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF &&
         Blocks.size() == 3 && &Blocks.front() == &Call && Call.Preds.empty() &&
         Call.StartAddr < Call.EndAddr && !Call.Ops.empty() &&
         Call.Ops.back().Opcode == NdOp::COND_BR;
}

/// A branch over the update and a fall-through into that same return.
/// LowIR proves the test and the effects. MedIR checks that the one call
/// still has those paths after SSA construction. The block lookup must
/// already have ruled out duplicate ids.
template <class Block, class Lookup>
std::optional<CallbackReturnPath<Block>>
callbackReturnPath(const Block &Call, va_t Target, const Lookup &ById) {
  const auto Ordinary = [](const Block &B) {
    return !B.Ops.empty() && B.ExceptionalPreds.empty() &&
           B.ExceptionalSuccs.empty();
  };
  if (!Ordinary(Call) || Call.Ops.back().Opcode != NdOp::COND_BR ||
      Call.Ops.back().NumInputs != 2 || !Call.Ops.back().Inputs[0].isConst() ||
      Call.Succs.size() != 2)
    return std::nullopt;

  const Block *Step = ById(Call.Succs[0]);
  const Block *Done = ById(Call.Succs[1]);
  if (!Step || !Done || Step == Done || !Ordinary(*Step) || !Ordinary(*Done))
    return std::nullopt;
  if (Step->StartAddr != Call.EndAddr)
    std::swap(Step, Done);
  if (Step->StartAddr != Call.EndAddr || Step->StartAddr >= Step->EndAddr ||
      Step->EndAddr != Done->StartAddr || Done->StartAddr != Target ||
      Step->Preds.size() != 1 || Step->Preds.front() != Call.Id ||
      Step->Succs.size() != 1 || Step->Succs.front() != Done->Id ||
      Done->Preds.size() != 2 || !llvm::is_contained(Done->Preds, Call.Id) ||
      !llvm::is_contained(Done->Preds, Step->Id) || !Done->Succs.empty() ||
      Done->Ops.back().Opcode != NdOp::RETURN)
    return std::nullopt;
  return CallbackReturnPath<Block>{*Step, *Done};
}

} // namespace neverd::detail

#endif // NEVERD_IR_CALLBACKRETURNPATH_H
