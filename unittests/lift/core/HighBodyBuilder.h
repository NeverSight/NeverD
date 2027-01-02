//===- HighBodyBuilder.h - HighIR functions for unit tests ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Builds a small x64 function in HighIR, one statement after another, prints
/// it as C and runs it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_CORE_HIGHBODYBUILDER_H
#define NEVERD_UNITTESTS_LIFT_CORE_HIGHBODYBUILDER_H

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace neverd::high_body {

inline const TypeRef Word = NdType::makeInt(8, false);

inline ExprPtr number(uint64_t Value, uint16_t Size = 8) {
  return HighExpr::makeConst(Value, Size);
}

/// One function, f(a, b), or statements to put into one.
struct Function {
  HighFunc F;
  DebugContext *Debug = nullptr;
  const BinaryImage *Image = nullptr;
  /// The names and types an analyst gave to places of the frame.
  std::map<int64_t, CEmitterOptions::FrameVariable> Edits;

  Function() {
    F.Name = "f";
    F.Entry = 0x1000;
    F.ReturnType = Word;
    F.Params = {{"a", Word}, {"b", Word}};
  }

  static ExprPtr variable(decltype(MedVar::Kind) Kind, int Id,
                          uint64_t RegOff = 0, TypeRef Type = Word) {
    MedVar V;
    V.Kind = Kind;
    V.Id = Id;
    V.RegOff = RegOff;
    V.Size = Type->Size;
    V.TheArch = Arch::X64;
    return HighExpr::makeVar(V, std::move(Type));
  }
  static ExprPtr parameter(int Index) { return variable(MedVar::Param, Index); }
  static ExprPtr step(NdOp Op, ExprPtr A, ExprPtr B, TypeRef Type = Word) {
    auto E = HighExpr::makeBinop(Op, std::move(A), std::move(B));
    E->Type = std::move(Type);
    return E;
  }
  static ExprPtr load(ExprPtr Address, TypeRef Type = Word) {
    return HighExpr::makeLoad(std::move(Address), std::move(Type));
  }
  static ExprPtr called(const std::string &Name, std::vector<ExprPtr> Args,
                        TypeRef Type = Word) {
    auto E = HighExpr::makeCall(Name, 0, std::move(Args));
    E->Type = std::move(Type);
    return E;
  }

  Function &add(HighStmt S) {
    F.Body.push_back(std::move(S));
    return *this;
  }
  Function &store(ExprPtr Address, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.StoreAddr = std::move(Address);
    S.StoreVal = std::move(Value);
    return add(std::move(S));
  }
  Function &set(ExprPtr Variable, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Dst = std::move(Variable);
    S.Val = std::move(Value);
    return add(std::move(S));
  }
  Function &does(ExprPtr Call) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.CallExpr = std::move(Call);
    return add(std::move(S));
  }
  Function &call(const std::string &Name, std::vector<ExprPtr> Args) {
    return does(called(Name, std::move(Args)));
  }
  Function &returns(ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Return;
    S.RetVal = std::move(Value);
    return add(std::move(S));
  }
  Function &loops(ExprPtr While, Function Body) {
    HighStmt S;
    S.Kind = StmtKind::While;
    S.Cond = std::move(While);
    S.Body = std::move(Body.F.Body);
    return add(std::move(S));
  }

  Function &decides(ExprPtr If, Function Then, Function Else = {}) {
    HighStmt S;
    S.Kind = Else.F.Body.empty() ? StmtKind::If : StmtKind::IfElse;
    S.Cond = std::move(If);
    S.Body = std::move(Then.F.Body);
    S.ElseBody = std::move(Else.F.Body);
    return add(std::move(S));
  }

  /// Runs the one of \p Cases that \p On counts to, or \p Default.
  Function &switches(ExprPtr On, std::vector<Function> Cases,
                     Function Default = {}) {
    HighStmt S;
    S.Kind = StmtKind::Switch;
    S.SwitchExpr = std::move(On);
    for (Function &Case : Cases)
      S.Cases.push_back({S.Cases.size(), std::move(Case.F.Body)});
    S.DefaultBody = std::move(Default.F.Body);
    return add(std::move(S));
  }

  Function &tries(Function Body, ExprPtr Filter, Function Handler) {
    HighStmt S;
    S.Kind = StmtKind::SEHTry;
    S.EHIsReducible = true;
    S.Body = std::move(Body.F.Body);
    S.EHClauses.emplace_back().FilterValue = std::move(Filter);
    S.EHClauseBodies.push_back(std::move(Handler.F.Body));
    return add(std::move(S));
  }

  std::string source(Arch TheArch = Arch::X64) const {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = TheArch;
    Options.Format = BinaryFormat::COFF;
    Options.Image = Image;
    if (!Edits.empty())
      Options.FrameVariables = &Edits;
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options, Debug));
    return Source;
  }

  /// Compiles the function with \p After and runs it.
  void runs(const std::string &After,
            llvm::ArrayRef<llvm::StringRef> Flags = {}) const {
    const std::string Source = source() + "\n" + After;
    for (llvm::StringRef Level : {"-O0", "-O2"}) {
      llvm::SmallVector<llvm::StringRef, 6> Args{
          Level, "-std=gnu17", "-Wno-deprecated-non-prototype"};
      Args.append(Flags.begin(), Flags.end());
      source_call_execution_test::compileAndRun(Source, Args);
    }
  }
};

inline ExprPtr plus(ExprPtr A, ExprPtr B) {
  return Function::step(NdOp::INT_ADD, std::move(A), std::move(B));
}

} // namespace neverd::high_body

#endif // NEVERD_UNITTESTS_LIFT_CORE_HIGHBODYBUILDER_H
