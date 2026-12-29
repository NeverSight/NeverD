//===- HighExprEvaluation.h - Source operand evaluation --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Evaluation rules for expressions emitted as structured source.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_HIGHEXPREVALUATION_H
#define NEVERD_IR_HIGH_HIGHEXPREVALUATION_H

#include "neverd/ir/high/HighIR.h"

#include <cstddef>
#include <vector>

namespace neverd {
inline bool highOperandMayBeSkipped(const HighExpr &E, size_t Index) {
  return Index != 0 && E.Kind == ExprKind::BinOp &&
         (E.Op == NdOp::SELECT || E.Op == NdOp::BOOL_AND ||
          E.Op == NdOp::BOOL_OR);
}

/// Whether evaluating \p E does something whatever comes of its value: it
/// calls a routine, runs an instruction with an effect of its own, stores, or
/// makes a read that has to happen (HighExpr::SourceObservedLoad).  What only
/// names the machine's state does nothing: a return address, or the way a
/// termination handler was entered.
bool highEvaluationActs(const HighExpr &E);

/// The parts of \p E that do something (highEvaluationActs), each once and in
/// the order their operands stand.  An operand C may skip is no part of its
/// own: the choice it belongs to is.
std::vector<const HighExpr *> highActingParts(const HighExpr &E);
} // namespace neverd

#endif // NEVERD_IR_HIGH_HIGHEXPREVALUATION_H
