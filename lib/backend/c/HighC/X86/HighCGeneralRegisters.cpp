//===- HighCGeneralRegisters.cpp - Definitions without vector registers ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Tells the x64 definitions that Clang can compile with general registers
/// alone, so that a hold in one costs no room for the vector registers
/// (X64GeneralRegisters.h).
//===----------------------------------------------------------------------===//

#include "../../X86/X64GeneralRegisters.h"
#include "../HighCWriter.h"

#include <functional>

namespace neverd {

/// Whether a value of \p Type is in vector registers.
static bool isVectorOrFloating(const TypeRef &Type) {
  return Type &&
         (Type->Kind == NdTypeKind::Float || Type->Kind == NdTypeKind::Vector);
}

llvm::StringSet<> HighCWriter::calledRoutines(const HighFunc &Func) const {
  llvm::StringSet<> Routines;
  const std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (E->Kind == ExprKind::Call && E->IntrinsicId == Intrinsic::None)
      Routines.insert(callIdentifier(*E));
    E->forEachChildExpr(Visit);
  };
  walkStmts(Func.Body,
            [&](const HighStmt &S) { forEachExprAndFilter(S, Visit); });
  return Routines;
}

bool HighCWriter::fitsGeneralRegisters(
    const HighFunc &Func, llvm::ArrayRef<csyntax::Token> Tokens,
    const llvm::StringSet<> &Routines) const {
  if (Opts.TheArch != Arch::X64)
    return false;
  // A routine returns a result wider than a register in XMM0 as well.
  const auto InRegister = [this](const TypeRef &Type) {
    return !Type || (!isVectorOrFloating(Type) &&
                     Type->Size <= getTargetRegInfo(Opts.TheArch).PointerSize);
  };
  if (!InRegister(Func.ReturnType) ||
      llvm::any_of(Func.Params, [](const HighParam &Param) {
        return isVectorOrFloating(Param.Type);
      }))
    return false;
  bool Fits = true;
  const std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!Fits)
      return;
    Fits = !isVectorOrFloating(E->Type) && !isVectorOrFloating(E->CastTo);
    if (E->Kind == ExprKind::BinOp &&
        (E->Op == NdOp::INT_DIV || E->Op == NdOp::INT_SDIV ||
         E->Op == NdOp::INT_REM || E->Op == NdOp::INT_SREM))
      Fits = Fits && InRegister(E->Type);
    if (E->Kind == ExprKind::Call && E->IntrinsicId == Intrinsic::None) {
      Fits = Fits && InRegister(E->Type) && !E->FloatingCallSignature;
      if (const auto &Hint = E->SourceCallHint)
        Fits = Fits && InRegister(Hint->Signature.ReturnType) &&
               llvm::none_of(Hint->Signature.Parameters, [](const auto &P) {
                 return isVectorOrFloating(P.Type);
               });
    }
    E->forEachChildExpr(Visit);
  };
  walkStmts(Func.Body,
            [&](const HighStmt &S) { forEachExprAndFilter(S, Visit); });
  return Fits &&
         c_stub::fitsGeneralRegisters(Tokens, [&](llvm::StringRef Name) {
           return Routines.contains(Name);
         });
}

} // namespace neverd
