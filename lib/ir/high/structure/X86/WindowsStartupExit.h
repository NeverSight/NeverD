//===- WindowsStartupExit.h - Windows CRT startup scopes -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep both callers of the shared startup exit tail in their original
/// exception scopes after the high-level control flow has been folded.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_HIGH_STRUCTURE_X86_WINDOWSSTARTUPEXIT_H
#define NEVERD_LIB_IR_HIGH_STRUCTURE_X86_WINDOWSSTARTUPEXIT_H

#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/med/X86/WindowsStartup.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace neverd {

inline void restoreWindowsStartupExit(HighFunc &Func,
                                      const WindowsStartup &Plan) {
  auto &Root = Func.Body;
  if (Plan.Inputs.empty() || !Func.ExceptionMetadata ||
      Func.StructuredExceptionRegions != 1)
    return;
  const auto &EH = *Func.ExceptionMetadata;
  const bool Wide = EH.Encoding == ExceptionEncoding::X64UnwindV1;
  const auto Guard = llvm::find_if(Root, [&](const HighStmt &S) {
    return S.Addr == EH.CodeRange.Begin + (Wide ? 27 : 22) &&
           S.Kind == (Wide ? StmtKind::IfElse : StmtKind::If) &&
           S.Body.size() >= 2 && S.Body[1].Kind == StmtKind::SEHTry;
  });
  if (Guard == Root.end())
    return;
  auto &Protected = Guard->Body[1];
  if (Protected.Addr != (Wide ? EH.CodeRange.Begin + 41 : Plan.Lock) ||
      Protected.EHClauses.size() != 1 ||
      Protected.EHClauses.front().Kind != HighEHClauseKind::SEHExcept)
    return;
  const auto Start = Guard + 1;
  const auto Exit = std::find_if(Start, Root.end(), [&](const HighStmt &S) {
    return S.Addr == Plan.Exit;
  });
  if (Start == Exit || Exit == Root.end() || Exit + 1 == Root.end() ||
      (Exit + 1)->Addr != Plan.Exit + (Wide ? 2 : 1))
    return;
  auto IsCall = [](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Call;
  };
  if (!IsCall(*(Exit + 1)) ||
      Exit->Kind != (Wide ? StmtKind::Assign : StmtKind::Store))
    return;
  const auto Reporter = Wide ? Start + 1 : Start;
  if (Reporter >= Exit || !IsCall(*Reporter) ||
      Reporter->Addr != Plan.Report + (Wide ? 5 : 2) ||
      !std::all_of(Reporter + 1, Exit, [](const HighStmt &S) {
        return S.Kind == StmtKind::Assign && S.IsPhiCopy;
      }))
    return;
  if (!Wide) {
    // The initializer can fail before the registration level is set.
    // At level zero, both report and exit execute inside the try. The
    // normal return from main jumps over the report, straight to exit.
    if (!Guard->ElseBody.empty() || Guard->Body.size() != 2 ||
        (Start->Addr != Plan.Report && Start->Addr != Plan.Report + 2) ||
        !EH.Registration)
      return;
    Protected.Body.insert(Protected.Body.end(), Start, Exit + 2);
    return;
  }
  // The second range has the same filter and handler but two different
  // entry points. Separate the statements so neither jump enters a try.
  if (!EH.SEH || EH.SEH->Scopes.size() != 2 || Start->Addr != Plan.Report ||
      !Func.UnstructuredExceptionRegions)
    return;
  if (Start->Kind != StmtKind::Block)
    return;
  const auto &Tail = EH.SEH->Scopes.back();
  auto Part = [&](auto Begin, auto End, va_t Limit) {
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.Addr = Begin->Addr;
    Try.EHRange = {Try.Addr, Limit};
    Try.EHIsReducible = true;
    Try.EHClauses = Protected.EHClauses;
    Try.EHClauseBodies = Protected.EHClauseBodies;
    Try.Body.assign(Begin, End);
    return Try;
  };
  auto Report = Part(Start, Exit, Plan.Exit);
  auto Terminate = Part(Exit, Exit + 2, Tail.GuardedRange.End);
  *Start = std::move(Report);
  *(Start + 1) = std::move(Terminate);
  Root.erase(Start + 2, Exit + 2);
  ++Func.StructuredExceptionRegions;
  --Func.UnstructuredExceptionRegions;
}

} // namespace neverd

#endif // NEVERD_LIB_IR_HIGH_STRUCTURE_X86_WINDOWSSTARTUPEXIT_H
