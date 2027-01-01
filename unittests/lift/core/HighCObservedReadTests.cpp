//===- HighCObservedReadTests.cpp - Reads that happen for their fault ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A read may matter only because it raises on a bad address. Where nothing
/// else is left of the statement it stood in, HighC prints the read alone.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/ir/high/structure/HighCFSimplifyDetail.h"
#include "HighBodyBuilder.h"
#include "MedBodyBuilder.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/high/HighExprEvaluation.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/med/MedProbingLoads.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;
using high_body::Function;
using high_body::number;
using high_body::Word;

const TypeRef Truth = NdType::makeInt(1, false);

ExprPtr observed(ExprPtr Address, TypeRef Type = Word) {
  ExprPtr E = Function::load(std::move(Address), std::move(Type));
  E->SourceObservedLoad = true;
  return E;
}
ExprPtr isZero(ExprPtr Value) {
  return Function::step(NdOp::INT_EQUAL, std::move(Value), number(0), Truth);
}
ExprPtr both(ExprPtr A, ExprPtr B) {
  return Function::step(NdOp::BOOL_AND, std::move(A), std::move(B), Truth);
}
const ExprPtr A = Function::parameter(0), B = Function::parameter(1);

HighStmt choice(ExprPtr Condition, Function Then) {
  HighStmt S;
  S.Kind = StmtKind::If;
  S.Cond = std::move(Condition);
  S.Body = std::move(Then.F.Body);
  return S;
}
HighStmt choice(ExprPtr Condition, Function Then, Function Else) {
  HighStmt S = choice(std::move(Condition), std::move(Then));
  S.Kind = StmtKind::IfElse;
  S.ElseBody = std::move(Else.F.Body);
  return S;
}

std::vector<const HighExpr *> parts(const ExprPtr &E) {
  EXPECT_EQ(highEvaluationActs(*E), !highActingParts(*E).empty());
  return highActingParts(*E);
}
using Parts = std::vector<const HighExpr *>;

TEST(HighExprEvaluation, AReadThatHasToHappenIsAPartOfItsOwn) {
  EXPECT_EQ(parts(isZero(Function::load(A))), Parts{});
  const ExprPtr First = observed(A), Second = observed(B);
  EXPECT_EQ(parts(First), Parts{First.get()});
  EXPECT_EQ(parts(isZero(First)), Parts{First.get()});
  EXPECT_EQ(parts(high_body::plus(First, high_body::plus(Second, First))),
            (Parts{First.get(), Second.get()}));
  // Its address is worked out with it.
  const ExprPtr Outer = observed(observed(A));
  EXPECT_EQ(parts(isZero(Outer)), Parts{Outer.get()});
}

TEST(HighExprEvaluation, WhatCMaySkipStaysWithWhatChoosesIt) {
  const ExprPtr First = observed(A), Second = observed(B);
  const ExprPtr Skipped = both(A, isZero(Second));
  EXPECT_EQ(parts(isZero(Skipped)), Parts{Skipped.get()});
  const ExprPtr Always = both(isZero(First), B);
  EXPECT_EQ(parts(Always), Parts{First.get()});
  const ExprPtr Either = Function::step(NdOp::SELECT, A, First);
  Either->Operands.push_back(Second);
  EXPECT_EQ(parts(high_body::plus(Either, number(1))), Parts{Either.get()});
}

TEST(HighExprEvaluation, CallsAndInstructionsAct) {
  const ExprPtr Call = Function::called("work", {observed(A)});
  EXPECT_EQ(parts(isZero(Call)), Parts{Call.get()});
  for (const NdOp Op :
       {NdOp::ATOMIC_ADD, NdOp::ATOMIC_XCHG, NdOp::ATOMIC_CMPXCHG}) {
    const ExprPtr Update = Function::step(Op, A, B);
    EXPECT_EQ(parts(isZero(Update)), Parts{Update.get()});
  }
  const ExprPtr Ordered = Function::load(A);
  Ordered->MemoryOrdering = NdMemoryOrdering::Acquire;
  EXPECT_EQ(parts(isZero(Ordered)), Parts{Ordered.get()});

  const ExprPtr Set = Function::step(NdOp::STORE, A, number(1));
  Set->Kind = ExprKind::Store;
  EXPECT_EQ(parts(isZero(Set)), Parts{Set.get()});

  // What only names a state of the machine does nothing.
  for (const char *Name : {"__builtin_return_address", "AbnormalTermination"})
    EXPECT_EQ(parts(isZero(Function::called(Name, {}))), Parts{});
  const auto Instruction = [](Intrinsic Id) {
    ExprPtr E = Function::called("", {A});
    E->IntrinsicId = Id;
    return isZero(E);
  };
  EXPECT_EQ(parts(Instruction(Intrinsic::Pext)), Parts{});
  EXPECT_EQ(parts(Instruction(Intrinsic::GoCurrentGoroutine)), Parts{});
  EXPECT_EQ(parts(Instruction(Intrinsic::ReadCr3)).size(), 1u);
  // Reading a system register may change it.
  ASSERT_FALSE(isSideeffectIntrinsic(Intrinsic::Mrs));
  EXPECT_EQ(parts(Instruction(Intrinsic::Mrs)).size(), 1u);
}

/// Runs f(p, q) of \p Source with a good and a bad address in each place;
/// \p Raises gives, for (good, bad), (bad, good) and (bad, bad), whether the
/// program faults there.
void expectFaults(const std::string &Source, const std::string &Raises) {
#if !defined(_WIN32)
  const std::string Main = R"(
#include <setjmp.h>
#include <signal.h>
static sigjmp_buf back;
static void caught(int signal) { siglongjmp(back, 1); }
static char raises(uint64_t p, uint64_t q) {
  if (sigsetjmp(back, 1)) return 'x';
  ((void (*)(uint64_t, uint64_t))f)(p, q);
  return '-';
}
int main(void) {
  static uint64_t words[4];
  const uint64_t good = (uint64_t)(uintptr_t)words;
  signal(SIGSEGV, caught);
  signal(SIGBUS, caught);
  return raises(good, good) != '-' || raises(good, 16) != ')" +
                           Raises.substr(0, 1) + "' || raises(16, good) != '" +
                           Raises.substr(1, 1) + "' || raises(16, 16) != '" +
                           Raises.substr(2, 1) + "';\n}\n";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        "#define _GNU_SOURCE\n" + Source + Main,
        {Level, "-std=gnu17", "-Wno-deprecated-non-prototype"});
#endif
}

/// How many statements of \p Source only read.
size_t readsIn(llvm::StringRef Source) {
  return Source.count("(void)*(const volatile ");
}

TEST(HighCObservedReads, StackCheckKeepsTheReloadAndFailureEdge) {
  auto Print = [](const Function &Body) {
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({Body.F}, OS, Options));
    return C;
  };
  for (bool SuccessFirst : {false, true}) {
    auto Guard = Function::load(number(0x28));
    Guard->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    auto Test = Function::step(
        SuccessFirst ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, A, Guard, Truth);
    Function Body;
    if (SuccessFirst)
      Body.decides(Test, Function().returns(B)).call("__stack_chk_fail", {});
    else
      Body.decides(Test, Function().call("__stack_chk_fail", {})).returns(B);
    const std::string C = Print(Body);
    SCOPED_TRACE(C);
    const auto Entry = C.find("/* neverd.entry:");
    ASSERT_NE(Entry, std::string::npos);
    const auto Before = llvm::StringRef(C).take_front(Entry);
    const auto After = llvm::StringRef(C).drop_front(Entry);
    EXPECT_TRUE(Before.contains("if (!intact)"));
    EXPECT_EQ(Before.count("__stack_chk_fail();"), 1U);
    EXPECT_EQ(After.count("neverd_check_stack_guard("), 1U);
    EXPECT_EQ(After.count("neverd_mem_load_fs_"), 1U);
    EXPECT_TRUE(After.contains(" == "));
    EXPECT_FALSE(After.contains("if ("));
    EXPECT_LT(After.find("neverd_check_stack_guard("), After.find("return "));

    // A different thread word, or a second action on the failure path,
    // must keep the branch. Neither is part of the stack check idiom.
    Guard->Operands[0] = number(0x30);
    EXPECT_TRUE(llvm::StringRef(Print(Body)).contains("if (a "));
    Guard->Operands[0] = number(0x28);
    HighStmt Note = Function().call("report", {}).F.Body.front();
    auto &Arm = SuccessFirst ? Body.F.Body : Body.F.Body.front().Body;
    Arm.insert(Arm.end() - 1, Note);
    const auto Separate = Print(Body);
    EXPECT_NE(Separate.find("if (a "), std::string::npos);
    EXPECT_LT(Separate.find("report();"),
              Separate.rfind("__stack_chk_fail();"));
  }
}

TEST(HighCObservedReads, DiscardingACopyResultStillCopiesTheBytes) {
  constexpr auto Copy = Intrinsic::X86RepMovsState;
  const auto Descriptor = x86RepDescriptor(Copy, Arch::X64, 1, 8, 0, false);
  ASSERT_TRUE(Descriptor);
  for (bool Used : {false, true}) {
    Function C;
    auto Move = Function::called(
        "move", {A, B, number(3), number(0, 4), number(*Descriptor, 4)});
    Move->IntrinsicId = Copy;
    for (unsigned I = 0; I < x86RepContract(Copy)->auxiliaryOutputs(); ++I)
      Move->IntrinsicOutputs.push_back(
          Function::variable(MedVar::Temp, I)->Var);
    if (Used)
      C.returns(Move);
    else {
      HighStmt S;
      S.Kind = StmtKind::ExprStmt;
      S.Val = Move;
      C.add(std::move(S)).returns(A);
    }
    const auto Source = C.source();
    ASSERT_NE(Source.find("rep movsb"), std::string::npos) << Source;
#if defined(__x86_64__) || defined(_M_X64)
    const std::string Program = Source + R"c(
int main(void) {
  unsigned char dst[5] = {1, 0, 0, 0, 2}, src[3] = {3, 4, 5};
  const uintptr_t from = (uintptr_t)src;
  const uintptr_t result = f(from, (uintptr_t)(dst + 1));
  if (dst[0] != 1 || dst[1] != 3 || dst[2] != 4 || dst[3] != 5 || dst[4] != 2)
    return 1;
  return result != from)c" + (Used ? " + 3" : "") +
                                ";\n}\n";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program, {Level, "-std=gnu17", "-Werror"});
#endif
  }
}

TEST(HighCObservedReads, DiscardedVectorResultStillEvaluatesItsOperand) {
  const TypeRef Bits = NdType::makeInt(16, false);
  for (auto Kind : {StmtKind::ExprStmt, StmtKind::Call, StmtKind::Return}) {
    auto Left = Function::step(NdOp::CONCAT, A,
                               Function::called("sample_word", {}), Bits);
    auto Right = Function::step(NdOp::CONCAT, B, A, Bits);
    auto Pair = Function::called("pair", {Left, Right}, Bits);
    Pair->IntrinsicId = Intrinsic::Punpcklqdq;
    Function C;
    if (Kind == StmtKind::Return)
      C.returns(Function::step(NdOp::SUBBYTES, Pair, number(0)));
    else if (Kind == StmtKind::Call)
      C.does(Pair).returns(number(0));
    else {
      HighStmt S;
      S.Kind = Kind;
      S.Val = Pair;
      C.add(std::move(S)).returns(number(0));
    }
    auto &Statement = C.F.Body.front();
    Statement.Addr = C.F.Entry;
    HighSourceMap Origins = {
        observeHighStatement(C.F.Entry, {Statement.Addr, 0}, Statement)};
    CSourceMap Map;
    Map.HighSources = &Origins;
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    Options.SourceMap = &Map;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({C.F}, OS, Options));
    EXPECT_EQ(Source, C.source());
    ASSERT_FALSE(Map.Anchors.empty());
    const auto Span = Map.Anchors.front().Span;
    ASSERT_LT(Span.Begin, Span.End);
    ASSERT_LE(Span.End, Source.size());
    EXPECT_TRUE(llvm::StringRef(Source)
                    .slice(Span.Begin, Span.End)
                    .contains("sample_word("))
        << Source;
    ASSERT_NE(Source.find("_mm_unpacklo_epi64("), std::string::npos) << Source;
#if defined(__x86_64__) || defined(_M_X64)
    const std::string Program = Source + R"c(
static int reads;
int sample_word(void) { ++reads; return 7; }
int main(void) {
  uint64_t result = f(11, 22);
  return reads != 1 || result != )c" +
                                (Kind == StmtKind::Return ? "7" : "0") +
                                ";\n}\n";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Program, {Level, "-std=gnu17", "-Werror"});
#endif
  }
}

TEST(HighCObservedReads, AConditionThatDecidesNothingStillReads) {
  const auto Is = [](HighStmt S, const std::string &Raises) {
    Function F;
    F.add(std::move(S)).returns(number(3));
    const std::string Source = F.source();
    EXPECT_FALSE(llvm::StringRef(Source).contains("if (")) << Source;
    expectFaults(Source, Raises);
    return Source;
  };
  const std::string One = Is(choice(isZero(observed(A)), {}), "-xx");
  EXPECT_EQ(readsIn(One), 1u) << One;
  EXPECT_EQ(Is(choice(isZero(observed(A)), {}, {}), "-xx"), One);
  const std::string Two =
      Is(choice(isZero(high_body::plus(observed(A), observed(B))), {}), "xxx");
  EXPECT_EQ(readsIn(Two), 2u) << Two;
  const std::string None = Is(choice(isZero(Function::load(A)), {}), "---");
  EXPECT_FALSE(llvm::StringRef(None).contains("*(")) << None;
}

TEST(HighCObservedReads, OnlyTheReadsAWayMakes) {
  // `if (*p == 0 && *q == 0) {}` looks at *q only behind a zero.
  Function F;
  F.add(choice(both(isZero(observed(A)), isZero(observed(B))), {}))
      .returns(number(3));
  expectFaults(F.source(), "xxx");
  Function G;
  G.add(choice(both(Function::step(NdOp::INT_NOTEQUAL, observed(A), number(0),
                                   Truth),
                    isZero(observed(B))),
               {}))
      .returns(number(3));
  expectFaults(G.source(), "-xx");
}

TEST(HighCObservedReads, AChoiceAroundSuchAReadPrints) {
  // `if (p) if (*p == 0) {}`
  for (const bool Observed : {false, true}) {
    Function F, Inner, Other;
    Inner.add(choice(isZero(Observed ? observed(A) : Function::load(A)), {}));
    F.add(choice(A, Inner, Other)).returns(number(3));
    const std::string Source = F.source();
    EXPECT_EQ(llvm::StringRef(Source).contains("if ("), Observed) << Source;
    EXPECT_EQ(readsIn(Source), Observed ? 1u : 0u) << Source;
    expectFaults(Source, Observed ? "-xx" : "---");
  }
}

TEST(HighCObservedReads, AnElseIsNotForgotten) {
  // `if (p) { if (q != 16) {} else *p = 1; }`
  Function F, Inner, Sets;
  Sets.store(A, number(1));
  Inner.add(choice(Function::step(NdOp::INT_NOTEQUAL, B, number(16), Truth), {},
                   Sets));
  F.add(choice(A, Inner)).returns(number(3));
  expectFaults(F.source(), "--x");
}

TEST(HighCObservedReads, AllReadsOfAnElseBelongToIt) {
  // `if (q != 16) *q = 1; else if (q[1] + *p == 0) {}`
  Function Sets, Reads;
  Sets.store(B, number(1));
  Reads.add(choice(isZero(high_body::plus(
                       observed(high_body::plus(B, number(8))), observed(A))),
                   {}));
  for (const bool First : {false, true}) {
    Function F;
    F.add(choice(Function::step(First ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, B,
                                number(16), Truth),
                 First ? Reads : Sets, First ? Sets : Reads))
        .returns(number(3));
    const std::string Source = F.source();
    EXPECT_EQ(readsIn(Source), 2u) << Source;
    expectFaults(Source, "x-x");
  }
}

TEST(HighCObservedReads, StructuringKeepsWhatActs) {
  // `if (*p == 0) {}` and `if (*p == 0) v = 1; else v = 1;`
  for (const bool Observed : {false, true})
    for (const bool Sets : {false, true}) {
      const ExprPtr Test = isZero(Observed ? observed(A) : Function::load(A));
      Function F, One, Other;
      const ExprPtr V = Function::variable(MedVar::Temp, 40, 0, Word);
      if (Sets) {
        One.set(V, number(1));
        Other.set(V, number(1));
      }
      F.add(choice(Test, One, Other));
      F.returns(Sets ? V : number(1));
      structureIfElse(F.F, 4);
      ASSERT_FALSE(F.F.Body.empty());
      EXPECT_EQ(F.F.Body.front().Kind == StmtKind::If ||
                    F.F.Body.front().Kind == StmtKind::IfElse,
                Observed)
          << Sets;
      EXPECT_EQ(F.F.Body.size(), size_t(1) + Sets + Observed) << Observed;
      expectFaults(F.source(), Observed ? "-xx" : "---");
    }
}

MedVar argument(int Index) {
  MedVar V;
  V.Kind = MedVar::Param;
  V.TheArch = Arch::X64;
  V.Id = Index;
  V.Size = 8;
  return V;
}

/// What HighC prints for f(p, q) built in MedIR.
std::string printed(const std::function<void(med_body::Body &)> &Build) {
  med_body::Body B;
  B.Func.Name = "f";
  B.Func.Params = {argument(0), argument(1)};
  Build(B);
  B.add(NdOp::RETURN, med_body::none(), {});
  std::vector<MedFunc> Funcs{B.Func};
  const BinaryImage Image = med_body::image();
  markProbingLoads(Funcs, Image);
  Function F;
  F.F = MedToHighConverter().convert(Funcs.front(), Arch::X64);
  return F.source();
}

TEST(HighCObservedReads, AChoiceBetweenEqualWaysStillReads) {
  using med_body::Body;
  const auto Decides = [](const std::function<void(Body &, bool)> &Way) {
    return printed([&](Body &B) {
      const MedVar Zero = B.add(NdOp::INT_EQUAL, B.value(1),
                                {B.load(argument(0)), med_body::number(0)});
      // The branch leads to the first way.
      const size_t Branch = B.Func.Blocks[B.At].Ops.size();
      B.add(NdOp::COND_BR, med_body::none(), {med_body::number(0), Zero});
      const int Else = B.block({0});
      Way(B, false);
      const int Then = B.block({0});
      B.Func.Blocks[0].Ops[Branch].Inputs[0] =
          med_body::number(B.Func.Blocks[Then].StartAddr);
      Way(B, true);
      B.block({Else, Then});
    });
  };
  const auto Stores = [&](uint64_t One, uint64_t Other) {
    return Decides([=](Body &B, bool Second) {
      B.store(argument(1), med_body::number(Second ? Other : One));
    });
  };
  const std::string Same = Stores(5, 5), Two = Stores(5, 6);
  EXPECT_EQ(llvm::StringRef(Same).count("*(const volatile "), 1u) << Same;
  EXPECT_FALSE(llvm::StringRef(Two).contains("volatile")) << Two;
  expectFaults(Same, "xxx");
  expectFaults(Two, "xxx");

  const std::string Nothing = Decides([](Body &B, bool) {
    B.add(NdOp::COPY, B.value(), {med_body::number(1)});
  });
  EXPECT_EQ(readsIn(Nothing), 1u) << Nothing;
  expectFaults(Nothing, "-xx");
}
} // namespace
