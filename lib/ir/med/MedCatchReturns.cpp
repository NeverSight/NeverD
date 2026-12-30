//===- MedCatchReturns.cpp - Where a catch funclet returns ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedCatchReturns.h"

#include "neverd/ir/med/MedIR.h"

#include <set>
#include <tuple>

using namespace neverd;

namespace {

/// The definition of a value of a function: a join at a block's head or an
/// operation of a block.
struct Definition {
  const PhiNode *Join = nullptr;
  const MedOp *Op = nullptr;
};

/// Whether \p Value names a definition, rather than a constant or the t0 an
/// operation that defines nothing writes.
bool namesDefinition(const MedVar &Value) {
  return !Value.isConst() && !(Value.Kind == MedVar::Temp && Value.Id == 0);
}

/// Where \p Funclet defines \p Value. Most functions return a value no copy
/// or join carries, so a definition is looked for only when a return needs
/// it, which is once for them.
Definition definitionOf(const MedFunc &Funclet, const MedVar &Value) {
  for (const MedBlock &Block : Funclet.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      if (Phi.Output == Value)
        return {&Phi, nullptr};
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && namesDefinition(Op.Output) && Op.Output == Value)
        return {nullptr, &Op};
  }
  return {};
}

} // namespace

namespace {

/// Adds to \p Constants those that reach \p Value in \p Function; false
/// when something else does. \p Followed holds the joins already followed:
/// one that reaches itself adds no value of its own.
bool reach(const MedFunc &Function, const MedVar &Value,
           std::set<va_t> &Constants,
           std::set<std::tuple<int, int, int>> &Followed) {
  auto Reach = [&](auto &&Self, const MedVar &Value) -> bool {
    if (Value.isConst()) {
      Constants.insert(Value.ConstVal);
      return true;
    }
    if (!namesDefinition(Value))
      return false;
    // A join that reaches itself adds no value of its own.
    if (!Followed.insert({Value.Kind, Value.Id, Value.SSAVer}).second)
      return true;
    const Definition Def = definitionOf(Function, Value);
    if (Def.Join) {
      // The dispatcher's value at an exceptional entry is no constant.
      if (Def.Join->ExceptionalEntry)
        return false;
      for (const auto &[Predecessor, Incoming] : Def.Join->Args)
        if (!Self(Self, Incoming))
          return false;
      return true;
    }
    return Def.Op && Def.Op->Opcode == NdOp::COPY && Def.Op->NumInputs == 1 &&
           Self(Self, Def.Op->Inputs[0]);
  };
  return Reach(Reach, Value);
}

} // namespace

std::optional<std::vector<va_t>>
neverd::constantsReaching(const MedFunc &Function, const MedVar &Value) {
  std::set<va_t> Constants;
  std::set<std::tuple<int, int, int>> Followed;
  if (!reach(Function, Value, Constants, Followed))
    return std::nullopt;
  return std::vector<va_t>(Constants.begin(), Constants.end());
}

std::optional<std::vector<va_t>>
neverd::catchFuncletReturns(const MedFunc &Funclet) {
  // The physical ARM return transfers through LR or the saved PC.
  // Only a certified catch projects the continuation in R0 or X0.
  if (Funclet.ExceptionMetadata &&
      (Funclet.ExceptionMetadata->Encoding ==
           ExceptionEncoding::ARM64Unpacked ||
       Funclet.ExceptionMetadata->Encoding ==
           ExceptionEncoding::ARM32Unpacked) &&
      !Funclet.CxxContinuationExitAnalysisComplete)
    return std::nullopt;
  std::set<va_t> Returns;
  std::set<std::tuple<int, int, int>> Followed;
  for (const MedBlock &Block : Funclet.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Dead && Op.Opcode == NdOp::RETURN &&
          (!Op.NumInputs || !reach(Funclet, Op.Inputs[0], Returns, Followed)))
        return std::nullopt;
  return std::vector<va_t>(Returns.begin(), Returns.end());
}
