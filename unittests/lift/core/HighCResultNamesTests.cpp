//===- HighCResultNamesTests.cpp - Locals named after their calls --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// HighC calls what getcount() returns `count`. The results of several such
/// calls share the name only where nothing reads one of them after another is
/// set.
///
//===----------------------------------------------------------------------===//

#include "HighBodyBuilder.h"
#include "gtest/gtest.h"

#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;
using namespace neverd::high_body;

const TypeRef Half = NdType::makeInt(4, false);

ExprPtr local(int Id, TypeRef Type = Word) {
  return Function::variable(MedVar::Temp, Id, 0, std::move(Type));
}
const ExprPtr A = local(1), B = local(2), Left = local(3);

ExprPtr got() { return Function::called("getcount", {}); }
ExprPtr minus(ExprPtr From, uint64_t Value) {
  return Function::step(NdOp::INT_SUB, std::move(From), number(Value));
}

/// Whether both results go by one name in \p F.
bool share(const Function &F) {
  const std::string Source = F.source();
  size_t Named = 0;
  for (llvm::StringRef Line : llvm::split(Source, '\n'))
    Named += Line.trim().starts_with("count = ") && Line.contains("getcount()");
  EXPECT_TRUE(Named == 1 || Named == 2) << Source;
  return Named == 2;
}

/// Runs \p F, f(3, 0): getcount gives 4, 5, 6 and so on, and what use() gets
/// makes the digits of \p Expected.
void expectUses(Function &F, uint64_t Expected) {
  F.returns(Function::called("used", {}));
  F.runs("uint64_t getcount(void) { static uint64_t n = 4; return n++; }"
         "static uint64_t seen;"
         "int use(uint64_t value) { seen = seen * 10 + value; return 0; }"
         "int use_half(uint32_t value) { return use(value); }"
         "uint64_t used(void) { return seen; }"
         "int main(void) { return f(3, 0) != " +
         std::to_string(Expected) + "; }\n");
}

TEST(HighCResultNames, OnlyWhatIsNotReadPastTheOtherSharesAName) {
  for (const bool Again : {false, true}) {
    Function F;
    F.set(A, got()).call("use", {A}).set(B, got()).call("use", {B});
    if (Again)
      F.call("use", {A});
    EXPECT_EQ(share(F), !Again);
    expectUses(F, Again ? 454 : 45);
  }
}

TEST(HighCResultNames, OnlyAReadWidensTheCallResult) {
  Function Narrow;
  Narrow.F.Entry = 0x2000;
  Narrow.F.Name = "narrow";
  Narrow.F.ReturnType = NdType::makeInt(4, true);
  Narrow.F.Params.clear();
  Narrow.call("record", {}).returns(number(0xFFFFFFFF, 4));

  // Eliminating a dead destination leaves an expression statement. Keep
  // its call, but not the integer conversion needed by the second use.
  Function F;
  HighStmt Effect;
  Effect.Kind = StmtKind::ExprStmt;
  Effect.Val = Function::called("narrow", {});
  F.add(std::move(Effect)).returns(Function::called("narrow", {}));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Narrow.F, F.F}, OS, Options));
  EXPECT_NE(Source.find("    narrow();\n"), std::string::npos) << Source;
  source_call_execution_test::compileAndRun(
      Source + R"(
    static int seen;
    int record(void) { ++seen; return 0; }
    int main(void) { return f(0, 0) != UINT32_MAX || seen != 2; }
  )",
      {"-std=c17", "-Werror=unused-value"});
}

TEST(HighCResultNames, ALoopReadsItsVariablesAgain) {
  for (const bool Again : {false, true}) {
    Function F, Loop;
    F.set(A, got()).set(Left, Function::parameter(0));
    (Again ? Loop : F).call("use", {A});
    Loop.set(B, got()).call("use", {B}).set(Left, minus(Left, 1));
    F.loops(Left, Loop);
    EXPECT_EQ(share(F), !Again);
    expectUses(F, Again ? 454647 : 4567);
  }
}

TEST(HighCResultNames, AValueReadsItsVariablesWhereItPrints) {
  // The low half has no variable of its own: it prints behind the second call.
  const ExprPtr Low = local(4, Half);
  for (const bool Again : {false, true}) {
    Function F;
    F.set(A, got())
        .call("use", {A})
        .set(Low,
             Function::step(NdOp::SUBBYTES, Again ? A : Function::parameter(0),
                            number(0), Half))
        .set(B, got())
        .call("use_half", {Low})
        .call("use", {B});
    EXPECT_FALSE(llvm::StringRef(F.source()).contains("t4")) << F.source();
    EXPECT_EQ(share(F), !Again) << F.source();
    expectUses(F, Again ? 445 : 435);
  }
}

TEST(HighCResultNames, ANameHasOneType) {
  for (const bool Alike : {false, true}) {
    const ExprPtr First = Alike ? A : local(1, Half);
    Function F;
    F.set(First, Function::called("a_getcount", {}, First->Type))
        .call(Alike ? "use" : "use_half", {First})
        .set(B, Function::called("b_getcount", {}))
        .call("use", {B})
        .returns(B);
    const std::string Source = F.source();
    EXPECT_TRUE(llvm::StringRef(Source).contains("count = a_getcount()"));
    EXPECT_EQ(llvm::StringRef(Source).contains("count = b_getcount()"), Alike)
        << Source;
    F.runs(std::string(Alike ? "uint64_t" : "uint32_t") +
           " a_getcount(void) { return 1; }"
           "uint64_t b_getcount(void) { return 0x123456789; }"
           "int use(uint64_t value) { return 0; }"
           "int use_half(uint32_t value) { return 0; }"
           "int main(void) { return f(1, 2) != 0x123456789; }\n");
  }
}

TEST(HighCResultNames, AHandlerReadsWhatTheStatementThatRaisedFound) {
  const ExprPtr Always = number(1, 4);
  const Function Uses = Function().set(B, got()).call("use", {B});
  // Where the first result is read, if anywhere.
  enum { Nowhere, InTheHandler, InTheFilter, BehindAnother };
  for (const auto Read : {Nowhere, InTheHandler, InTheFilter, BehindAnother}) {
    SCOPED_TRACE(Read);
    Function F, Handler;
    F.set(A, got()).call("use", {A});
    if (Read != Nowhere && Read != InTheFilter)
      Handler.call("use", {A});
    if (Read == BehindAnother)
      // The inner handler's statements raise into the outer one.
      F.tries(Function().tries(Function().call("raise", {}), Always, Uses),
              Always, Handler);
    else
      F.tries(Uses,
              Read == InTheFilter
                  ? Function::step(NdOp::INT_EQUAL, A, number(4), Half)
                  : Always,
              Handler);
    EXPECT_EQ(share(F), Read == Nowhere);
  }
  // A call that raises sets nothing: the handler reads the first count.
  for (const bool Read : {false, true}) {
    Function F, Handler;
    F.set(A, got()).call("use", {A}).set(B, got()).call("use", {B});
    if (Read)
      Handler.call("use", {A});
    F.tries(Function().set(A, got()).call("use", {A}), Always, Handler);
    EXPECT_EQ(llvm::StringRef(F.source()).count("count = getcount()"),
              Read ? 2u : 3u)
        << F.source();
  }
}

TEST(HighCResultNames, NothingRunsBehindACallThatNeverReturns) {
  for (const bool Returns : {false, true}) {
    Function F;
    F.set(A, got()).call("use", {A}).set(B, got()).call("use", {B});
    F.call(Returns ? "use" : "abort",
           Returns ? std::vector<ExprPtr>{B} : std::vector<ExprPtr>{});
    F.call("use", {A});
    EXPECT_EQ(share(F), !Returns) << F.source();
  }
}

TEST(HighCResultNames, ACallThatReturnsAgainFindsWhatWasSetBehindIt) {
  // setjmp returns from a call that follows the second result. So does a
  // routine only the image tells to be one.
  enum Kind { Never, Named, Within, Known };
  for (const Kind K : {Never, Named, Within, Known}) {
    Function F;
    const ExprPtr Saves =
        Function::called(K == Named || K == Within ? "setjmp" : "save", {A});
    F.set(A, got())
        .set(Left, K == Within ? minus(Saves, 1) : Saves)
        .call("use", {A, Left})
        .set(B, got())
        .call("use", {B});
    F.F.ObjectRegions.emplace().ReturnsAgain = K == Known;
    EXPECT_EQ(share(F), K == Never) << F.source();
  }
}

TEST(HighCResultNames, AnAddressIsReadToWriteThere) {
  for (const bool Again : {false, true}) {
    Function F;
    F.set(A, got()).call("use", {A}).set(B, got()).call("use", {B});
    F.set(Function::load(Again ? A : Function::parameter(1)), number(5));
    EXPECT_EQ(share(F), !Again) << F.source();
  }
}

TEST(HighCResultNames, AParameterKeepsItsName) {
  for (const bool Named : {false, true}) {
    Function F;
    F.F.Params[1].Name = Named ? "count" : "b";
    F.set(A, got()).call("use", {A});
    EXPECT_EQ(llvm::StringRef(F.source()).contains("count = "), !Named)
        << F.source();
    expectUses(F, 4);
  }
}

TEST(HighCResultNames, AJumpNowhereMayGoAnywhere) {
  for (const bool Known : {false, true}) {
    Function F;
    F.set(A, got()).call("use", {A}).set(B, got()).call("use", {B});
    HighStmt Jump;
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = Known ? InvalidVA : 0x2000;
    F.add(Jump);
    EXPECT_EQ(share(F), Known);
  }
}

TEST(HighCResultNames, DroppingThePrimaryResultKeepsTheCounterOutputs) {
  // A dead primary result can leave an expression statement whose register
  // outputs are still read. Both halves must come from the same read.
  Function F;
  const ExprPtr Lo = local(1, Half), Hi = local(2, Half);
  HighStmt Effect;
  Effect.Kind = StmtKind::ExprStmt;
  Effect.Val = Function::called("", {}, NdType::makeVoid());
  Effect.Val->IntrinsicId = Intrinsic::Rdtsc;
  Effect.Val->IntrinsicOutputs = {Lo->Var, Hi->Var};
  F.add(std::move(Effect)).returns(Function::step(NdOp::INT_SUB, Lo, Hi, Half));

  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.EmitIncludes = false;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({F.F}, OS, Options));
  ASSERT_EQ(llvm::StringRef(Source).count("__rdtsc()"), 1u) << Source;

  // Use a deterministic counter on every host.
  Source.replace(Source.find("__rdtsc()"), sizeof("__rdtsc()") - 1, "sample()");
  const std::string Program = R"(
    #include <stdint.h>
    static int reads;
    static uint64_t sample(void) { ++reads; return UINT64_C(0x12345678abcdefff); }
  )" + Source + R"(
    int main(void) { return f(0, 0) != 0x99999987u || reads != 1; }
  )";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(
        Program, {Level, "-std=gnu17", "-Werror=uninitialized"});
}

TEST(HighCResultNames, AnIntrinsicsOutputKeepsItsName) {
  for (const bool Output : {false, true}) {
    Function F;
    F.set(A, got()).call("use", {A});
    ExprPtr Read = Function::called("", {}, NdType::makeVoid());
    Read->IntrinsicId = Intrinsic::Rdtsc;
    Read->IntrinsicOutputs = {(Output ? A : B)->Var, Left->Var};
    F.does(Read).call("use", {Output ? A : B}).call("use", {Left});
    EXPECT_EQ(llvm::StringRef(F.source()).contains("count = "), !Output)
        << F.source();
  }
}

} // namespace
