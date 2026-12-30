//===- CallbackReturnPath.h - Return after a callback -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_CALLBACKRETURNPATH_H
#define NEVERD_IR_CALLBACKRETURNPATH_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"

#include "llvm/ADT/STLExtras.h"

#include <optional>
#include <utility>

namespace neverd::detail {

template <class Block> struct CallbackReturnPath {
  const Block &Update;
  const Block &Exit;
};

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
