//===- VMDocumentSources.h - VM statement observations ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use the same lowering-event observers as native HighC navigation. A
/// discarded conversion or an expression that did not survive contributes
/// no evidence. No instruction is attributed by searching the printed C.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_VMDOCUMENTSOURCES_H
#define NEVERD_PIPELINE_VMDOCUMENTSOURCES_H

#include "neverd/Common.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/high/HighSourceMap.h"
#include "neverd/ir/high/MedToHigh.h"

#include <utility>

namespace neverd {
inline void observeVMFunction(MedToHighConverter &High, va_t Entry,
                              HighSourceMap &Sources) {
  High.setObservationReset(
      [&Sources, First = Sources.size()] { Sources.resize(First); });
  High.setStatementObserver(
      [&Sources, Entry](const MedOp &Op, const HighStmt &Stmt) {
        Sources.push_back(
            observeHighStatement(Entry, {Op.Addr, Op.OriginSeq}, Stmt));
      });
  High.setExpressionObserver(
      [&Sources, Entry](const MedOp &Op, const ExprPtr &Expr) {
        if (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::COND_BR)
          if (auto Source =
                  observeHighComputation(Entry, {Op.Addr, Op.OriginSeq}, Expr))
            Sources.push_back(std::move(*Source));
      });
}
} // namespace neverd

#endif // NEVERD_PIPELINE_VMDOCUMENTSOURCES_H
