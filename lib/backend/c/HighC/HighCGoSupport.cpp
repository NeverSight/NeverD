//===- HighCGoSupport.cpp - Go routines of the C support library ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Declares the Go routines of NeverD's C support library
/// (resources/c-support/neverd_go.h) that a function's C calls, before the
/// function: the closure context Go's internal ABI passes in a register of
/// its own, which translated C keeps in the goroutine's state.
//===----------------------------------------------------------------------===//

#include "HighCWriter.h"

#include "neverd/ir/intrinsics/Intrinsics.h"

#include <functional>

using namespace neverd;

namespace {

/// The Go routines a function's C calls.
struct GoRoutinesCalled {
  bool GetContext = false;
  bool SetContext = false;
};

GoRoutinesCalled goRoutinesCalled(const HighFunc &Func) {
  GoRoutinesCalled Called;
  std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
    Called.GetContext |= E.IntrinsicId == Intrinsic::GoClosureContext;
    Called.SetContext |= E.IntrinsicId == Intrinsic::GoSetClosureContext;
    for (const ExprPtr &Operand : E.Operands)
      if (Operand)
        Visit(*Operand);
    if (E.IndirectTarget)
      Visit(*E.IndirectTarget);
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &Root) {
      if (Root)
        Visit(*Root);
    });
  });
  return Called;
}

} // namespace

void HighCWriter::writeGoSupport(const HighFunc &Func) {
  const GoRoutinesCalled Called = goRoutinesCalled(Func);
  GoSupportWritten = Called.GetContext || Called.SetContext;
  // The support header's own declarations, which a unit that includes it
  // repeats: C allows that, and a closure, which most Go functions call or
  // are, takes two lines rather than the whole interface.
  if (Called.GetContext)
    OS << "void *neverd_go_get_context(void);\n";
  if (Called.SetContext)
    OS << "void neverd_go_set_context(void *context);\n";
}
