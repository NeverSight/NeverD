//===- ItaniumHandlerBodiesTests.cpp - Catch bodies from landing pads -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A C++ view spells an Itanium region's clauses as `catch` bodies taken from
/// the landing pad: the pad's code as it runs for each clause's selector.
/// These tests pin the runs that read as handlers, the cleanup scopes a pad's
/// no-match path becomes, and the shapes that keep their pad in place.
///
//===----------------------------------------------------------------------===//

#include "../core/SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/dialect/SourceDialect.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/high/ItaniumHandlers.h"
#include "neverd/loader/ExceptionInfo.h"

#include "llvm/Support/raw_ostream.h"

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd;

constexpr va_t kEntry = 0x401000;
constexpr va_t kCall = kEntry + 0x4;
constexpr va_t kAfter = kEntry + 0x9;
constexpr va_t kPad = kEntry + 0x40;
constexpr va_t kRisky = 0x402000;
constexpr va_t kDtor = 0x402100;
constexpr va_t kBeginCatch = 0x403000;
constexpr va_t kEndCatch = 0x403010;
constexpr va_t kResume = 0x403020;

MedVar var(int Id, uint16_t Size = 8) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = Size;
  V.TheArch = Arch::X64;
  return V;
}

ExprPtr use(int Id, uint16_t Size = 8) {
  return HighExpr::makeVar(var(Id, Size), NdType::makeInt(Size, false));
}

ExprPtr exception() {
  MedVar V;
  V.Kind = MedVar::EHException;
  V.Id = -1;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(8, false));
}

ExprPtr selector() {
  MedVar V;
  V.Kind = MedVar::EHSelector;
  V.Id = -1;
  V.Size = 4;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(4));
}

ExprPtr constant(uint64_t Value, uint16_t Size = 8) {
  auto E = HighExpr::makeConst(Value, Size, ConstantAddressProvenance::Scalar);
  E->Type = NdType::makeInt(Size);
  return E;
}

ExprPtr call(const std::string &Name, va_t Target, std::vector<ExprPtr> Args,
             bool Void = false) {
  auto E = HighExpr::makeCall(Name, Target, std::move(Args));
  E->Type = Void ? NdType::makeVoid() : NdType::makeInt(8, false);
  return E;
}

HighStmt assign(int Id, ExprPtr Value, va_t Addr = 0) {
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.Addr = Addr;
  S.Dst = use(Id);
  S.Val = std::move(Value);
  return S;
}

HighStmt statement(ExprPtr Call, va_t Addr = 0) {
  HighStmt S;
  S.Kind = StmtKind::Call;
  S.Addr = Addr;
  S.CallExpr = std::move(Call);
  return S;
}

HighStmt ret(ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Return;
  S.RetVal = std::move(Value);
  return S;
}

HighStmt anchor(va_t Addr) {
  HighStmt S;
  S.Kind = StmtKind::Block;
  S.Addr = Addr;
  return S;
}

HighStmt branch(ExprPtr Cond, std::vector<HighStmt> Then) {
  HighStmt S;
  S.Kind = StmtKind::If;
  S.Cond = std::move(Cond);
  S.Body = std::move(Then);
  return S;
}

ExprPtr equals(ExprPtr L, uint64_t R) {
  auto E = HighExpr::makeBinop(NdOp::INT_EQUAL, std::move(L), constant(R, 4));
  E->Type = NdType::makeInt(1, false);
  return E;
}

ExprPtr beginCatch(ExprPtr Object) {
  return call("__cxa_begin_catch", kBeginCatch, {std::move(Object)});
}

HighStmt endCatch() {
  return statement(call("__cxa_end_catch", kEndCatch, {}, true));
}

HighStmt resume(ExprPtr Object) {
  auto E = call("_Unwind_Resume", kResume, {std::move(Object)}, true);
  E->DoesNotReturn = true;
  return statement(std::move(E));
}

/// The LSDA of one call site at kCall landing on kPad, whose action chain
/// names \p Filters in order (0 is a cleanup), with a type entry per filter.
ItaniumEHInfo lsda(const std::vector<int64_t> &Filters) {
  ItaniumEHInfo LSDA;
  LSDA.IsCallSiteAddressForm = true;
  ItaniumCallSite Site;
  Site.GuardedRange = {kCall, kAfter};
  Site.LandingPadVA = kPad;
  Site.FirstActionOffset = 0;
  LSDA.CallSites.push_back(Site);
  for (size_t I = 0; I < Filters.size(); ++I) {
    ItaniumAction Action;
    Action.TableOffset = I * 2;
    Action.TypeFilter = Filters[I];
    if (I + 1 < Filters.size())
      Action.NextActionOffset = (I + 1) * 2;
    LSDA.Actions.push_back(Action);
  }
  return LSDA;
}

HighEHClause clause(int64_t Filter, const std::string &TypeName) {
  HighEHClause Clause;
  Clause.Kind = HighEHClauseKind::ItaniumCatch;
  Clause.TypeFilter = Filter;
  Clause.TypeName = TypeName;
  Clause.TypeDescriptorVA = TypeName.empty() ? 0 : 0x404000 + Filter * 0x10;
  Clause.LandingPadVAs = {kPad};
  Clause.HandlerVA = kPad;
  return Clause;
}

/// `try { v1 = risky(); } <clauses>; return v1;` followed by \p Pad.
HighFunc function(const std::vector<HighEHClause> &Clauses,
                  std::vector<HighStmt> Pad,
                  const std::vector<int64_t> &Chain) {
  HighFunc Func;
  Func.Entry = kEntry;
  Func.Name = "guarded";
  Func.ReturnType = NdType::makeInt(8);
  ExceptionFunction EH;
  EH.CodeRange = {kEntry, kPad + 0x40};
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Personality = ExceptionPersonality::GxxPersonalityV0;
  EH.Itanium = lsda(Chain);
  Func.ExceptionMetadata = std::move(EH);
  HighStmt Try;
  Try.Kind = StmtKind::ItaniumTry;
  Try.Addr = kCall;
  Try.EHRange = {kCall, kAfter};
  Try.EHIsReducible = true;
  Try.Body.push_back(assign(1, call("risky", kRisky, {}), kCall));
  Try.EHClauses = Clauses;
  Try.EHClauseBodies.resize(Clauses.size());
  Func.Body.push_back(std::move(Try));
  Func.Body.push_back(ret(use(1)));
  Pad.insert(Pad.begin(), anchor(kPad));
  for (HighStmt &S : Pad)
    Func.Body.push_back(std::move(S));
  return Func;
}

std::string emit(const HighFunc &Func, bool Structured = true) {
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.EmitComments = false;
  Options.StructuredExceptionSyntax = Structured;
  // The plain C view enters pads through the support library, which these
  // functions' ELF x86-64 has.
  if (!Structured)
    Options.Format = BinaryFormat::ELF;
  EXPECT_TRUE(HighCEmitter().emit({Func}, OS, Options));
  OS.flush();
  return Source;
}

/// The definition of `guarded` in \p Source.
std::string body(const std::string &Source) {
  const size_t Begin = Source.find("guarded(void) {");
  return Begin == std::string::npos ? Source : Source.substr(Begin);
}

TEST(ItaniumHandlerBodies, OneClausePadBecomesItsCatch) {
  // L_pad: v2 = __cxa_begin_catch(exc); v3 = *(v2 + 8); __cxa_end_catch();
  //        return -v3;
  std::vector<HighStmt> Pad;
  Pad.push_back(assign(2, beginCatch(exception())));
  Pad.push_back(
      assign(3, HighExpr::makeLoad(
                    HighExpr::makeBinop(NdOp::INT_ADD, use(2), constant(8)),
                    NdType::makeInt(8, false))));
  Pad.push_back(endCatch());
  Pad.push_back(ret(HighExpr::makeBinop(NdOp::INT_SUB, constant(0), use(3))));
  const HighFunc Func =
      function({clause(1, "_ZTISt13runtime_error")}, std::move(Pad), {1});
  const std::string Source = body(emit(Func));
  EXPECT_NE(Source.find("try {"), std::string::npos) << Source;
  EXPECT_NE(Source.find("} catch (std::runtime_error &e) {"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("&e"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__cxa_begin_catch"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("__cxa_end_catch"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("eh_exception"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("L_401040"), std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, AHandlerKeepsTheFunctionsIncomingValues) {
  for (unsigned Shape = 0; Shape != 3; ++Shape) {
    SCOPED_TRACE(Shape);
    auto Param = [](int Id) {
      MedVar V = var(Id);
      V.Kind = MedVar::Param;
      return HighExpr::makeVar(V, NdType::makeInt(8, false));
    };
    ExprPtr Result = Param(0);
    if (Shape == 1)
      Result = use(9);
    else if (Shape == 2)
      Result = HighExpr::makeLoad(
          HighExpr::makeBinop(NdOp::INT_ADD, Param(1), constant(8)),
          NdType::makeInt(8, false));
    auto Func = function(
        {clause(1, "")},
        {statement(beginCatch(exception())), endCatch(), ret(Result)}, {1});
    Func.Params = {{"arg0", NdType::makeInt(8, false)},
                   {"arg1", NdType::makeInt(8, false)}};
    Func.Body.front().Body.front().Val =
        call("risky", kRisky, {Param(0), Param(1)});
    if (Shape == 1)
      Func.Body.insert(
          Func.Body.begin(),
          assign(9, HighExpr::makeBinop(NdOp::INT_ADD, Param(0), constant(17)),
                 kEntry));
    SourceDialectOptions Options;
    Options.Dialect = SourceDialect::Cpp;
    const auto Cpp = spellInDialect(emit(Func), Options);
    ASSERT_TRUE(Cpp.Unread.empty());
    const std::string &Source = Cpp.Text;
    ASSERT_NE(Source.find("catch (...)"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("return;"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("unknown return value"), std::string::npos) << Source;
    const unsigned Expected = Shape == 0 ? 5 : Shape == 1 ? 22 : 43;
    const std::string Oracle = R"(
static bool shouldThrow;
int64_t risky(...) {
  if (shouldThrow) throw 7;
  return 19;
}
int main() {
  uint64_t values[] = {31, 43};
  if (guarded(0, (uintptr_t)values) != 19) return 1;
  shouldThrow = true;
  return guarded(5, (uintptr_t)values) != )" +
                               std::to_string(Expected) + ";\n}\n";
    for (llvm::StringRef Level : {"-O0", "-O2"}) {
      SCOPED_TRACE(Level.str());
      source_call_execution_test::compileAndRun(
          "#include <stdint.h>\n" + Source + Oracle,
          {"--driver-mode=g++", "-x", "c++", "-std=c++17", Level});
    }
  }
}

TEST(ItaniumHandlerBodies, SelectorTestsAreDecidedPerClause) {
  // v6 = exc; v7 = sel;
  // if (v7 == 2) { begin_catch(v6); end_catch(); return 20; }
  // begin_catch(v6); end_catch(); return 10;
  std::vector<HighStmt> Pad;
  Pad.push_back(assign(6, exception()));
  Pad.push_back(assign(7, selector()));
  std::vector<HighStmt> Second;
  Second.push_back(statement(beginCatch(use(6))));
  Second.push_back(endCatch());
  Second.push_back(ret(constant(20)));
  Pad.push_back(branch(equals(use(7, 4), 2), std::move(Second)));
  Pad.push_back(statement(beginCatch(use(6))));
  Pad.push_back(endCatch());
  Pad.push_back(ret(constant(10)));
  const HighFunc Func =
      function({clause(2, "_ZTIi"), clause(1, "")}, std::move(Pad), {2, 1});
  const std::string Source = body(emit(Func));
  const size_t Int = Source.find("} catch (int &) {");
  const size_t All = Source.find("} catch (...) {");
  ASSERT_NE(Int, std::string::npos) << Source;
  ASSERT_NE(All, std::string::npos) << Source;
  EXPECT_NE(Source.find("return 0x14;", Int), std::string::npos) << Source;
  EXPECT_LT(Source.find("return 0x14;", Int), All) << Source;
  EXPECT_NE(Source.find("return 10;", All), std::string::npos) << Source;
  EXPECT_EQ(Source.find("eh_selector"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("v7 =="), std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, ANoMatchCleanupWrapsTheRegion) {
  // The chain ends in a cleanup: with no clause matched the pad destroys an
  // object and resumes.  That is a catch-all around the try that rethrows,
  // and the handler, which an exception it throws must not destroy again,
  // keeps only its own code.
  std::vector<HighStmt> Pad;
  Pad.push_back(assign(6, exception()));
  std::vector<HighStmt> Caught;
  Caught.push_back(statement(beginCatch(use(6))));
  Caught.push_back(endCatch());
  Caught.push_back(ret(constant(7)));
  Pad.push_back(branch(equals(selector(), 1), std::move(Caught)));
  Pad.push_back(statement(call("held_dtor", kDtor, {}, true)));
  Pad.push_back(resume(use(6)));
  const HighFunc Func = function({clause(1, "_ZTIi")}, std::move(Pad), {1, 0});
  const std::string Source = body(emit(Func));
  const size_t Outer = Source.find("try {");
  const size_t Inner = Source.find("try {", Outer + 1);
  const size_t Int = Source.find("} catch (int &) {");
  const size_t Cleanup = Source.find("} catch (...) {");
  ASSERT_NE(Inner, std::string::npos) << Source;
  ASSERT_NE(Int, std::string::npos) << Source;
  ASSERT_NE(Cleanup, std::string::npos) << Source;
  EXPECT_LT(Int, Cleanup) << Source;
  EXPECT_GT(Source.find("held_dtor(", Cleanup), Cleanup) << Source;
  EXPECT_NE(Source.find("throw;", Cleanup), std::string::npos) << Source;
  // The handler does not run the cleanup.
  EXPECT_GT(Source.find("held_dtor("), Cleanup) << Source;
  EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, APadAnotherTryAlsoDispatchesStaysInPlace) {
  // The call site's chain names a clause of an enclosing try, which these
  // handlers do not spell: the region keeps its pad.
  std::vector<HighStmt> Pad;
  Pad.push_back(statement(beginCatch(exception())));
  Pad.push_back(endCatch());
  Pad.push_back(ret(constant(1)));
  const HighFunc Func = function({clause(1, "_ZTIi")}, std::move(Pad), {1, 2});
  const std::string Source = body(emit(Func));
  EXPECT_EQ(Source.find("} catch ("), std::string::npos) << Source;
  EXPECT_NE(Source.find("/* catch ("), std::string::npos) << Source;
  EXPECT_NE(Source.find("__cxa_begin_catch"), std::string::npos) << Source;
  EXPECT_NE(Source.find("L_401040"), std::string::npos) << Source;
}

/// \p Func with an instruction of its own, outside every call-site row,
/// for each call that has none: the C view refuses a function with a call it
/// cannot tell covered or not, and the pads these tests build make such calls.
HighFunc located(HighFunc Func) {
  va_t Next = kPad + 0x20;
  std::function<void(const ExprPtr &)> Locate = [&](const ExprPtr &E) {
    if (E->Kind == ExprKind::Call && !E->CallSiteAddr)
      E->CallSiteAddr = Next++;
    E->forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        Locate(Child);
    });
  };
  walkStmts(Func.Body, [&](HighStmt &S) {
    forEachExpr(S, [&](ExprPtr &E) { Locate(E); });
  });
  return Func;
}

/// A call the instruction at \p Site makes.
ExprPtr callAt(const std::string &Name, va_t Target, va_t Site,
               bool Void = false) {
  ExprPtr E = call(Name, Target, {}, Void);
  E->CallSiteAddr = Site;
  return E;
}

// Only the normal edge can assign or return the bridged value. The pad
// must remain outside its record scope, with both exceptional values saved
// before control reaches the cleanup.
void checkNormalExit(llvm::StringRef C) {
  const auto Invoke = C.find("if (neverd_eh_invoke(");
  const auto Capture = C.find("eh_exception = ", Invoke);
  const auto Normal = C.find("} else {", Capture);
  const auto Copy = C.find("neverd_eh_call.result;", Normal);
  const auto Ret = C.find("return ", Copy);
  const auto Close = C.find("\n        }\n    }", Ret);
  const auto Pad = C.find("L_401040:");
  EXPECT_EQ(C.find("goto L_401040;"), llvm::StringRef::npos) << C.str();
  EXPECT_LT(Invoke, Capture) << C.str();
  EXPECT_LT(Capture, Normal) << C.str();
  EXPECT_LT(Normal, Copy) << C.str();
  EXPECT_LT(Copy, Ret) << C.str();
  EXPECT_LT(Ret, Close) << C.str();
  EXPECT_LT(Close, Pad) << C.str();
  EXPECT_NE(Pad, llvm::StringRef::npos) << C.str();
}

TEST(ItaniumHandlerBodies, PlainCKeepsThePadAndItsUnwinderValues) {
  // C has no catch: the pad stays, labelled, the call that may unwind into it
  // calls through the support routine and reaches it on failure, and the
  // pad's copies of the values the unwinder hands it read them rather than
  // an unknown.
  std::vector<HighStmt> Pad;
  Pad.push_back(assign(6, exception()));
  Pad.push_back(statement(call("held_dtor", kDtor, {}, true)));
  Pad.push_back(resume(use(6)));
  HighFunc Func = function({clause(1, "_ZTIi")}, std::move(Pad), {0});
  // A cleanup-only call site has no region.
  Func.Body.erase(Func.Body.begin());
  Func.Body.insert(Func.Body.begin(),
                   assign(1, callAt("risky", kRisky, kCall), kCall));
  const std::string Source = body(emit(located(Func), /*Structured=*/false));
  EXPECT_NE(Source.find("L_401040:"), std::string::npos) << Source;
  EXPECT_NE(Source.find("neverd_eh_invoke("), std::string::npos) << Source;
  checkNormalExit(Source);
  EXPECT_NE(Source.find("held_dtor("), std::string::npos) << Source;
  EXPECT_NE(Source.find("_Unwind_Resume"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("unknown value"), std::string::npos) << Source;
  // The unit names the support library its bridged call calls into, whether
  // it writes its definitions in turn or, leaving out each that fails, on a
  // writer per definition; one it leaves out calls nothing.
  const auto SupportOf = [&](const HighFunc &Function, bool Refusing) {
    std::set<std::string> Support;
    std::vector<CEmitterOptions::RefusedDefinition> Refused;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    CEmitterOptions Options;
    Options.EmitIncludes = false;
    Options.StructuredExceptionSyntax = false;
    Options.Format = BinaryFormat::ELF;
    Options.SupportFiles = &Support;
    if (Refusing)
      Options.RefusedDefinitions = &Refused;
    EXPECT_TRUE(HighCEmitter().emit({located(Function)}, OS, Options));
    return Support;
  };
  const std::set<std::string> Files{"neverd_eh.h", "neverd_eh_itanium.cpp",
                                    "neverd_eh_x86_64.S"};
  EXPECT_EQ(SupportOf(Func, false), Files);
  EXPECT_EQ(SupportOf(Func, true), Files);
  HighFunc Failed = Func;
  Failed.ConversionFailure = "a test failure";
  EXPECT_TRUE(SupportOf(Failed, true).empty());
}

TEST(ItaniumHandlerBodies, ATargetWithNoTrampolineKeepsThePadReadable) {
  // The plain C of a target the support library implements neverd_eh_invoke
  // for, as i386 ELF, ARM ELF and MinGW-w64's x64 Windows, enters the pad
  // through it; i386 Mach-O, which it has no trampoline for, keeps the
  // readable form, marked analysis-only with the reason, and calls into no
  // support file.
  std::vector<HighStmt> Pad;
  Pad.push_back(assign(6, exception()));
  Pad.push_back(statement(call("held_dtor", kDtor, {}, true)));
  Pad.push_back(resume(use(6)));
  HighFunc Func = function({clause(1, "_ZTIi")}, std::move(Pad), {0});
  Func.Body.erase(Func.Body.begin());
  Func.Body.insert(Func.Body.begin(),
                   assign(1, callAt("risky", kRisky, kCall), kCall));
  const auto Emit = [&](Arch Target, BinaryFormat Format,
                        std::set<std::string> &Support) {
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    CEmitterOptions Options;
    Options.EmitIncludes = false;
    Options.StructuredExceptionSyntax = false;
    Options.TheArch = Target;
    Options.Format = Format;
    Options.SupportFiles = &Support;
    EXPECT_TRUE(HighCEmitter().emit({located(Func)}, OS, Options));
    OS.flush();
    return Text;
  };
  std::set<std::string> Support;
  std::string Source = Emit(Arch::X86, BinaryFormat::ELF, Support);
  EXPECT_NE(Source.find("neverd_eh_invoke("), std::string::npos) << Source;
  EXPECT_EQ(Source.find("neverd.analysis-only"), std::string::npos) << Source;
  EXPECT_EQ(Support, (std::set<std::string>{"neverd_eh.h", "neverd_eh_i386.S",
                                            "neverd_eh_itanium.cpp"}));
  // ARM's EHABI resumes from the frame the unwinder entered the pad in: the
  // pad's _Unwind_Resume goes through the support library.
  Support.clear();
  Source = Emit(Arch::ARM, BinaryFormat::ELF, Support);
  EXPECT_NE(Source.find("neverd_eh_invoke("), std::string::npos) << Source;
  EXPECT_NE(Source.find("neverd_eh_resume((void *)(uintptr_t)("),
            std::string::npos)
      << Source;
  EXPECT_EQ(Support, (std::set<std::string>{"neverd_eh.h", "neverd_eh_arm.S",
                                            "neverd_eh_itanium.cpp"}));
  Support.clear();
  Source = Emit(Arch::X86, BinaryFormat::MachO, Support);
  EXPECT_EQ(Source.find("neverd_eh_invoke("), std::string::npos) << Source;
  EXPECT_NE(Source.find("neverd.analysis-only: recovered C++ exception flow"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("implements no neverd_eh_invoke for x86 Mach-O"),
            std::string::npos)
      << Source;
  EXPECT_TRUE(Support.empty());
  // MinGW-w64 reaches __gxx_personality_v0's rules through SEH.
  Func.ExceptionMetadata->Personality =
      ExceptionPersonality::GxxPersonalitySEH0;
  Support.clear();
  Source = Emit(Arch::X64, BinaryFormat::COFF, Support);
  EXPECT_NE(Source.find("neverd_eh_invoke("), std::string::npos) << Source;
  EXPECT_EQ(Support,
            (std::set<std::string>{"neverd_eh.h", "neverd_eh_itanium.cpp",
                                   "neverd_eh_mingw_x86_64.S"}));
  // Its ELF spelling is no routine an ELF image's pads name.
  Support.clear();
  Source = Emit(Arch::X64, BinaryFormat::ELF, Support);
  EXPECT_NE(Source.find("Windows SEH-based unwinding on x86_64 ELF"),
            std::string::npos)
      << Source;
}

constexpr va_t kOther = kEntry + 0x10;
constexpr va_t kLater = kEntry + 0x20;
constexpr va_t kRisky2 = 0x402200;
constexpr va_t kRelease = 0x402300;

/// Call sites [Site, Site + 5) landing on \p Pad with no action: a pad of 0
/// is none, and kPad's sites only clean up.
ItaniumEHInfo cleanupSites(const std::vector<std::pair<va_t, va_t>> &Sites) {
  ItaniumEHInfo LSDA;
  LSDA.IsCallSiteAddressForm = true;
  for (const auto &[Begin, Pad] : Sites) {
    ItaniumCallSite Site;
    Site.GuardedRange = {Begin, Begin + 5};
    Site.LandingPadVA = Pad;
    LSDA.CallSites.push_back(Site);
  }
  return LSDA;
}

TEST(ItaniumHandlerBodies, BothExitsFromACatchMustProveTheSameCleanup) {
  constexpr va_t During = kPad + 0x10;
  constexpr va_t Leaving = kPad + 0x20;
  constexpr va_t Dtor = kPad + 0x28;
  const auto At = [](HighStmt S, va_t PC) {
    S.Addr = PC;
    S.CallExpr->CallSiteAddr = PC;
    return S;
  };
  const auto Destroy = [&](unsigned Id) {
    return At(statement(call("release", kRelease, {constant(Id)}, true)), Dtor);
  };
  enum class Change {
    None,
    Argument,
    Resume,
    ExtraCaller,
    MissingRelease,
    ReadsRelease
  };
  for (auto Trial :
       {Change::None, Change::Argument, Change::Resume, Change::ExtraCaller,
        Change::MissingRelease, Change::ReadsRelease}) {
    SCOPED_TRACE(static_cast<int>(Trial));
    std::vector<HighStmt> Pad{
        At(statement(beginCatch(exception())), kPad + 1),
        At(statement(call("again", kRisky2, {}, true)), kOther),
        At(endCatch(), kLater), ret(constant(2)), anchor(During)};
    if (Trial == Change::ReadsRelease) {
      Pad[2] = assign(2, Pad[2].CallExpr, kLater);
      Pad[3] = ret(use(2));
    }
    if (Trial != Change::MissingRelease)
      Pad.push_back(At(endCatch(), During + 1));
    Pad.push_back(Destroy(1));
    Pad.push_back(At(
        resume(Trial == Change::Resume ? constant(9) : exception()), Dtor + 5));
    Pad.push_back(anchor(Leaving));
    Pad.push_back(Destroy(Trial == Change::Argument ? 2 : 1));
    Pad.push_back(At(resume(exception()), Dtor + 5));
    auto F = function({clause(1, "")}, std::move(Pad), {1});
    F.Body.front().Body.front().Val->CallSiteAddr = kCall;
    auto &Sites = F.ExceptionMetadata->Itanium->CallSites;
    for (const auto &Site :
         cleanupSites({{kOther, During}, {kLater, Leaving}}).CallSites)
      Sites.push_back(Site);
    if (Trial == Change::ExtraCaller)
      F.Body.insert(F.Body.begin() + 1,
                    At(statement(call("another", kRisky2, {}, true)), kOther));

    attachItaniumHandlerBodies(F);
    const auto &Top = F.Body.front();
    ASSERT_EQ(Top.EHClauses.size(), 1u);
    if (Trial == Change::None) {
      EXPECT_EQ(Top.EHClauses.front().Kind, HighEHClauseKind::CxxCleanup);
      ASSERT_EQ(Top.EHClauseBodies.size(), 1u);
      ASSERT_EQ(Top.EHClauseBodies.front().size(), 1u);
      ASSERT_TRUE(Top.EHClauseBodies.front().front().CallExpr);
      EXPECT_EQ(Top.EHClauseBodies.front().front().CallExpr->CallTarget,
                "release");
    } else {
      EXPECT_EQ(Top.EHClauses.front().Kind, HighEHClauseKind::ItaniumCatch);
      ASSERT_EQ(Top.EHClauseBodies.size(), 1u);
      EXPECT_TRUE(Top.EHClauseBodies.front().empty());
    }
  }
}

/// A function of \p Body followed by the pad at kPad: \p Pad, or by default
/// one that destroys an object and resumes the unwind.
HighFunc cleanupFunction(ItaniumEHInfo LSDA, std::vector<HighStmt> Body,
                         std::vector<HighStmt> Pad = {}) {
  HighFunc Func;
  Func.Entry = kEntry;
  Func.Name = "guarded";
  Func.ReturnType = NdType::makeInt(8);
  ExceptionFunction EH;
  EH.CodeRange = {kEntry, kPad + 0x40};
  EH.ParseStatus = ExceptionParseStatus::Complete;
  EH.Personality = ExceptionPersonality::GxxPersonalityV0;
  EH.Itanium = std::move(LSDA);
  Func.ExceptionMetadata = std::move(EH);
  Func.Body = std::move(Body);
  Func.Body.push_back(anchor(kPad));
  if (Pad.empty()) {
    Pad.push_back(assign(6, exception()));
    Pad.push_back(statement(call("held_dtor", kDtor, {}, true)));
    Pad.push_back(resume(use(6)));
  }
  for (HighStmt &S : Pad)
    Func.Body.push_back(std::move(S));
  return Func;
}

TEST(ItaniumHandlerBodies, AHiddenEntryKeepsItsEmptyStatementOnTheLabel) {
  auto Risk = assign(1, callAt("make", kRisky, kCall), kCall);
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = kPad;
  auto F = cleanupFunction(
      cleanupSites({{kCall, kPad}}),
      {Risk, branch(use(1), {Jump}), ret(use(1))},
      {statement(call("drop", kRelease, {}, true)), resume(exception())});
  const auto C = body(emit(located(F), /*Structured=*/false));
  const llvm::StringRef Text(C);
  EXPECT_EQ(Text.count("L_401040:"), 1u) << C;
  EXPECT_TRUE(Text.contains("L_401040:;\n")) << C;
  EXPECT_LT(C.find("goto L_401040;"), C.find("L_401040:")) << C;
  EXPECT_LT(C.find("L_401040:"), C.find("drop(")) << C;
  EXPECT_LT(C.find("drop("), C.find("_Unwind_Resume(")) << C;
}

TEST(ItaniumHandlerBodies, APadLabelBeforeATestDoesNotOccupyAnArm) {
  for (bool First : {false, true}) {
    auto Test = branch(call("again", kDtor, {}), {anchor(kPad)});
    Test.Kind = StmtKind::IfElse;
    Test.Addr = kPad;
    Test.ElseBody = {statement(call("drop", kRelease, {}, true))};
    if (!First)
      std::swap(Test.Body, Test.ElseBody);
    auto Risk = assign(1, callAt("make", kRisky, kCall), kCall);
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}}), {Risk, ret(use(1))},
                             {resume(exception())});
    F.Body[2] = Test;
    const auto C = body(emit(located(F), false));
    auto Pad = C.find("L_401040:");
    ASSERT_NE(Pad, std::string::npos) << C;
    EXPECT_EQ(C.find("L_401040:", Pad + 1), std::string::npos) << C;
    EXPECT_EQ(C.find("else", Pad), std::string::npos) << C;
    EXPECT_EQ(C.find('!', Pad) < C.find("again("), First) << C;
    EXPECT_LT(Pad, C.find("again(")) << C;
    EXPECT_LT(C.find("again("), C.find("drop(")) << C;
    EXPECT_NE(C.find("drop("), std::string::npos) << C;
  }
}

TEST(ItaniumHandlerBodies, AnUnlabelledCallStillOwnsItsOperandDiagnostic) {
  // Include a local read so the operand has to be evaluated by the
  // caller when it fills the record, rather than inside the thunk.
  auto Arg = HighExpr::makeBinop(NdOp::INT_ADD, use(7), HighExpr::makeUndef(8));
  auto Risk = call("risky", kRisky, {Arg}, true);
  Risk->CallSiteAddr = kCall;
  auto Test = branch(use(7), {statement(Risk)});
  Test.Addr = kEntry + 1;
  auto F = cleanupFunction(
      cleanupSites({{kCall, kPad}}),
      {assign(7, call("seed", kDtor, {}), kEntry), Test, ret(constant(5))});
  const std::string C = body(emit(located(F), false));
  ASSERT_NE(C.find("neverd_eh_invoke("), std::string::npos) << C;
  EXPECT_NE(C.find("no recovered semantics at 0x401004"), std::string::npos)
      << C;
  EXPECT_EQ(C.find("no recovered semantics at 0x401001"), std::string::npos)
      << C;
}

TEST(ItaniumHandlerBodies, OnlyTheNormalEntryCopiesItsValueIntoASharedPad) {
  for (bool Entered : {false, true}) {
    SCOPED_TRACE(Entered);
    std::vector<HighStmt> Body{assign(7, call("seed", kDtor, {}), kEntry)};
    if (Entered) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kAfter;
      Body.push_back(branch(use(7), {Jump}));
    }
    Body.push_back(statement(callAt("act", kRisky, kCall, true), kCall));
    auto Save = assign(7, constant(9), kAfter);
    Save.IsPhiCopy = true;
    Body.push_back(Save);
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}}), std::move(Body),
                             {ret(use(7))});
    const std::string C = body(emit(located(F), false));
    if (Entered) {
      EXPECT_NE(C.find("goto L_401009;"), std::string::npos) << C;
      EXPECT_NE(C.find("goto L_401040;"), std::string::npos) << C;
    } else {
      const auto Success = C.find("if (!neverd_eh_invoke(");
      ASSERT_NE(Success, std::string::npos) << C;
      const auto Copy = C.find(" = 9;", Success);
      EXPECT_LT(Copy, C.find("}", Success)) << C;
      EXPECT_LT(Copy, C.find("L_401040:")) << C;
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, GuardedArmsShareTheExitNotTheirArgumentRecords) {
  // The inner arm has only one record to scope. Folded instructions
  // before and after it have no scope of their own.
  for (bool Entered : {false, true}) {
    SCOPED_TRACE(Entered);
    auto First = statement(callAt("act", kRisky, kCall, true), kCall);
    auto Second = statement(callAt("next", kRisky2, kOther, true), kOther);
    HighStmt Removed;
    Removed.Kind = StmtKind::Nop;
    auto Last = statement(callAt("done", kRelease, kLater, true), kLater);
    auto Inner = branch(use(8), {anchor(kOther - 1), Second, Removed});
    Inner.Kind = StmtKind::IfElse;
    Inner.ElseBody = {Last};
    auto Choose = branch(use(7), {First});
    Choose.Kind = StmtKind::IfElse;
    Choose.ElseBody = {Inner};
    std::vector<HighStmt> Body{assign(7, call("first", kDtor, {}), kEntry),
                               assign(8, call("second", kDtor + 8, {}))};
    if (Entered) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther;
      Body.push_back(branch(use(7), {Jump}));
    }
    Body.push_back(Choose);
    Body.push_back(ret(constant(5)));
    auto F = cleanupFunction(
        cleanupSites({{kCall, kPad}, {kOther, kPad}, {kLater, kPad}}),
        std::move(Body), {ret(constant(7))});
    const std::string C = body(emit(located(F), false));
    EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 3u) << C;
    if (Entered) {
      EXPECT_NE(C.find("goto L_401010;"), std::string::npos) << C;
      EXPECT_EQ(C.find("while (0);"), std::string::npos) << C;
    } else {
      EXPECT_EQ(C.find("goto "), std::string::npos) << C;
      EXPECT_EQ(llvm::StringRef(C).count("break;"), 3u) << C;
      EXPECT_EQ(llvm::StringRef(C).count("while (0);"), 1u) << C;
      EXPECT_EQ(C.find("{\n            {\n"), std::string::npos) << C;
      EXPECT_LT(C.find("while (0);"), C.find("L_401040:")) << C;
    }
  }
}

TEST(ItaniumHandlerBodies,
     OnlyTheFinalUnlabelledBridgeCanUseTheEnclosingBraces) {
  for (bool Loop : {false, true}) {
    SCOPED_TRACE(Loop);
    for (bool Entered : {false, true}) {
      SCOPED_TRACE(Entered);
      auto Work = statement(call("prepare", kRelease, {}, true));
      auto Act = statement(callAt("act", kRisky, kCall, true), kCall);
      auto Arm = branch(call("again", kDtor, {}), {Work, Act});
      if (Loop)
        Arm.Kind = StmtKind::While;
      std::vector<HighStmt> Body;
      if (Entered) {
        HighStmt Jump;
        Jump.Kind = StmtKind::Goto;
        Jump.GotoTarget = kCall;
        Body.push_back(branch(call("bypass", kRisky2, {}), {Jump}));
      }
      Body.push_back(Arm);
      Body.push_back(ret(constant(5)));
      auto F = cleanupFunction(cleanupSites({{kCall, kPad}}), std::move(Body),
                               {ret(constant(7))});
      const auto C = body(emit(located(F), false));
      EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 1u) << C;
      const auto Prepare = C.find("prepare(");
      const auto Record = C.find("struct ", Prepare);
      ASSERT_NE(Prepare, std::string::npos) << C;
      ASSERT_NE(Record, std::string::npos) << C;
      if (Entered) {
        // A declaration cannot serve as the statement after a C label.
        const auto Label = C.find("L_401004:", Prepare);
        ASSERT_LT(Label, Record) << C;
        EXPECT_LT(Label, C.rfind('{', Record)) << C;
      } else {
        EXPECT_LT(C.rfind('{', Record), Prepare) << C;
      }
    }
  }
}

TEST(ItaniumHandlerBodies, TwoRecordsCanUseOneArmWithoutSharingNames) {
  const auto Other = kPad + 16;
  enum class Path { Pair, Reserved, Entry };
  for (auto P : {Path::Pair, Path::Reserved, Path::Entry}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto First = assign(1, callAt("read_slot", kRisky, kCall), kCall);
    auto Next = statement(callAt("commit", kRisky2, kOther, true), kOther);
    auto Ready = statement(call("prepare", kDtor, {}, true));
    const char *Action = P == Path::Reserved ? "eh_call" : "keep";
    auto Save = statement(call(Action, kRelease, {use(1)}, true));
    auto Arm =
        branch(call("selected", kDtor + 8, {}), {Ready, First, Save, Next});
    Arm.Kind = StmtKind::IfElse;
    Arm.ElseBody = {statement(call("other", kDtor + 16, {}, true))};
    std::vector<HighStmt> Calls{Arm, ret(constant(4))};
    if (P == Path::Entry) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther;
      Calls.insert(Calls.begin(),
                   branch(call("direct", kDtor + 24, {}), {Jump}));
    }
    auto F = cleanupFunction(
        cleanupSites({{kCall, kPad}, {kOther, Other}}), std::move(Calls),
        {ret(constant(5)), anchor(Other), ret(constant(6))});
    const auto C = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 2u) << C;
    const auto Start = C.find("prepare(");
    const auto A = C.find("struct ", Start);
    const auto B = C.find("struct ", A + 1);
    const auto Use = C.find(std::string(Action) + "(", A);
    ASSERT_LT(Start, A) << C;
    ASSERT_LT(A, Use) << C;
    ASSERT_LT(Use, B) << C;
    ASSERT_NE(B, std::string::npos) << C;
    EXPECT_LT(C.find("goto L_401040;"), Use) << C;
    EXPECT_LT(B, C.find("goto L_401050;")) << C;
    if (P == Path::Entry) {
      EXPECT_LT(Start, C.rfind('{', A)) << C;
      EXPECT_LT(C.find("L_401010:", Use), C.rfind('{', B)) << C;
      continue;
    }
    EXPECT_LT(C.rfind('{', A), Start) << C;
    EXPECT_LT(C.rfind('{', B), Use) << C;
    const std::string Record = P == Path::Reserved ? "eh_call_2" : "eh_call";
    EXPECT_LT(C.find(" " + Record + " = {", A), Use) << C;
    EXPECT_LT(C.find("&" + Record + ",", A), Use) << C;
    EXPECT_LT(C.find(Record + ".result;", A), Use) << C;
    EXPECT_LT(C.find("void *eh_object;", A), Use) << C;
    EXPECT_LT(C.find("intptr_t eh_kind;", A), Use) << C;
    EXPECT_LT(B, C.find(" neverd_eh_call = {", B)) << C;
    EXPECT_EQ(Text.count(" neverd_eh_call = {"), 1u) << C;
  }
}

TEST(ItaniumHandlerBodies, ABridgeCanShareAStraightTailButNotItsNames) {
  for (bool Conflict : {false, true}) {
    SCOPED_TRACE(Conflict);
    auto Work = statement(call("prepare", kRelease, {}, true));
    auto Act = statement(callAt("act", kRisky, kCall, true), kCall);
    const char *Finish = Conflict ? "neverd_eh_exception" : "finish";
    auto After = statement(call(Finish, kRisky2, {}, true), kOther);
    auto Arm = branch(call("again", kDtor, {}), {Work, Act, After});
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}}),
                             {Arm, ret(constant(5))}, {ret(constant(7))});
    const auto C = body(emit(located(F), false));
    const auto Prepare = C.find("prepare(");
    const auto Record = C.find("struct ", Prepare);
    ASSERT_LT(Prepare, Record) << C;
    ASSERT_NE(Record, std::string::npos) << C;
    const auto End = C.find(std::string(Finish) + "(", Record);
    ASSERT_NE(End, std::string::npos) << C;
    EXPECT_LT(C.find("neverd_eh_invoke(", Record), End) << C;
    if (Conflict)
      EXPECT_LT(Prepare, C.rfind('{', Record)) << C;
    else
      EXPECT_LT(C.rfind('{', Record), Prepare) << C;
  }
}

TEST(ItaniumHandlerBodies, AGuardedTailCanShareTheBridgesScope) {
  enum class Tail { Guard, Choice, Entered, Copy };
  for (Tail Kind : {Tail::Guard, Tail::Choice, Tail::Entered, Tail::Copy}) {
    auto Work = statement(call("prepare", kRelease, {}, true));
    auto Act = statement(callAt("act", kRisky, kCall, true), kCall);
    auto After = statement(call("finish", kRisky2, {}, true), kOther);
    auto Guard = branch(call("ready", kBeginCatch, {}), {After});
    if (Kind == Tail::Choice) {
      Guard.Kind = StmtKind::IfElse;
      Guard.ElseBody = {statement(call("skip", kEndCatch, {}, true))};
    }
    if (Kind == Tail::Copy) {
      auto Save = assign(8, constant(9));
      Save.IsPhiCopy = true;
      Guard.Body.push_back(Save);
    }
    auto Arm = branch(call("again", kDtor, {}), {Work, Act, Guard});
    std::vector<HighStmt> Body;
    if (Kind == Tail::Entered) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther;
      Body.push_back(branch(call("bypass", kDtor + 16, {}), {Jump}));
    }
    Body.insert(Body.end(), {assign(8, constant(3)), Arm, ret(use(8))});
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}}), std::move(Body),
                             {ret(constant(7))});
    const auto C = body(emit(located(F), false));
    const auto Prepare = C.find("prepare(");
    const auto Record = C.find("struct ", Prepare);
    ASSERT_LT(Prepare, Record) << C;
    ASSERT_NE(Record, std::string::npos) << C;
    EXPECT_LT(C.find("neverd_eh_invoke(", Record), C.find("ready(")) << C;
    EXPECT_LT(C.find("ready("), C.find("finish(")) << C;
    EXPECT_EQ(C.rfind('{', Record) < Prepare,
              Kind == Tail::Guard || Kind == Tail::Choice)
        << C;
  }
}

TEST(ItaniumHandlerBodies, AStraightCopyKeepsASeparateSharedExit) {
  auto Work = statement(call("prepare", kDtor + 0x30, {}, true));
  auto Act = statement(callAt("act", kRisky, kCall, true), kCall);
  auto Save = assign(8, constant(9));
  Save.IsPhiCopy = true;
  auto Arm = branch(call("needed", kDtor + 0x40, {}), {Work, Act, Save});
  Arm.Kind = StmtKind::IfElse;
  Arm.ElseBody = {statement(call("observe", kDtor + 0x48, {}, true))};
  auto F = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, kPad}}),
      {assign(8, constant(3)), Arm,
       statement(callAt("read", kRisky2, kOther, true), kOther), ret(use(8))},
      {statement(call("release_one", kDtor, {}, true)), resume(exception())});
  const auto C = body(emit(located(F), false));
  const auto Prepare = C.find("prepare(");
  const auto Record = C.find("struct ", Prepare);
  ASSERT_LT(Prepare, Record) << C;
  ASSERT_NE(Record, std::string::npos) << C;
  EXPECT_LT(C.rfind('{', Record), Prepare) << C;
  const auto SaveAt = C.find(" = 9;");
  const auto Failed = C.find("goto L_401040;", Record);
  EXPECT_LT(Failed, SaveAt) << C;
  EXPECT_LT(C.find('}', Failed), SaveAt) << C;
  EXPECT_LT(SaveAt, C.find("observe(")) << C;
  EXPECT_EQ(llvm::StringRef(C).count(" = 9;"), 1u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("release_one("), 1u) << C;
  const auto Last = C.rfind("neverd_eh_invoke(");
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
  EXPECT_LT(C.find("observe("), Last) << C;
  EXPECT_LT(Last, C.find("return ", Last)) << C;
  EXPECT_LT(C.find("return ", Last), C.find("L_401040:")) << C;
  EXPECT_LT(C.find("L_401040:"), C.find("release_one(")) << C;
}

TEST(ItaniumHandlerBodies, AnEarlierEntryMayHaveItsOwnStatement) {
  constexpr va_t Other = kPad + 0x10;
  for (bool After : {false, true}) {
    for (bool Nested : {false, true}) {
      SCOPED_TRACE(After);
      SCOPED_TRACE(Nested);
      auto Head =
          statement(call("prepare", kDtor + 0x30, {}, true), kEntry + 1);
      auto Act = statement(callAt("act", kRisky, kCall, true), kCall);
      auto Save = assign(8, constant(9), kCall + 1);
      Save.IsPhiCopy = true;
      auto Guard = branch(call("ready", kBeginCatch, {}), {Save});
      auto Arm = branch(call("needed", kDtor + 0x40, {}),
                        {Head, Act, Nested ? Guard : Save});
      Arm.Kind = StmtKind::IfElse;
      Arm.ElseBody = {statement(call("observe", kDtor + 0x48, {}, true))};
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = After ? Save.Addr : Head.Addr;
      auto F = cleanupFunction(
          cleanupSites({{kCall, kPad}, {kOther, Other}, {kLater, Other}}),
          {assign(8, constant(3)),
           branch(call("bypass", kDtor + 0x50, {}), {Jump}), Arm,
           statement(callAt("read", kRisky2, kOther, true), kOther),
           statement(callAt("close", kRelease, kLater, true), kLater),
           ret(use(8))},
          {statement(call("release_one", kDtor, {}, true)), resume(exception()),
           anchor(Other), resume(exception())});
      const auto C = body(emit(located(F), false));
      const auto Prepare = C.find("prepare(");
      const auto Record = C.find("struct ", Prepare);
      ASSERT_LT(Prepare, Record) << C;
      ASSERT_NE(Record, std::string::npos) << C;
      const auto Label = C.find(After ? "L_401005:" : "L_401001:");
      ASSERT_NE(Label, std::string::npos) << C;
      EXPECT_EQ(Label < Prepare, !After) << C;
      EXPECT_EQ(C.rfind('{', Record) < Prepare, !After) << C;
      EXPECT_LT(C.find("_Unwind_Resume("), C.find(" = 9;")) << C;
      EXPECT_LT(C.find(" = 9;"), C.find("observe(")) << C;
      EXPECT_EQ(llvm::StringRef(C).count(" = 9;"), 1u) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, ASuccessCopyCanFollowAPrivateTerminalCleanup) {
  constexpr va_t Other = kPad + 0x10;
  auto Work = statement(call("prepare", kDtor + 0x30, {}, true));
  auto Act = statement(callAt("act", kRisky, kCall, true), kCall);
  auto Save = assign(8, constant(9));
  Save.IsPhiCopy = true;
  auto Arm = branch(call("needed", kDtor + 0x40, {}), {Work, Act, Save});
  Arm.Kind = StmtKind::IfElse;
  Arm.ElseBody = {statement(call("observe", kDtor + 0x48, {}, true))};
  auto F = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, Other}, {kLater, Other}}),
      {assign(8, constant(3)), Arm,
       statement(callAt("read", kRisky2, kOther, true), kOther),
       statement(callAt("close", kRelease, kLater, true), kLater), ret(use(8))},
      {statement(call("release_one", kDtor, {}, true)), resume(exception()),
       anchor(Other), statement(call("other_release", kDtor + 24, {}, true)),
       resume(exception())});
  const auto C = body(emit(located(F), false));
  const auto Prepare = C.find("prepare(");
  const auto Record = C.find("struct ", Prepare);
  const auto SaveAt = C.find(" = 9;");
  ASSERT_NE(SaveAt, std::string::npos) << C;
  EXPECT_LT(Prepare, Record) << C;
  EXPECT_LT(C.rfind('{', Record), Prepare) << C;
  EXPECT_LT(Record, C.find("release_one(")) << C;
  EXPECT_LT(C.find("_Unwind_Resume("), SaveAt) << C;
  EXPECT_LT(SaveAt, C.find("observe(")) << C;
  EXPECT_EQ(llvm::StringRef(C).count(" = 9;"), 1u) << C;
}

TEST(ItaniumHandlerBodies, SavingAPadValueDoesNotNestTheLastCallInTheArm) {
  for (bool Before : {false, true}) {
    SCOPED_TRACE(Before);
    auto Save = assign(8, constant(9));
    Save.IsPhiCopy = true;
    auto Last = statement(callAt("next", kRisky2, kOther, true), kOther);
    auto Arm = branch(use(7), {Last, Save});
    if (Before)
      std::swap(Arm.Body.front(), Arm.Body.back());
    auto F = cleanupFunction(
        cleanupSites({{kCall, kPad}, {kOther, kPad}}),
        {assign(7, call("seed", kDtor, {}), kEntry), assign(8, constant(3)),
         statement(callAt("act", kRisky, kCall, true), kCall), Arm,
         ret(use(8))},
        {ret(use(8))});
    const std::string C = body(emit(located(F), false));
    EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("break;"), 2u) << C;
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    const auto Arg = C.rfind("struct ", C.rfind("neverd_eh_invoke("));
    const auto SaveAt = C.find(" = 9;");
    ASSERT_NE(Arg, std::string::npos) << C;
    ASSERT_NE(SaveAt, std::string::npos) << C;
    if (Before) {
      EXPECT_LT(SaveAt, Arg) << C;
      EXPECT_LT(C.rfind('{', Arg), SaveAt) << C;
    } else {
      EXPECT_LT(C.rfind("break;"), SaveAt) << C;
      EXPECT_LT(C.find("}", C.find("}", C.rfind("break;")) + 1), SaveAt) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, AGuardAndTheNormalPathSkipTheSameHandler) {
  for (bool Same : {false, true}) {
    SCOPED_TRACE(Same);
    auto F = function({}, {assign(6, exception()), resume(use(6))}, {0});
    F.ExceptionMetadata->Itanium =
        cleanupSites({{kCall, kPad}, {kOther, kPad}});
    auto &Try = F.Body.front();
    Try.EHRange.End = kOther + 5;
    Try.Body.front().Val = callAt("risky", kRisky, kCall);
    HighStmt Leave;
    Leave.Kind = StmtKind::Goto;
    Leave.GotoTarget = Same ? kPad + 16 : kPad + 8;
    Try.Body.push_back(branch(use(1), {Leave}));
    Try.Body.push_back(
        statement(callAt("second", kRisky2, kOther, true), kOther));
    Leave.GotoTarget = kPad + 16;
    F.Body[1] = Leave;
    if (!Same) {
      F.Body.push_back(anchor(kPad + 8));
      F.Body.push_back(ret(constant(5)));
    }
    F.Body.push_back(anchor(kPad + 16));
    F.Body.push_back(ret(constant(9)));
    const auto C = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(Text.count("eh_exception = "), 2u) << C;
    if (!Same) {
      EXPECT_EQ(Text.count("goto L_401040;"), 2u) << C;
      EXPECT_EQ(Text.count("goto L_401048;"), 1u) << C;
      EXPECT_EQ(Text.count("break;"), 0u) << C;
      continue;
    }
    EXPECT_EQ(Text.count("goto L_401040;"), 0u) << C;
    EXPECT_EQ(Text.count("goto L_401050;"), 2u) << C;
    EXPECT_EQ(Text.count("break;"), 2u) << C;
    const auto Guard = C.find("goto L_401050;");
    EXPECT_LT(C.find("break;"), Guard) << C;
    EXPECT_LT(Guard, C.rfind("neverd_eh_invoke(")) << C;
    EXPECT_LT(C.rfind("break;"), C.rfind("goto L_401050;")) << C;
    EXPECT_LT(C.rfind("goto L_401050;"), C.find("} while (0);")) << C;
    EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
    EXPECT_LT(C.find("L_401040:"), C.find("L_401050:")) << C;
    EXPECT_NE(C.find("L_401050:"), std::string::npos) << C;
  }
}

TEST(ItaniumHandlerBodies, SuccessWorkInTheTryIsNotPartOfTheCallRecord) {
  for (bool Labelled : {false, true}) {
    SCOPED_TRACE(Labelled);
    auto F = function({}, {assign(6, exception()), resume(use(6))}, {0});
    auto &Try = F.Body.front();
    Try.Body.front().Val = callAt("risky", kRisky, kCall);
    Try.Body.push_back(
        statement(call("on_success", kRelease, {use(1)}, true), kLater));
    if (Labelled) {
      HighStmt Leave;
      Leave.Kind = StmtKind::Goto;
      Leave.GotoTarget = kLater;
      F.Body.insert(
          F.Body.begin(),
          {assign(1, constant(9)), branch(call("bypass", kDtor, {}), {Leave})});
    }
    const auto C = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 1u) << C;
    EXPECT_EQ(Text.count("on_success("), 1u) << C;
    if (Labelled) {
      EXPECT_EQ(Text.count("goto L_401040;"), 1u) << C;
      EXPECT_EQ(Text.count("break;"), 0u) << C;
      continue;
    }
    EXPECT_EQ(Text.count("goto "), 0u) << C;
    EXPECT_EQ(Text.count("break;"), 1u) << C;
    EXPECT_LT(C.find("eh_exception = "), C.find("break;")) << C;
    EXPECT_LT(C.find("break;"), C.find("neverd_eh_call.result;")) << C;
    EXPECT_LT(C.find("}", C.find("neverd_eh_call.result;")),
              C.find("on_success("))
        << C;
    EXPECT_LT(C.find("on_success("), C.find("return ")) << C;
    EXPECT_LT(C.find("return "), C.find("} while (0);")) << C;
    EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
  }
}

TEST(ItaniumHandlerBodies, OnlySuccessSeesTheLastAssignmentInsideTheTry) {
  for (bool Available : {false, true}) {
    SCOPED_TRACE(Available);
    auto F = function({},
                      {assign(6, exception()),
                       statement(call("failed", kRelease, {use(7)}, true)),
                       resume(use(6))},
                      {0});
    auto &Try = F.Body.front();
    Try.Body.front().Val = callAt("risky", kRisky, kCall);
    Try.Body.push_back(
        assign(7, Available ? constant(37) : HighExpr::makeUndef(8)));
    F.Body[1] = ret(call("consume", kDtor, {use(7)}));
    F.Body[1].Addr = kLater;
    F.Body.insert(F.Body.begin(),
                  assign(7, Available ? HighExpr::makeUndef(8) : constant(11)));

    const auto Source = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef C(Source);
    const auto Success = C.find("consume(");
    const auto Leave = C.find("} while (0);");
    const auto Handler = C.find("failed(");
    ASSERT_LT(C.find("break;"), Success) << Source;
    ASSERT_LT(Success, Leave) << Source;
    ASSERT_LT(Leave, Handler) << Source;
    ASSERT_NE(Handler, llvm::StringRef::npos) << Source;
    const auto Read = C.slice(Success, C.find(';', Success));
    EXPECT_EQ(Read.contains("__builtin_trap"), !Available) << Source;
    EXPECT_FALSE(Read.contains("_known")) << Source;
    EXPECT_EQ(Read.contains("t7"), Available) << Source;
    // In particular, a failed call never made the new assignment.
    const auto Unwind = C.slice(Handler, C.find(';', Handler));
    // When success clears the flag, the incoming value was known.
    // In the opposite direction only success has the new value.
    EXPECT_EQ(Unwind.contains("_known"), Available) << Source;
    EXPECT_EQ(Unwind.contains("__builtin_trap"), Available) << Source;
    if (!Available)
      EXPECT_EQ(Unwind, "failed(t7)") << Source;
  }
}

TEST(ItaniumHandlerBodies, AContinuationDoesNotInheritTheTryAddress) {
  for (bool Work : {false, true}) {
    SCOPED_TRACE(Work);
    for (va_t Address : {va_t{0}, kLater}) {
      SCOPED_TRACE(Address);
      auto F = function({}, {assign(6, exception()), resume(use(6))}, {0});
      auto &Try = F.Body.front();
      Try.Body.front().Val = callAt("risky", kRisky, kCall);
      if (Work)
        Try.Body.push_back(statement(
            call("inside", kRelease, {HighExpr::makeUndef(8)}, true)));
      F.Body[1] = ret(call("outside", kDtor, {HighExpr::makeUndef(8)}));
      F.Body[1].Addr = Address;
      const auto C = body(emit(located(F), /*Structured=*/false));
      const llvm::StringRef Text(C);
      EXPECT_EQ(Text.count("no recovered semantics at 0x401004"),
                Work ? 1u : 0u)
          << C;
      EXPECT_EQ(Text.count(Address ? "no recovered semantics at 0x401020"
                                   : "no recovered semantics at 0x0"),
                1u)
          << C;
    }
  }
}

TEST(ItaniumHandlerBodies, OneBridgedCallNeedsOnlyItsRecordScope) {
  auto Func = function({}, {assign(6, exception()), resume(use(6))}, {0});
  Func.Body.front().Body.front().Val = callAt("risky", kRisky, kCall);
  const std::string C = body(emit(located(Func), /*Structured=*/false));
  EXPECT_NE(C.find("/* Itanium try "), std::string::npos) << C;
  EXPECT_EQ(C.find("    {\n        {\n"), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 1u) << C;
  checkNormalExit(C);
  EXPECT_NE(C.find("neverd_eh_call.result;"), std::string::npos) << C;
}

TEST(ItaniumHandlerBodies, ANormalExitCannotSwallowAnotherEntry) {
  auto Source = [&](bool Labelled) {
    auto Risk = assign(1, callAt("risky", kRisky, kCall), kCall);
    auto Success =
        statement(call("on_success", kRelease, {use(1)}, true), kLater);
    std::vector<HighStmt> Body;
    if (Labelled) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kLater;
      HighStmt If;
      If.Kind = StmtKind::If;
      If.Cond = use(3);
      If.Body = {Jump};
      Body = {assign(1, constant(9)), assign(3, constant(0)), If};
    }
    Body.insert(Body.end(), {Risk, Success, ret(use(1))});
    return body(emit(located(cleanupFunction(cleanupSites({{kCall, kPad}}),
                                             std::move(Body))),
                     /*Structured=*/false));
  };
  const auto Direct = Source(false);
  checkNormalExit(Direct);
  EXPECT_LT(Direct.find("} else {"), Direct.find("on_success(")) << Direct;
  EXPECT_LT(Direct.find("on_success("), Direct.find("return ")) << Direct;
  EXPECT_EQ(llvm::StringRef(Direct).count("on_success("), 1u) << Direct;
  const auto Entered = Source(true);
  EXPECT_NE(Entered.find("goto L_401040;"), std::string::npos) << Entered;
  EXPECT_NE(Entered.find("L_401020:"), std::string::npos) << Entered;
  EXPECT_LT(Entered.find("L_401020:"), Entered.find("on_success(")) << Entered;
}

TEST(ItaniumHandlerBodies, ACompletedCallCanResumeAnEarlierUnwind) {
  auto Risk = assign(1, callAt("risky", kRisky, kCall), kCall);
  auto Func =
      cleanupFunction(cleanupSites({{kCall, kPad}}), {Risk, resume(use(1))});
  const auto C = body(emit(located(Func), /*Structured=*/false));
  const auto Normal = C.find("} else {");
  const auto Resume = C.find("_Unwind_Resume(", Normal);
  const auto Pad = C.find("L_401040:");
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_LT(C.find("eh_exception = "), Normal) << C;
  EXPECT_LT(Normal, C.find("neverd_eh_call.result;")) << C;
  EXPECT_LT(C.find("neverd_eh_call.result;"), Resume) << C;
  EXPECT_LT(Resume, Pad) << C;
  EXPECT_NE(Pad, std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("_Unwind_Resume("), 2u) << C;
}

TEST(ItaniumHandlerBodies, ADifferentPadInTheFirstArmKeepsTheLaterGroup) {
  constexpr va_t Outer = kPad + 16, Back = kOther + 8;
  constexpr va_t Second = kLater + 8, Third = Second + 8;
  auto Invoke = [&](const char *Name, va_t Addr) {
    return statement(callAt(Name, kRisky + Addr - kEntry, Addr, true), Addr);
  };
  // The arm ends on the same pad as the following calls. Only
  // the middle call in the arm goes elsewhere.
  auto Arm = branch(use(1), {Invoke("first", kCall), Invoke("other", kOther),
                             Invoke("back", Back), ret(constant(0))});
  auto Sites = cleanupSites({{kCall, kPad},
                             {kOther, Outer},
                             {Back, kPad},
                             {kLater, kPad},
                             {Second, kPad},
                             {Third, kPad}});
  auto Func = cleanupFunction(
      std::move(Sites),
      {assign(1, constant(1)), Arm, Invoke("later", kLater),
       Invoke("second", Second), Invoke("third", Third), ret(constant(1))},
      {statement(call("cleanup", kDtor, {}, true)), anchor(Outer),
       resume(exception())});
  const auto C = body(emit(located(Func), /*Structured=*/false));
  const llvm::StringRef Text(C);
  EXPECT_EQ(Text.count("neverd_eh_invoke("), 6u) << C;
  EXPECT_EQ(Text.count("goto L_401040;"), 2u) << C;
  EXPECT_EQ(Text.count("goto L_401050;"), 1u) << C;
  EXPECT_EQ(Text.count("break;"), 3u) << C;
  EXPECT_LT(C.find("goto L_401050;"), C.find("do {")) << C;
  EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
  EXPECT_LT(C.find("L_401040:"), C.find("cleanup(")) << C;
  EXPECT_LT(C.find("cleanup("), C.find("L_401050:")) << C;
}

TEST(ItaniumHandlerBodies, AGuardedStepCanLeaveAStraightGroup) {
  constexpr va_t Outer = kPad + 16;
  auto Source = [&](va_t Middle) {
    auto A = statement(callAt("first", kRisky, kCall, true), kCall);
    auto B = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto C = statement(callAt("last", kRelease, kLater, true), kLater);
    auto Sites =
        cleanupSites({{kCall, Outer}, {kOther, Middle}, {kLater, Outer}});
    auto Arm = branch(use(1), {A, branch(call("allowed", kDtor, {}), {B}), C});
    auto F = cleanupFunction(std::move(Sites),
                             {assign(1, constant(1)), Arm, ret(constant(0))},
                             {statement(call("release", kBeginCatch, {}, true)),
                              anchor(Outer), resume(exception())});
    return body(emit(located(F), /*Structured=*/false));
  };
  const auto C = Source(Outer);
  const llvm::StringRef Code(C);
  EXPECT_EQ(Code.count("neverd_eh_invoke("), 3u) << C;
  EXPECT_EQ(Code.count("if (eh_landed) break;"), 2u) << C;
  EXPECT_LT(C.rfind("if (eh_landed) break;"),
            C.rfind("eh_landed = neverd_eh_invoke("))
      << C;
  EXPECT_EQ(Code.count("goto L_401050;"), 1u) << C;
  EXPECT_EQ(Code.count("allowed("), 1u) << C;
  EXPECT_LT(C.find("if (eh_landed) break;"), C.find("allowed(")) << C;
  EXPECT_LT(C.find("allowed("), C.rfind("if (eh_landed) break;")) << C;
  const auto Other = Source(kPad);
  EXPECT_EQ(llvm::StringRef(Other).count("goto L_401040;"), 1u) << Other;
  EXPECT_EQ(llvm::StringRef(Other).count("goto L_401050;"), 2u) << Other;
  EXPECT_EQ(Other.find("eh_landed"), std::string::npos) << Other;
}

TEST(ItaniumHandlerBodies, OnlyTheFinishedArmOmitsItsLastBreak) {
  constexpr va_t Outer = kPad + 16;
  for (bool WorkOnLeft : {false, true}) {
    SCOPED_TRACE(WorkOnLeft);
    auto A = statement(callAt("first", kRisky, kCall, true), kCall);
    auto B = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto C = statement(callAt("last", kRelease, kLater, true), kLater);
    auto Choose = branch(call("take", kDtor, {}), {B});
    Choose.Kind = StmtKind::IfElse;
    Choose.ElseBody = {C};
    auto &Work = WorkOnLeft ? Choose.Body : Choose.ElseBody;
    Work.push_back(statement(call("save", kBeginCatch, {}, true)));
    auto F = cleanupFunction(
        cleanupSites({{kCall, Outer}, {kOther, Outer}, {kLater, Outer}}),
        {assign(1, constant(1)), branch(use(1), {A, Choose}), ret(constant(0))},
        {statement(call("cleanup", kDtor, {}, true)), anchor(Outer),
         resume(exception())});
    const auto Text = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef Code(Text);
    EXPECT_EQ(Code.count("eh_landed = neverd_eh_invoke("), 3u) << Text;
    EXPECT_EQ(Code.count("if (eh_landed) break;"), 2u) << Text;
    EXPECT_EQ(Code.count("goto L_401050;"), 1u) << Text;
    const auto Choice = Text.find("take(");
    const auto Split = Text.find("} else {", Choice);
    const auto Stop = Text.rfind("if (eh_landed) break;");
    const auto Save = Text.find("save(");
    ASSERT_NE(Split, std::string::npos) << Text;
    EXPECT_LT(Text.find("if (eh_landed) break;"), Choice) << Text;
    EXPECT_LT(Choice, Stop) << Text;
    EXPECT_EQ(Stop < Split, WorkOnLeft) << Text;
    EXPECT_LT(Stop, Save) << Text;
    EXPECT_LT(Save, Text.find("} while (0);")) << Text;
    EXPECT_LT(Text.find("} while (0);"), Text.find("if (eh_landed) {")) << Text;
  }
}

TEST(ItaniumHandlerBodies, BothArmsMustAgreeOnTheSharedLanding) {
  constexpr va_t Outer = kPad + 16;
  auto Source = [&](va_t LastPad, bool Entered, bool Plain = false) {
    auto A = statement(callAt("first", kRisky, kCall, true), kCall);
    auto B = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto C = statement(callAt("last", kRelease, kLater, true), kLater);
    auto Sites =
        cleanupSites({{kCall, Outer}, {kOther, Outer}, {kLater, LastPad}});
    auto Decide = branch(call("take", kDtor, {}), {B});
    Decide.Kind = StmtKind::IfElse;
    Decide.ElseBody = {C};
    if (Plain) {
      Decide.ElseBody = {assign(3, constant(1))};
      Sites = cleanupSites({{kCall, Outer}, {kOther, Outer}});
    }
    std::vector<HighStmt> Body;
    if (Entered) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kLater;
      Body = {assign(3, constant(0)), branch(use(3), {Jump})};
    }
    Body.insert(Body.end(), {assign(1, constant(1)),
                             branch(use(1), {A, Decide}), ret(constant(0))});
    auto F = cleanupFunction(std::move(Sites), std::move(Body),
                             {statement(call("release", kBeginCatch, {}, true)),
                              anchor(Outer), resume(exception())});
    return body(emit(located(F), /*Structured=*/false));
  };
  const auto C = Source(Outer, false);
  const llvm::StringRef Code(C);
  EXPECT_EQ(Code.count("neverd_eh_invoke("), 3u) << C;
  EXPECT_EQ(Code.count("if (eh_landed) break;"), 1u) << C;
  EXPECT_LT(C.rfind("if (eh_landed) break;"),
            C.rfind("eh_landed = neverd_eh_invoke("))
      << C;
  EXPECT_EQ(Code.count("goto L_401050;"), 1u) << C;
  EXPECT_EQ(Code.count("take("), 1u) << C;
  EXPECT_LT(C.find("if (eh_landed) break;"), C.find("take(")) << C;
  const auto Second = C.find("neverd_eh_invoke(", C.find("take("));
  const auto Alternate = C.find("} else {", Second);
  EXPECT_LT(Second, Alternate) << C;
  EXPECT_LT(Alternate, C.rfind("neverd_eh_invoke(")) << C;
  EXPECT_LT(C.rfind("if (eh_landed) break;"), C.find("goto L_401050;")) << C;

  const auto Plain = Source(Outer, false, true);
  EXPECT_EQ(llvm::StringRef(Plain).count("neverd_eh_invoke("), 2u) << Plain;
  EXPECT_EQ(llvm::StringRef(Plain).count("if (eh_landed) break;"), 0u) << Plain;
  for (bool Entered : {false, true}) {
    const auto Other = Source(Entered ? Outer : kPad, Entered);
    EXPECT_EQ(llvm::StringRef(Other).count("neverd_eh_invoke("), 3u) << Other;
    EXPECT_EQ(Other.find("eh_landed"), std::string::npos) << Other;
    EXPECT_EQ(llvm::StringRef(Other).count("goto L_401050;"), Entered ? 3u : 2u)
        << Other;
    if (!Entered)
      EXPECT_NE(Other.find("goto L_401040;"), std::string::npos) << Other;
  }
}

TEST(ItaniumHandlerBodies, OnlyAPrintedFinalResultNeedsABreak) {
  constexpr va_t Outer = 0x401050;
  for (bool ReadKind : {false, true}) {
    SCOPED_TRACE(ReadKind);
    for (bool Used : {false, true}) {
      SCOPED_TRACE(Used);
      auto A = statement(callAt("first", kRisky, kCall, true), kCall);
      auto B = assign(7, callAt("last", kRisky2, kOther, !Used), kOther);
      auto End = ReadKind
                     ? ret(call("recover", kRelease, {exception(), selector()}))
                     : resume(exception());
      auto F = cleanupFunction(
          cleanupSites({{kCall, Outer}, {kOther, Outer}}),
          {assign(1, constant(1)), assign(7, constant(0)),
           branch(use(1), {A, B}),
           ret(call("normal", kBeginCatch, {Used ? use(7) : constant(1)}))},
          {statement(call("cleanup", kDtor, {}, true)), anchor(Outer), End});
      const auto Text = body(emit(located(F), /*Structured=*/false));
      const llvm::StringRef C(Text);
      if (!Used) {
        EXPECT_EQ(C.count("eh_landed = neverd_eh_invoke("), 2u) << Text;
        EXPECT_EQ(C.count("if (!eh_landed) {"), 1u) << Text;
        EXPECT_EQ(C.count("if (eh_landed) {"), 1u) << Text;
        EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
        EXPECT_EQ(C.count(" = (intptr_t)eh_object;"), 1u) << Text;
        EXPECT_EQ(C.count(" = eh_kind;"), ReadKind ? 1u : 0u) << Text;
        EXPECT_FALSE(C.contains("break;")) << Text;
        EXPECT_FALSE(C.contains("do {")) << Text;
        EXPECT_FALSE(C.contains(".result")) << Text;
        EXPECT_LT(C.find("eh_landed = neverd_eh_invoke("),
                  C.find("if (!eh_landed) {"))
            << Text;
        EXPECT_LT(C.find("if (!eh_landed) {"),
                  C.rfind("eh_landed = neverd_eh_invoke("))
            << Text;
        EXPECT_LT(C.rfind("eh_landed = neverd_eh_invoke("),
                  C.find("if (eh_landed) {"))
            << Text;
        EXPECT_LT(C.find("if (eh_landed) {"), C.find(" = (intptr_t)eh_object;"))
            << Text;
        EXPECT_LT(C.find(" = (intptr_t)eh_object;"), C.find("goto L_401050;"))
            << Text;
        continue;
      }
      // With or without a live selector, failure from either
      // call must bypass the result and reach the same cleanup.
      EXPECT_EQ(C.count("neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
      EXPECT_EQ(C.count(" = (intptr_t)eh_object;"), 1u) << Text;
      EXPECT_EQ(C.count(" = eh_kind;"), ReadKind ? 1u : 0u) << Text;
      EXPECT_EQ(C.count(".result"), 1u) << Text;
      EXPECT_LT(C.find("} while (0);"), C.find("if (eh_landed) {")) << Text;
      EXPECT_LT(C.find("if (eh_landed) {"), C.find("goto L_401050;")) << Text;
      EXPECT_LT(C.find("goto L_401050;"), C.find("normal(")) << Text;
      EXPECT_EQ(C.count("eh_landed = neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("if (eh_landed) break;"), 2u) << Text;
      EXPECT_EQ(C.count("if (eh_landed) {"), 1u) << Text;
      EXPECT_FALSE(C.contains("if (!eh_landed)")) << Text;
      EXPECT_LT(C.find("if (eh_landed) break;"),
                C.rfind("eh_landed = neverd_eh_invoke("))
          << Text;
      EXPECT_LT(C.rfind("eh_landed = neverd_eh_invoke("),
                C.rfind("if (eh_landed) break;"))
          << Text;
      EXPECT_LT(C.rfind("if (eh_landed) break;"), C.rfind(".result")) << Text;
      EXPECT_LT(C.rfind(".result"), C.find("} while (0);")) << Text;
    }
  }
}

TEST(ItaniumHandlerBodies, AChoiceHasOneFailureTestAndArmLocalResults) {
  constexpr va_t Outer = kPad + 16;
  enum Shape { Plain, Copy, Unused, Different, Entered, Tail, Guard };
  auto Source = [&](Shape Mode) {
    auto A = statement(callAt("left", kRisky, kCall, true), kCall);
    auto B = statement(callAt("right", kRisky2, kOther, true), kOther);
    if (Mode == Copy) {
      A = assign(7, callAt("left", kRisky, kCall), kCall);
      B = assign(7, callAt("right", kRisky2, kOther), kOther);
    } else if (Mode == Unused) {
      A = assign(7, callAt("left", kRisky, kCall, true), kCall);
      B = assign(7, callAt("right", kRisky2, kOther, true), kOther);
    }
    auto Decide = branch(call("take", kDtor, {}), {A});
    Decide.Kind = StmtKind::IfElse;
    Decide.ElseBody = {B};
    if (Mode == Tail)
      Decide.ElseBody.push_back(
          statement(call("after", kBeginCatch, {}, true)));
    if (Mode == Guard)
      Decide.ElseBody.clear();
    std::vector<HighStmt> Body;
    if (Mode == Entered) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther;
      Body.push_back(branch(call("skip", kRelease, {}), {Jump}));
    }
    Body.push_back(Decide);
    Body.push_back(ret(
        call("normal", kBeginCatch, {Mode == Copy ? use(7) : constant(1)})));
    auto Sites = cleanupSites(
        {{kCall, Outer}, {kOther, Mode == Different ? kPad : Outer}});
    if (Mode == Guard)
      Sites = cleanupSites({{kCall, Outer}});
    auto F = cleanupFunction(std::move(Sites), std::move(Body),
                             {statement(call("release", kEndCatch, {}, true)),
                              anchor(Outer), resume(exception())});
    return body(emit(located(F), /*Structured=*/false));
  };
  for (Shape Mode : {Plain, Copy, Unused}) {
    SCOPED_TRACE(Mode);
    const auto SourceText = Source(Mode);
    llvm::StringRef C(SourceText);
    EXPECT_EQ(C.count("take("), 1u) << SourceText;
    EXPECT_EQ(C.count(" = neverd_eh_invoke("), 2u) << SourceText;
    EXPECT_EQ(C.count("goto L_401050;"), 1u) << SourceText;
    EXPECT_EQ(C.count("if (eh_landed) {"), 1u) << SourceText;
    EXPECT_EQ(C.count("if (!eh_landed) {"), Mode == Copy ? 2u : 0u)
        << SourceText;
    EXPECT_FALSE(C.contains("break;")) << SourceText;
    EXPECT_FALSE(C.contains("do {")) << SourceText;
    EXPECT_LT(C.find("take("), C.find(" = neverd_eh_invoke(")) << SourceText;
    EXPECT_LT(C.find(" = neverd_eh_invoke("), C.find("} else {")) << SourceText;
    EXPECT_LT(C.find("} else {"), C.rfind(" = neverd_eh_invoke("))
        << SourceText;
    EXPECT_LT(C.rfind(" = neverd_eh_invoke("), C.find("goto L_401050;"))
        << SourceText;
    EXPECT_LT(C.find("goto L_401050;"), C.find("normal(")) << SourceText;
    if (Mode == Copy) {
      EXPECT_LT(C.find("if (!eh_landed) {"), C.find(".result")) << SourceText;
      EXPECT_LT(C.find(".result"), C.find("} else {")) << SourceText;
      EXPECT_LT(C.rfind("if (!eh_landed) {"), C.rfind(".result")) << SourceText;
      EXPECT_LT(C.rfind(".result"), C.find("if (eh_landed) {")) << SourceText;
    }
  }
  for (Shape Mode : {Different, Entered, Tail, Guard}) {
    SCOPED_TRACE(Mode);
    const auto SourceText = Source(Mode);
    llvm::StringRef C(SourceText);
    EXPECT_EQ(C.count("neverd_eh_invoke("), Mode == Guard ? 1u : 2u)
        << SourceText;
    EXPECT_FALSE(C.contains("eh_landed")) << SourceText;
    if (Mode == Different)
      EXPECT_TRUE(C.contains("goto L_401040;")) << SourceText;
    if (Mode == Tail)
      EXPECT_TRUE(C.contains("after(")) << SourceText;
  }
}

TEST(ItaniumHandlerBodies,
     AnObjectOnlyPairKeepsTheSecondCallWithTheFirstResult) {
  constexpr va_t Outer = kPad + 16;
  for (unsigned Gap : {0u, 3u, 4u}) {
    for (bool Copy : {false, true}) {
      SCOPED_TRACE(Gap);
      SCOPED_TRACE(Copy);
      auto Read = assign(6, callAt("read_part", kRisky, kCall), kCall);
      auto Next = callAt("use_part", kRisky2, kOther, !Copy);
      Next->Operands.push_back(use(6));
      std::vector<HighStmt> Arm{Read};
      for (unsigned I = 0; I < Gap; ++I)
        Arm.push_back(statement(call("between", kBeginCatch, {use(6)}, true)));
      Arm.push_back(Copy ? assign(7, Next, kOther) : statement(Next, kOther));
      auto F = cleanupFunction(cleanupSites({{kCall, Outer}, {kOther, Outer}}),
                               {assign(1, constant(1)), assign(7, constant(0)),
                                branch(use(1), std::move(Arm)), ret(use(7))},
                               {statement(call("cleanup", kDtor, {}, true)),
                                anchor(Outer), resume(exception())});
      const auto Text = body(emit(located(F), /*Structured=*/false));
      const llvm::StringRef C(Text);
      EXPECT_EQ(C.count("neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("between("), Gap) << Text;
      if (Gap == 4) {
        EXPECT_EQ(C.count("goto L_401050;"), 2u) << Text;
        EXPECT_FALSE(C.contains("eh_landed")) << Text;
        continue;
      }
      EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
      EXPECT_EQ(C.count("eh_landed = neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("if (eh_landed) {"), 1u) << Text;
      EXPECT_EQ(C.count("if (!eh_landed) {"), Copy ? 2u : 1u) << Text;
      EXPECT_FALSE(C.contains("break;")) << Text;
      EXPECT_FALSE(C.contains("while (0)")) << Text;
      const auto Last = C.rfind("neverd_eh_invoke(");
      EXPECT_LT(C.find("neverd_eh_invoke("), C.find("if (!eh_landed)")) << Text;
      EXPECT_LT(C.find("if (!eh_landed)"), C.find(".result")) << Text;
      EXPECT_LT(C.find(".result"), Last) << Text;
      if (Gap) {
        EXPECT_LT(C.find(".result"), C.find("between(")) << Text;
        EXPECT_LT(C.rfind("between("), Last) << Text;
      }
      if (Copy) {
        EXPECT_LT(Last, C.rfind("if (!eh_landed)")) << Text;
        EXPECT_LT(C.rfind("if (!eh_landed)"), C.rfind(".result")) << Text;
      }
      EXPECT_LT(C.rfind(".result"), C.find("if (eh_landed)")) << Text;
      EXPECT_LT(Last, C.find("if (eh_landed)")) << Text;
    }
  }
}

TEST(ItaniumHandlerBodies, APlainCallCanGuardAnObjectOnlyProducer) {
  constexpr va_t Outer = kPad + 16;
  for (unsigned Gap : {3u, 4u}) {
    SCOPED_TRACE(Gap);
    auto Start = statement(callAt("start", kRisky, kCall, true), kCall);
    auto Read = assign(7, callAt("read_part", kRisky2, kOther), kOther);
    std::vector<HighStmt> Arm{Start};
    for (unsigned I = 0; I < Gap; ++I)
      Arm.push_back(statement(call("between", kBeginCatch, {}, true)));
    Arm.push_back(Read);
    auto F = cleanupFunction(cleanupSites({{kCall, Outer}, {kOther, Outer}}),
                             {assign(1, constant(1)), assign(7, constant(0)),
                              branch(use(1), std::move(Arm)), ret(use(7))},
                             {statement(call("cleanup", kDtor, {}, true)),
                              anchor(Outer), resume(exception())});
    const auto Text = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef C(Text);
    EXPECT_EQ(C.count("neverd_eh_invoke("), 2u) << Text;
    EXPECT_EQ(C.count("between("), Gap) << Text;
    EXPECT_EQ(C.count(".result"), 1u) << Text;
    if (Gap == 4) {
      EXPECT_EQ(C.count("goto L_401050;"), 2u) << Text;
      EXPECT_FALSE(C.contains("eh_landed")) << Text;
      continue;
    }
    EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
    EXPECT_EQ(C.count("eh_landed = neverd_eh_invoke("), 2u) << Text;
    EXPECT_EQ(C.count("if (eh_landed) break;"), 2u) << Text;
    EXPECT_FALSE(C.contains("if (!eh_landed)")) << Text;
    const auto Last = C.rfind("neverd_eh_invoke(");
    EXPECT_LT(C.find("break;"), Last) << Text;
    if (Gap) {
      EXPECT_LT(C.find("break;"), C.find("between(")) << Text;
      EXPECT_LT(C.rfind("between("), Last) << Text;
    }
    EXPECT_LT(Last, C.rfind("break;")) << Text;
    EXPECT_LT(C.rfind("break;"), C.find(".result")) << Text;
    EXPECT_LT(C.find(".result"), C.find("if (eh_landed) {")) << Text;
    EXPECT_LT(C.find("if (eh_landed) {"), C.find("goto L_401050;")) << Text;
  }
}

TEST(ItaniumHandlerBodies, AConditionalConsumerCanEndTheSuccessArm) {
  constexpr va_t Outer = kPad + 16;
  for (bool ReadKind : {false, true}) {
    for (bool Optional : {false, true}) {
      for (bool Suffix : {false, true}) {
        SCOPED_TRACE(ReadKind);
        SCOPED_TRACE(Optional);
        SCOPED_TRACE(Suffix);
        auto Read = assign(6, callAt("produce", kRisky, kCall), kCall);
        auto Next = callAt("consume", kRisky2, kOther, true);
        Next->Operands.push_back(use(6));
        std::vector<HighStmt> Tail{statement(Next, kOther)};
        if (Suffix)
          Tail.push_back(statement(call("after", kRelease, {use(6)}, true)));
        std::vector<HighStmt> Arm{Read};
        if (Optional)
          Arm.push_back(branch(use(6), std::move(Tail)));
        else
          Arm.insert(Arm.end(), Tail.begin(), Tail.end());
        auto End = ReadKind
                       ? ret(call("recover", kDtor, {exception(), selector()}))
                       : resume(exception());
        auto F =
            cleanupFunction(cleanupSites({{kCall, Outer}, {kOther, Outer}}),
                            {assign(1, constant(1)),
                             branch(use(1), std::move(Arm)), ret(constant(0))},
                            {statement(call("cleanup", kBeginCatch, {}, true)),
                             anchor(Outer), End});
        const auto Text = body(emit(located(F), /*Structured=*/false));
        const llvm::StringRef C(Text);
        EXPECT_EQ(C.count("neverd_eh_invoke("), 2u) << Text;
        EXPECT_EQ(C.count("after("), unsigned(Suffix)) << Text;
        EXPECT_LT(C.find("neverd_eh_invoke("), C.find(".result;")) << Text;
        EXPECT_LT(C.find(".result;"), C.rfind("neverd_eh_invoke(")) << Text;
        if (Optional && Suffix) {
          // Never reach the suffix on a failed conditional call.
          EXPECT_FALSE(C.contains("if (!eh_landed)")) << Text;
          const auto Barrier =
              C.rfind(ReadKind ? "if (eh_landed) break;" : "goto L_401050;");
          EXPECT_LT(C.rfind("neverd_eh_invoke("), Barrier) << Text;
          EXPECT_LT(Barrier, C.find("after(")) << Text;
          continue;
        }
        EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
        EXPECT_EQ(C.count("if (!eh_landed) {"), 1u) << Text;
        EXPECT_FALSE(C.contains("break;")) << Text;
        EXPECT_FALSE(C.contains("while (0)")) << Text;
        EXPECT_LT(C.find("if (!eh_landed)"), C.find(".result;")) << Text;
        if (Optional) {
          const auto Choice = C.find("if (", C.find(".result;"));
          EXPECT_LT(Choice, C.rfind("neverd_eh_invoke(")) << Text;
        }
        EXPECT_LT(C.rfind("neverd_eh_invoke("), C.find("if (eh_landed)"))
            << Text;
        EXPECT_LT(C.find("if (eh_landed)"), C.find("goto L_401050;")) << Text;
        if (Suffix)
          EXPECT_LT(C.find("goto L_401050;"), C.find("after(")) << Text;
      }
    }
  }
}

TEST(ItaniumHandlerBodies, AChoiceKeepsEachEdgeCopyWithItsResult) {
  constexpr va_t Outer = kPad + 16;
  enum Shape { Pair, Chain, Work, Entered, Split };
  for (auto Mode : {Pair, Chain, Work, Entered, Split}) {
    SCOPED_TRACE(Mode);
    auto Arm = [&](const char *Name, va_t Target, va_t Site, unsigned Value) {
      auto Read = assign(6, callAt(Name, Target, Site), Site);
      auto Copy = assign(7, constant(Value), Site + 5);
      Copy.IsPhiCopy = Mode != Work;
      return std::vector<HighStmt>{Read, Copy};
    };
    auto Pick = branch(call("first", kDtor, {}), Arm("left", kRisky, kCall, 1));
    Pick.Kind = StmtKind::IfElse;
    Pick.ElseBody = Arm("right", kRisky2, kOther, 2);
    std::vector<std::pair<va_t, va_t>> Sites{
        {kCall, Outer}, {kOther, Mode == Split ? kPad : Outer}};
    if (Mode == Chain) {
      auto Next =
          branch(call("second", kRelease, {}), std::move(Pick.ElseBody));
      Next.Kind = StmtKind::IfElse;
      Next.ElseBody = Arm("third", kRisky2 + 32, kLater, 3);
      Pick.ElseBody = {Next};
      Sites.emplace_back(kLater, Outer);
    }
    std::vector<HighStmt> Path;
    if (Mode == Entered) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther + 5;
      Path.push_back(branch(call("skip", kRelease, {}), {Jump}));
    }
    Path.push_back(Pick);
    Path.push_back(ret(call("normal", kBeginCatch, {use(6), use(7)})));
    auto F = cleanupFunction(cleanupSites(Sites), std::move(Path),
                             {statement(call("release", kEndCatch, {}, true)),
                              anchor(Outer), resume(exception())});
    const auto Text = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef C(Text);
    EXPECT_EQ(C.count("first("), 1u) << Text;
    EXPECT_EQ(C.count("second("), unsigned(Mode == Chain)) << Text;
    EXPECT_EQ(C.count("neverd_eh_invoke("), Sites.size()) << Text;
    EXPECT_EQ(C.count(".result;"), Sites.size()) << Text;
    if (Mode != Pair && Mode != Chain) {
      EXPECT_FALSE(C.contains("eh_landed")) << Text;
      if (Mode == Entered)
        EXPECT_TRUE(C.contains("goto L_401015;")) << Text;
      if (Mode == Split)
        EXPECT_TRUE(C.contains("goto L_401040;")) << Text;
      EXPECT_EQ(C.count("goto L_401050;"), Mode == Split ? 1u : 2u) << Text;
      continue;
    }
    EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
    EXPECT_EQ(C.count("if (eh_landed) {"), 1u) << Text;
    EXPECT_EQ(C.count("if (!eh_landed) {"), Sites.size()) << Text;
    EXPECT_EQ(C.count("else if ("), unsigned(Mode == Chain)) << Text;
    EXPECT_FALSE(C.contains("do {")) << Text;
    size_t From = 0;
    for (size_t Value = 1; Value <= Sites.size(); ++Value) {
      const auto Copy = " = " + std::to_string(Value) + ";";
      EXPECT_EQ(C.count(Copy), 1u) << Text;
      const auto Bridge = C.find(" = neverd_eh_invoke(", From);
      const auto Guard = C.find("if (!eh_landed) {", Bridge);
      const auto Result = C.find(".result;", Guard);
      const auto End = C.find('}', Guard);
      ASSERT_NE(End, llvm::StringRef::npos) << Text;
      EXPECT_LT(Bridge, Guard) << Text;
      EXPECT_LT(Guard, Result) << Text;
      EXPECT_LT(Result, C.find(Copy)) << Text;
      EXPECT_LT(C.find(Copy), End) << Text;
      From = End;
    }
    EXPECT_LT(From, C.find("if (eh_landed)")) << Text;
    EXPECT_LT(C.find("goto L_401050;"), C.find("normal(")) << Text;
  }
}

TEST(ItaniumHandlerBodies, AGuardCanSkipTheFirstCallButNotTheSecond) {
  constexpr va_t Outer = kPad + 16;
  enum class Path { Both, Work, Suffix, Skip, Object };
  for (auto P :
       {Path::Both, Path::Work, Path::Suffix, Path::Skip, Path::Object}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto A = statement(callAt("first", kRisky, kCall, true), kCall);
    auto B = statement(callAt("last", kRisky2, kOther, true), kOther);
    auto Guard = branch(call("allowed", kDtor, {}), {A});
    if (P == Path::Suffix)
      Guard.Body.push_back(statement(call("after", kRelease, {}, true)));
    std::vector<HighStmt> Steps{Guard};
    if (P == Path::Work)
      Steps.push_back(statement(call("prepare", kRelease, {}, true)));
    if (P == Path::Skip)
      Steps.push_back(branch(call("ready", kDtor + 16, {}), {B}));
    else
      Steps.push_back(B);
    auto End =
        P == Path::Object
            ? resume(exception())
            : ret(call("recover", kDtor + 32, {exception(), selector()}));
    auto F =
        cleanupFunction(cleanupSites({{kCall, Outer}, {kOther, Outer}}),
                        {assign(1, constant(1)),
                         branch(use(1), std::move(Steps)), ret(constant(0))},
                        {statement(call("cleanup", kBeginCatch, {}, true)),
                         anchor(Outer), End});
    const auto Text = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef C(Text);
    EXPECT_EQ(C.count("neverd_eh_invoke("), 2u) << Text;
    EXPECT_EQ(C.count("allowed("), 1u) << Text;
    EXPECT_EQ(C.count("ready("), unsigned(P == Path::Skip)) << Text;
    EXPECT_EQ(C.count("after("), unsigned(P == Path::Suffix)) << Text;
    if (P != Path::Both && P != Path::Work) {
      EXPECT_FALSE(C.contains("eh_landed = 0;")) << Text;
      EXPECT_EQ(C.count("goto L_401050;"), 2u) << Text;
      continue;
    }
    EXPECT_FALSE(C.contains("do {")) << Text;
    EXPECT_EQ(C.count("eh_landed = neverd_eh_invoke("), 2u) << Text;
    EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
    const auto Ready = C.find("if (!eh_landed) {");
    EXPECT_LT(C.find("eh_landed = 0;"), C.find("allowed(")) << Text;
    EXPECT_LT(C.find("allowed("), C.find("neverd_eh_invoke(")) << Text;
    EXPECT_LT(C.find("neverd_eh_invoke("), Ready) << Text;
    EXPECT_LT(Ready, C.rfind("neverd_eh_invoke(")) << Text;
    if (P == Path::Work) {
      EXPECT_LT(Ready, C.find("prepare(")) << Text;
      EXPECT_LT(C.find("prepare("), C.rfind("neverd_eh_invoke(")) << Text;
    }
    EXPECT_LT(C.rfind("neverd_eh_invoke("), C.find("if (eh_landed)")) << Text;
    EXPECT_LT(C.find("if (eh_landed)"), C.find("goto L_401050;")) << Text;
  }
}

TEST(ItaniumHandlerBodies, APlainSuccessCanSkipItsOptionalLastCall) {
  constexpr va_t Outer = kPad + 16;
  for (bool ReadKind : {false, true}) {
    for (bool Suffix : {false, true}) {
      SCOPED_TRACE(ReadKind);
      SCOPED_TRACE(Suffix);
      auto A = statement(callAt("first", kRisky, kCall, true), kCall);
      auto B = statement(callAt("last", kRisky2, kOther, true), kOther);
      std::vector<HighStmt> Tail{B};
      if (Suffix)
        Tail.push_back(statement(call("after", kRelease, {}, true)));
      auto Optional = branch(call("allowed", kDtor, {}), std::move(Tail));
      auto End = ReadKind
                     ? ret(call("recover", kDtor, {exception(), selector()}))
                     : resume(exception());
      auto F =
          cleanupFunction(cleanupSites({{kCall, Outer}, {kOther, Outer}}),
                          {assign(1, constant(1)),
                           branch(use(1), {A, Optional}), ret(constant(0))},
                          {statement(call("cleanup", kBeginCatch, {}, true)),
                           anchor(Outer), End});
      const auto Text = body(emit(located(F), /*Structured=*/false));
      const llvm::StringRef C(Text);
      EXPECT_EQ(C.count("neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("allowed("), 1u) << Text;
      EXPECT_EQ(C.count("after("), unsigned(Suffix)) << Text;
      EXPECT_LT(C.find("neverd_eh_invoke("), C.find("allowed(")) << Text;
      EXPECT_LT(C.find("allowed("), C.rfind("neverd_eh_invoke(")) << Text;
      if (Suffix) {
        EXPECT_FALSE(C.contains("if (!eh_landed)")) << Text;
        if (ReadKind) {
          EXPECT_EQ(C.count("if (eh_landed) break;"), 2u) << Text;
          EXPECT_LT(C.rfind("if (eh_landed) break;"), C.find("after(")) << Text;
        } else {
          EXPECT_EQ(C.count("goto L_401050;"), 2u) << Text;
          EXPECT_LT(C.rfind("goto L_401050;"), C.find("after(")) << Text;
        }
        continue;
      }
      EXPECT_FALSE(C.contains("break;")) << Text;
      EXPECT_FALSE(C.contains("do {")) << Text;
      EXPECT_EQ(C.count("eh_landed = neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("if (!eh_landed) {"), 1u) << Text;
      EXPECT_EQ(C.count("if (eh_landed) {"), 1u) << Text;
      EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
      EXPECT_LT(C.find("eh_landed = neverd_eh_invoke("),
                C.find("if (!eh_landed)"))
          << Text;
      EXPECT_LT(C.find("if (!eh_landed)"), C.find("allowed(")) << Text;
      EXPECT_LT(C.rfind("eh_landed = neverd_eh_invoke("),
                C.find("if (eh_landed)"))
          << Text;
      EXPECT_LT(C.find("if (eh_landed)"), C.find("goto L_401050;")) << Text;
    }
  }
}

TEST(ItaniumHandlerBodies, BothArmsKeepTheSuccessOfTheFirstCall) {
  constexpr va_t Outer = kPad + 16;
  for (bool OtherFirst : {false, true}) {
    for (bool Exit : {false, true}) {
      SCOPED_TRACE(OtherFirst);
      SCOPED_TRACE(Exit);
      auto A = statement(callAt("first", kRisky, kCall, true), kCall);
      auto B = statement(callAt("last", kRisky2, kOther, true), kOther);
      auto Choice = branch(call("allowed", kDtor, {}), {B});
      Choice.Kind = StmtKind::IfElse;
      Choice.ElseBody = {statement(call("alternate", kRelease, {}, true))};
      if (Exit)
        Choice.ElseBody.push_back(ret(constant(4)));
      if (OtherFirst)
        Choice.Body.swap(Choice.ElseBody);
      auto F =
          cleanupFunction(cleanupSites({{kCall, Outer}, {kOther, Outer}}),
                          {assign(1, constant(1)), branch(use(1), {A, Choice}),
                           ret(constant(0))},
                          {statement(call("cleanup", kBeginCatch, {}, true)),
                           anchor(Outer), resume(exception())});
      const auto Text = body(emit(located(F), /*Structured=*/false));
      const llvm::StringRef C(Text);
      EXPECT_EQ(C.count("neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("alternate("), 1u) << Text;
      EXPECT_EQ(C.count("allowed("), 1u) << Text;
      EXPECT_LT(C.find("neverd_eh_invoke("), C.find("allowed(")) << Text;
      EXPECT_LT(C.find("allowed("), C.find("alternate(")) << Text;
      if (Exit) {
        EXPECT_EQ(C.count("goto L_401050;"), 2u) << Text;
        EXPECT_EQ(C.count("return 4;"), 1u) << Text;
        continue;
      }
      EXPECT_FALSE(C.contains("do {")) << Text;
      EXPECT_EQ(C.count("eh_landed = neverd_eh_invoke("), 2u) << Text;
      EXPECT_EQ(C.count("if (!eh_landed) {"), 1u) << Text;
      EXPECT_LT(C.find("if (!eh_landed)"), C.find("allowed(")) << Text;
      EXPECT_EQ(C.count("if (eh_landed) {"), 1u) << Text;
      EXPECT_LT(C.find("alternate("), C.find("if (eh_landed)")) << Text;
      EXPECT_LT(C.rfind("neverd_eh_invoke("), C.find("if (eh_landed)")) << Text;
      EXPECT_EQ(C.count("goto L_401050;"), 1u) << Text;
    }
  }
}

TEST(ItaniumHandlerBodies, TwoCallsCanFailBackToAnEarlierCleanup) {
  constexpr va_t Outer = kPad + 16;
  for (unsigned Gap : {0u, 3u, 4u}) {
    SCOPED_TRACE(Gap);
    auto Read = assign(7, callAt("read_one", kRisky2, kOther), kOther);
    auto Consume = callAt("consume", kRelease, kLater);
    Consume->Operands.push_back(use(7));
    std::vector<HighStmt> Tail{
        ret(call("recover", kDtor, {exception(), selector()})), anchor(Outer),
        Read};
    for (unsigned I = 0; I < Gap; ++I)
      Tail.push_back(statement(call("middle", kBeginCatch, {use(7)}, true)));
    Tail.push_back(assign(8, Consume, kLater));
    Tail.push_back(ret(use(8)));
    auto F = cleanupFunction(
        cleanupSites({{kCall, Outer}, {kOther, kPad}, {kLater, kPad}}),
        {statement(callAt("start", kRisky, kCall, true), kCall),
         ret(constant(0))},
        std::move(Tail));
    const auto Text = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef C(Text);
    const auto End = C.find("L_401050:");
    ASSERT_LT(C.find("L_401040:"), End) << Text;
    ASSERT_NE(End, llvm::StringRef::npos) << Text;
    auto Calls = C.drop_front(End);
    EXPECT_EQ(Calls.count("neverd_eh_invoke("), 2u) << Text;
    EXPECT_EQ(Calls.count(".result;"), 2u) << Text;
    EXPECT_EQ(Calls.count("middle("), Gap) << Text;
    if (Gap == 4) {
      EXPECT_EQ(Calls.count("goto L_401040;"), 2u) << Text;
      continue;
    }
    EXPECT_EQ(Calls.count("goto L_401040;"), 1u) << Text;
    EXPECT_EQ(Calls.count(" = (intptr_t)eh_object;"), 1u) << Text;
    EXPECT_EQ(Calls.count(" = eh_kind;"), 1u) << Text;
    EXPECT_EQ(Calls.count("if (!eh_landed) {"), 2u) << Text;
    EXPECT_LT(Calls.find("if (!eh_landed) {"), Calls.find(".result;")) << Text;
    EXPECT_LT(Calls.find(".result;"), Calls.rfind("neverd_eh_invoke(")) << Text;
    EXPECT_LT(Calls.rfind("neverd_eh_invoke("),
              Calls.rfind("if (!eh_landed) {"))
        << Text;
    EXPECT_LT(Calls.rfind("if (!eh_landed) {"), Calls.rfind(".result;"))
        << Text;
    EXPECT_LT(Calls.rfind(".result;"), Calls.find("if (eh_landed) {")) << Text;
    EXPECT_LT(Calls.find("if (eh_landed) {"), Calls.find("goto L_401040;"))
        << Text;
    EXPECT_LT(Calls.find("goto L_401040;"), Calls.rfind("return ")) << Text;
    EXPECT_FALSE(Calls.contains("do {")) << Text;
  }
}

TEST(ItaniumHandlerBodies, TwoCallsCanShareBothLandingValues) {
  constexpr va_t Outer = kPad + 16;
  auto Source = [&](bool ReadKind, unsigned Gap = 0, bool Spare = false,
                    bool Leaves = false) {
    auto A = statement(callAt("first", kRisky, kCall, true), kCall);
    auto B = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto C = statement(callAt("last", kRelease, kLater, true), kLater);
    auto Sites =
        cleanupSites({{kCall, Outer}, {kOther, Outer}, {kLater, kPad}});
    auto End = ReadKind ? ret(call("recover", kDtor, {exception(), selector()}))
                        : resume(exception());
    std::vector<HighStmt> Arm{A};
    for (unsigned I = 0; I < Gap; ++I)
      Arm.push_back(statement(call("between", kBeginCatch, {}, true)));
    if (Spare) {
      auto Empty = anchor(kCall + 1);
      Empty.LeavesTry = Leaves;
      Arm.push_back(Empty);
    }
    Arm.push_back(B);
    auto F =
        cleanupFunction(std::move(Sites),
                        {assign(1, constant(1)), branch(use(1), std::move(Arm)),
                         C, ret(constant(0))},
                        {statement(call("release", kBeginCatch, {}, true)),
                         anchor(Outer), End});
    return body(emit(located(F), /*Structured=*/false));
  };
  const auto Both = Source(true);
  auto Prefix = llvm::StringRef(Both).split("goto L_401050;").first;
  EXPECT_EQ(Prefix.count("neverd_eh_invoke("), 2u) << Both;
  EXPECT_FALSE(Prefix.contains("do {")) << Both;
  EXPECT_FALSE(Prefix.contains("break;")) << Both;
  EXPECT_EQ(Prefix.count("if (!eh_landed) {"), 1u) << Both;
  EXPECT_EQ(Prefix.count("if (eh_landed) {"), 1u) << Both;
  EXPECT_LT(Prefix.find("eh_landed = neverd_eh_invoke("),
            Prefix.find("if (!eh_landed) {"))
      << Both;
  const auto Second = Prefix.rfind("eh_landed = neverd_eh_invoke(");
  EXPECT_LT(Prefix.find("if (!eh_landed) {"), Second) << Both;
  EXPECT_LT(Second, Prefix.find("if (eh_landed) {")) << Both;
  EXPECT_LT(Prefix.find("if (eh_landed) {"),
            Prefix.find(" = (intptr_t)eh_object;"))
      << Both;
  EXPECT_LT(Prefix.find("if (eh_landed) {"), Prefix.find(" = eh_kind;"))
      << Both;
  EXPECT_EQ(Prefix.count(" = (intptr_t)eh_object;"), 1u) << Both;
  EXPECT_EQ(Prefix.count(" = eh_kind;"), 1u) << Both;
  EXPECT_EQ(llvm::StringRef(Both).count("goto L_401050;"), 1u) << Both;
  const auto Close = Source(true, 3);
  EXPECT_EQ(llvm::StringRef(Close).count("goto L_401050;"), 1u) << Close;
  EXPECT_EQ(llvm::StringRef(Close).count("between("), 3u) << Close;
  // The void producer needs no record in the success arm, even if
  // both invokes report failure through the same landing variables.
  const auto FirstCall = Close.find("eh_landed = neverd_eh_invoke(");
  ASSERT_NE(FirstCall, std::string::npos) << Close;
  EXPECT_LT(Close.find('}', FirstCall), Close.find("if (!eh_landed) {"))
      << Close;
  EXPECT_LT(Close.find("if (!eh_landed) {"), Close.find("between(")) << Close;
  EXPECT_LT(Close.rfind("between("),
            Close.rfind("eh_landed = neverd_eh_invoke("))
      << Close;
  EXPECT_LT(Close.rfind("eh_landed = neverd_eh_invoke("),
            Close.find("if (eh_landed) {"))
      << Close;
  const auto Hidden = Source(true, 3, true);
  EXPECT_EQ(llvm::StringRef(Hidden).count("goto L_401050;"), 1u) << Hidden;
  EXPECT_EQ(llvm::StringRef(Hidden).count("between("), 3u) << Hidden;
  const auto Leave = Source(true, 3, true, true);
  EXPECT_EQ(llvm::StringRef(Leave).count("goto L_401050;"), 2u) << Leave;
  const auto TooFar = Source(true, 4, true);
  EXPECT_EQ(llvm::StringRef(TooFar).count("goto L_401050;"), 2u) << TooFar;
  const auto Apart = Source(true, 4);
  EXPECT_EQ(llvm::StringRef(Apart).count("goto L_401050;"), 2u) << Apart;
  EXPECT_EQ(Apart.find("eh_landed"), std::string::npos) << Apart;
  const auto Object = Source(false);
  const llvm::StringRef Single(Object);
  EXPECT_EQ(Single.count("goto L_401050;"), 1u) << Object;
  EXPECT_EQ(Single.count("if (!eh_landed) {"), 1u) << Object;
  EXPECT_EQ(Single.count("if (eh_landed) {"), 1u) << Object;
  EXPECT_FALSE(Single.contains("break;")) << Object;
  EXPECT_FALSE(Single.contains(" = eh_kind;")) << Object;
  EXPECT_LT(Single.find("if (!eh_landed) {"),
            Single.rfind("eh_landed = neverd_eh_invoke("))
      << Object;
  EXPECT_LT(Single.rfind("eh_landed = neverd_eh_invoke("),
            Single.find("if (eh_landed) {"))
      << Object;
  EXPECT_LT(Single.find("if (eh_landed) {"), Single.find("goto L_401050;"))
      << Object;
  const auto Long = Source(false, 4);
  EXPECT_EQ(llvm::StringRef(Long).count("goto L_401050;"), 2u) << Long;
  EXPECT_EQ(Long.find("eh_landed"), std::string::npos) << Long;
}

TEST(ItaniumHandlerBodies, AChangeOfPadCanStillEndAPair) {
  constexpr va_t Outer = kPad + 16;
  auto Source = [&](bool Loop, bool Near) {
    auto A = statement(callAt("first", kRisky, kCall, true), kCall);
    auto B = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto C = statement(callAt("third", kRelease, kLater, true), kLater);
    std::vector<HighStmt> Steps{A, B, C};
    if (Loop) {
      HighStmt Wait;
      Wait.Kind = StmtKind::While;
      Wait.Cond = call("again", kBeginCatch, {});
      Wait.Body = {statement(call("next", kEndCatch, {}, true))};
      Steps.push_back(std::move(Wait));
    }
    Steps.push_back(ret(constant(0)));
    const va_t First = Near ? kPad : Outer;
    auto Sites = cleanupSites(
        {{kCall, First}, {kOther, First}, {kLater, Near ? Outer : kPad}});
    auto F = cleanupFunction(
        std::move(Sites), std::move(Steps),
        {ret(call("recover", kDtor, {exception(), selector()})), anchor(Outer),
         ret(call("finish", kDtor + 16, {exception(), selector()}))});
    return body(emit(located(F), /*Structured=*/false));
  };
  for (bool Loop : {false, true}) {
    const auto Far = Source(Loop, false);
    const llvm::StringRef Code(Far);
    EXPECT_EQ(Code.count("neverd_eh_invoke("), 3u) << Far;
    EXPECT_EQ(Code.count("goto L_401050;"), 1u) << Far;
    EXPECT_EQ(Code.count("goto L_401040;"), Loop ? 1u : 0u) << Far;
    EXPECT_LT(Far.find("goto L_401050;"), Far.rfind("neverd_eh_invoke("))
        << Far;
  }
  // The middle call can use the adjacent cleanup. It must still
  // be free to share the last call's two distinct continuations.
  const auto Near = Source(false, true);
  EXPECT_EQ(llvm::StringRef(Near).count("goto "), 1u) << Near;
  EXPECT_LT(Near.find("goto L_401040;"), Near.rfind("neverd_eh_invoke("))
      << Near;
  EXPECT_LT(Near.find("recover("), Near.find("finish(")) << Near;
}

TEST(ItaniumHandlerBodies, TheLastCallCanAlsoNeedTheFarLanding) {
  constexpr va_t Outer = kPad + 16;
  auto Source = [&](va_t Last) {
    auto Early = statement(callAt("early", kRisky, kCall, true), kCall);
    auto Read = assign(2, callAt("read_part", kRisky2, kOther), kOther);
    auto Next = callAt("use_part", kRelease, kLater);
    Next->Operands.push_back(use(2));
    auto Use = assign(3, Next, kLater);
    auto Sites = cleanupSites({{kCall, kPad}, {kOther, Outer}, {kLater, Last}});
    auto F = cleanupFunction(
        std::move(Sites),
        {assign(1, call("seed", kDtor, {})), branch(use(1), {Early}), Read, Use,
         ret(use(3))},
        {statement(call("clean_first", kBeginCatch, {}, true)), anchor(Outer),
         ret(call("recover", kDtor, {exception(), selector()}))});
    return body(emit(located(F), /*Structured=*/false));
  };
  const auto Far = Source(Outer);
  const llvm::StringRef Code(Far);
  EXPECT_EQ(Code.count("neverd_eh_invoke("), 3u) << Far;
  EXPECT_EQ(Code.count("if (eh_landed) break;"), 2u) << Far;
  EXPECT_LT(Far.rfind("neverd_eh_invoke("), Far.rfind("if (eh_landed) break;"))
      << Far;
  EXPECT_LT(Far.rfind("if (eh_landed) break;"), Far.rfind(".result;")) << Far;
  EXPECT_EQ(Code.count("goto L_401050;"), 1u) << Far;
  EXPECT_LT(Far.rfind("neverd_eh_invoke("), Far.find("goto L_401050;")) << Far;
  EXPECT_LT(Far.find("goto L_401050;"), Far.find("clean_first(")) << Far;
  EXPECT_LT(Far.find("clean_first("), Far.find("L_401050:")) << Far;
  const auto Near = Source(kPad);
  EXPECT_EQ(Near.find("eh_landed"), std::string::npos) << Near;
  EXPECT_LT(Near.find("goto L_401050;"), Near.rfind("neverd_eh_invoke("))
      << Near;
  EXPECT_LT(Near.rfind("neverd_eh_invoke("), Near.find("clean_first(")) << Near;
  EXPECT_NE(Near.find("clean_first("), std::string::npos) << Near;
}

TEST(ItaniumHandlerBodies, ALoopAfterTheCallsIsOutsideTheirFailureExit) {
  auto A = statement(callAt("first", kRisky, kCall, true), kCall);
  auto B = statement(callAt("second", kRisky2, kOther, true), kOther);
  auto C = statement(callAt("third", kRelease, kLater, true), kLater);
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = call("again", kBeginCatch, {});
  Loop.Body = {statement(call("next", kEndCatch, {}, true))};
  auto Sites = cleanupSites({{kCall, kPad}, {kOther, kPad}, {kLater, kPad}});
  auto F = cleanupFunction(std::move(Sites), {A, B, C, Loop, ret(constant(0))});
  const auto Source = body(emit(located(F), false));
  const llvm::StringRef Text(Source);
  EXPECT_EQ(Text.count("neverd_eh_invoke("), 3u) << Source;
  EXPECT_EQ(Text.count("goto L_401040;"), 1u) << Source;
  EXPECT_EQ(Text.count("if (eh_landed) break;"), 2u) << Source;
  EXPECT_LT(Source.rfind("if (eh_landed) break;"),
            Source.rfind("eh_landed = neverd_eh_invoke("))
      << Source;
  const auto Again = Source.find("again(");
  EXPECT_LT(Source.rfind("neverd_eh_invoke("), Source.find("goto L_401040;"))
      << Source;
  EXPECT_LT(Source.find("goto L_401040;"), Again) << Source;
  EXPECT_LT(Again, Source.find("L_401040:")) << Source;
}

TEST(ItaniumHandlerBodies, StraightCallsShareOnlyTheFailureTransfer) {
  constexpr va_t Outer = kPad + 16, Final = kLater + 8;
  auto Source = [&](bool Entered) {
    auto Open = statement(callAt("open_part", kRisky, kCall, true), kCall);
    auto Read = assign(1, callAt("read_part", kRisky2, kOther), kOther);
    auto Next = callAt("use_part", kRelease, kLater);
    Next->Operands.push_back(use(1));
    auto Use = assign(2, Next, kLater);
    auto Finalize = statement(callAt("done", kDtor, Final, true), Final);
    auto Table = cleanupSites(
        {{kCall, Outer}, {kOther, Outer}, {kLater, Outer}, {Final, kPad}});
    std::vector<HighStmt> Body;
    if (Entered) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther;
      Body = {assign(3, constant(0)), branch(use(3), {Jump})};
    }
    Body.push_back(assign(4, constant(1)));
    Body.insert(Body.end(),
                {assign(2, constant(0)), branch(use(4), {Open, Read, Use}),
                 Finalize, ret(use(2))});
    auto Pad = statement(call("release_final", kBeginCatch, {}, true));
    auto F = cleanupFunction(std::move(Table), std::move(Body),
                             {Pad, anchor(Outer), resume(exception())});
    return body(emit(located(F), /*Structured=*/false));
  };
  const auto C = Source(false);
  const llvm::StringRef Text(C);
  EXPECT_EQ(Text.count("neverd_eh_invoke("), 4u) << C;
  EXPECT_EQ(Text.count("goto L_401050;"), 1u) << C;
  EXPECT_EQ(Text.count("break;"), 3u) << C;
  EXPECT_EQ(C.find("__builtin_trap("), std::string::npos) << C;
  EXPECT_EQ(Text.count("if (eh_landed) break;"), 3u) << C;
  EXPECT_EQ(Text.count("eh_landed = neverd_eh_invoke("), 3u) << C;
  EXPECT_EQ(Text.count(", &eh_object, &eh_kind);"), 3u) << C;
  EXPECT_EQ(Text.count("if (eh_landed) {"), 1u) << C;
  // Only the landing values span calls. A void call releases its record
  // after the test; a returning one first copies out the result.
  const auto First = C.find("if (eh_landed) break;");
  const auto Result = C.find(".result;", First);
  ASSERT_NE(Result, std::string::npos) << C;
  EXPECT_LT(C.find('}', First), C.find("struct ", First)) << C;
  EXPECT_LT(C.find('}', Result), C.find("struct ", Result)) << C;
  EXPECT_EQ(Text.count(" = (intptr_t)eh_object;"), 1u) << C;
  EXPECT_LT(C.find("} while (0);"), C.find(" = (intptr_t)eh_object;")) << C;
  EXPECT_LT(C.find(" = (intptr_t)eh_object;"), C.find("goto L_401050;")) << C;
  EXPECT_LT(C.find("} while (0);"), C.find("goto L_401050;")) << C;
  EXPECT_LT(C.find("goto L_401050;"), C.rfind("neverd_eh_invoke(")) << C;
  EXPECT_LT(C.find("L_401040:"), C.find("release_final(")) << C;
  EXPECT_LT(C.find("release_final("), C.find("L_401050:")) << C;
  EXPECT_NE(C.find("L_401050:"), std::string::npos) << C;
  const auto Entered = Source(true);
  EXPECT_EQ(llvm::StringRef(Entered).count("goto L_401050;"), 3u) << Entered;
  EXPECT_EQ(Entered.find("eh_landed"), std::string::npos) << Entered;
}

TEST(ItaniumHandlerBodies, LaterFailuresSkipOnlyTheEarlierCleanup) {
  constexpr va_t Outer = kPad + 0x10;
  auto Source = [&](va_t Second, va_t Third, bool Resumes = true) {
    auto Open = statement(callAt("open_part", kRisky, kCall, true), kCall);
    auto Read = assign(1, callAt("read_part", kRisky2, kOther), kOther);
    auto Next = callAt("use_part", kRelease, kLater);
    Next->Operands.push_back(use(1));
    auto Use = assign(2, Next, kLater);
    auto Table =
        cleanupSites({{kCall, kPad}, {kOther, Second}, {kLater, Third}});
    auto Func =
        cleanupFunction(std::move(Table), {Open, Read, Use, ret(use(2))},
                        {assign(6, exception()), resume(use(6))});
    if (!Resumes)
      Func.Body.back() =
          statement(call("extra_cleanup", kRelease + 0x40, {use(6)}, true));
    if (Second == Outer || Third == Outer) {
      Func.Body.push_back(anchor(Outer));
      Func.Body.push_back(
          ret(call("later_cleanup", kDtor, {exception(), selector()})));
    }
    return body(emit(located(Func), /*Structured=*/false));
  };

  const auto C = Source(Outer, Outer);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 3u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("break;"), 3u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("eh_exception = "), 3u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("eh_selector = "), 3u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("} while (0);"), 2u) << C;
  const auto First = C.find("L_401040:");
  const auto Last = C.find("L_401050:");
  EXPECT_LT(C.find("} else {"), C.find("break;")) << C;
  EXPECT_LT(C.find("break;"), First) << C;
  EXPECT_LT(First, C.find("_Unwind_Resume(")) << C;
  EXPECT_LT(C.find("_Unwind_Resume("), C.find("} while (0);")) << C;
  EXPECT_LT(C.find("} while (0);"), C.rfind("do {")) << C;
  EXPECT_LT(C.rfind("do {"), C.find("guarded_eh_call_2")) << C;
  EXPECT_LT(C.find("guarded_eh_call_2"), C.rfind("break;")) << C;
  EXPECT_LT(C.rfind("break;"), C.find("return ")) << C;
  EXPECT_LT(C.find("return "), C.rfind("} while (0);")) << C;
  EXPECT_LT(C.rfind("} while (0);"), Last) << C;
  EXPECT_NE(Last, std::string::npos) << C;
  EXPECT_LT(Last, C.find("later_cleanup(")) << C;
  EXPECT_NE(C.find("later_cleanup("), std::string::npos) << C;
  EXPECT_EQ(C.find("__builtin_trap"), std::string::npos) << C;

  const auto Shared = Source(kPad, kPad);
  EXPECT_EQ(Shared.find("goto "), std::string::npos) << Shared;
  EXPECT_EQ(llvm::StringRef(Shared).count("break;"), 3u) << Shared;
  EXPECT_LT(Shared.find("} while (0);"), Shared.find("L_401040:")) << Shared;

  // A falling-through pad must keep its successor.
  const auto Fallthrough = Source(Outer, Outer, false);
  EXPECT_NE(Fallthrough.find("goto L_401040;"), std::string::npos)
      << Fallthrough;
  EXPECT_LT(Fallthrough.find("L_401040:"), Fallthrough.find("L_401050:"))
      << Fallthrough;

  // The last call does not share the previous call's destination.
  const auto Crossed = Source(Outer, kPad);
  EXPECT_NE(Crossed.find("goto L_401050;"), std::string::npos) << Crossed;
  EXPECT_EQ(Crossed.find("} while (0);"), std::string::npos) << Crossed;
}

TEST(ItaniumHandlerBodies, ARelayBeforeADifferentCleanupCanJoinItsPeers) {
  constexpr va_t Last = kEntry + 0x30, Other = kPad + 0x10,
                 Shared = kPad + 0x30;
  auto Source = [&](bool Work) {
    auto Sites = cleanupSites(
        {{kCall, Shared}, {kOther, Shared}, {kLater, kPad}, {Last, Other}});
    auto Open = statement(callAt("open_part", kRisky, kCall, true), kCall);
    auto Read = statement(callAt("read_part", kRisky2, kOther, true), kOther);
    auto Close = assign(1, callAt("close_part", kRelease, kLater), kLater);
    auto Done = statement(callAt("finish", kDtor, Last, true), Last);
    auto Jump = anchor(kPad);
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = Shared;
    std::vector<HighStmt> Pad{Jump,
                              anchor(Other),
                              statement(call("release_final", kDtor, {}, true)),
                              resume(exception()),
                              anchor(Shared),
                              resume(exception())};
    std::vector<HighStmt> Calls{Open, Read, Close, Done, ret(use(1))};
    const auto Start = Calls.size();
    auto F =
        cleanupFunction(std::move(Sites), std::move(Calls), std::move(Pad));
    // Replace the empty anchor itself, without moving the landing.
    if (Work)
      F.Body[Start] =
          statement(call("release_extra", kRelease, {}, true), kPad);
    else
      F.Body.erase(F.Body.begin() + Start);
    return body(emit(located(F), /*Structured=*/false));
  };
  const auto Joined = Source(false);
  EXPECT_EQ(Joined.find("goto L_401040;"), std::string::npos) << Joined;
  EXPECT_EQ(llvm::StringRef(Joined).count("neverd_eh_invoke("), 4u) << Joined;
  EXPECT_EQ(llvm::StringRef(Joined).count("release_final("), 1u) << Joined;
  EXPECT_NE(Joined.find("goto L_401070;"), std::string::npos) << Joined;
  EXPECT_LT(Joined.find(".result;"), Joined.find("goto L_401070;")) << Joined;
  const auto Kept = Source(true);
  EXPECT_NE(Kept.find("goto L_401040;"), std::string::npos) << Kept;
  EXPECT_NE(Kept.find("L_401040:\n    release_extra();\n    goto L_401070;"),
            std::string::npos)
      << Kept;
  EXPECT_EQ(llvm::StringRef(Kept).count("release_extra("), 1u) << Kept;
  EXPECT_EQ(llvm::StringRef(Kept).count("release_final("), 1u) << Kept;
  EXPECT_LT(Kept.find("neverd_eh_call.result;"), Kept.find("release_final("))
      << Kept;
  EXPECT_LT(Kept.find("release_final("), Kept.find("L_401040:")) << Kept;
}

TEST(ItaniumHandlerBodies, DistinctPadNamesCanShareADistantFailureEdge) {
  constexpr va_t First = kPad + 8, Other = kPad + 0x10, End = kPad + 0x30;
  constexpr va_t Final = kLater + 8;
  enum class Position { Outer, Arm, Else, Shadow, Opposite };
  auto Source = [&](bool Forward, bool Work, Position Place) {
    auto Open = statement(callAt("open_part", kRisky, kCall, true), kCall);
    auto Read = statement(callAt("read_part", kRisky2, kOther, true), kOther);
    auto Close =
        statement(callAt("close_part", kRelease, kLater, true), kLater);
    auto Done = statement(callAt("finalize", kDtor, Final, true), Final);
    auto Table = cleanupSites(
        {{kCall, First}, {kOther, Other}, {kLater, First}, {Final, kPad}});
    HighStmt Jump;
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = End;
    auto Extra = statement(call("release_extra", kDtor, {exception()}, true));
    std::vector<HighStmt> Pad{
        statement(call("release_final", kBeginCatch, {}, true)), anchor(First)};
    if (Forward)
      Pad.push_back(Jump);
    if (Work && !Forward)
      Pad.push_back(Extra);
    Pad.push_back(anchor(Other));
    if (Work && Forward)
      Pad.push_back(Extra);
    if (Forward)
      Pad.push_back(Jump);
    Pad.push_back(anchor(End));
    Pad.push_back(resume(exception()));
    if (Place == Position::Arm)
      Pad = {branch(call("selected", kBeginCatch, {}), std::move(Pad))};
    if (Place == Position::Else || Place == Position::Opposite) {
      auto Test = branch(call("selected", kBeginCatch, {}), {anchor(First)});
      Test.Kind = StmtKind::IfElse;
      if (Place == Position::Else) {
        Test.Body = {statement(call("finish_other", kRelease, {}, true))};
        Test.ElseBody = std::move(Pad);
        Pad = {std::move(Test)};
      } else {
        // Entering First must not execute the extra work at Other.
        Test.ElseBody = {anchor(Other), Extra};
        Pad = {std::move(Test), resume(exception())};
      }
    }
    if (Place == Position::Shadow)
      Pad.insert(Pad.begin(), branch(call("pending", kBeginCatch, {}),
                                     {anchor(Other), Extra, Jump}));
    auto Arm = branch(use(1), {Open, Read, Close});
    auto F = cleanupFunction(
        std::move(Table), {assign(1, constant(1)), Arm, Done, ret(constant(0))},
        std::move(Pad));
    return body(emit(located(F), /*Structured=*/false));
  };
  for (bool Forward : {false, true}) {
    SCOPED_TRACE(Forward);
    for (auto Place : {Position::Outer, Position::Arm, Position::Else}) {
      SCOPED_TRACE(static_cast<int>(Place));
      const auto C = Source(Forward, false, Place);
      const llvm::StringRef Code(C);
      EXPECT_EQ(Code.count("neverd_eh_invoke("), 4u) << C;
      EXPECT_EQ(Code.count("&guarded_eh_pad_401048,"), 2u) << C;
      EXPECT_EQ(Code.count("&guarded_eh_pad_401050,"), 1u) << C;
      EXPECT_EQ(Code.count("if (eh_landed) break;"), 2u) << C;
      EXPECT_EQ(Code.count("goto L_401048;"), 1u) << C;
      EXPECT_EQ(Code.count("goto L_401050;"), 0u) << C;
      EXPECT_LT(C.find("L_401048:"), C.find("L_401050:")) << C;
      EXPECT_LT(C.find("L_401050:"), C.find("_Unwind_Resume(")) << C;
      const auto Separate = Source(Forward, true, Place);
      EXPECT_NE(Separate.find("goto L_401050;"), std::string::npos) << Separate;
      EXPECT_EQ(Separate.find("eh_landed"), std::string::npos) << Separate;
    }
  }
  const auto Opposite = Source(false, false, Position::Opposite);
  EXPECT_NE(Opposite.find("goto L_401048;"), std::string::npos) << Opposite;
  EXPECT_NE(Opposite.find("goto L_401050;"), std::string::npos) << Opposite;
  EXPECT_EQ(Opposite.find("eh_landed"), std::string::npos) << Opposite;
  EXPECT_LT(Opposite.find("L_401050:"), Opposite.find("release_extra("))
      << Opposite;
  const auto Inside = Source(false, false, Position::Shadow);
  EXPECT_NE(Inside.find("goto L_401050;"), std::string::npos) << Inside;
  EXPECT_LT(Inside.find("L_401050:"), Inside.find("release_extra(")) << Inside;
}

TEST(ItaniumHandlerBodies, AdjacentPadNamesShareOnlyAnEmptyLanding) {
  constexpr va_t Later = kPad + 0x10;
  auto Source = [&](bool Reversed, bool Work) {
    auto First = assign(1, callAt("open_part", kRisky, kCall), kCall);
    auto Next = callAt("use_part", kRisky2, kOther);
    Next->Operands.push_back(use(1));
    auto Second = assign(2, Next, kOther);
    auto Table = cleanupSites(
        {{kCall, Reversed ? Later : kPad}, {kOther, Reversed ? kPad : Later}});
    std::vector<HighStmt> Pad;
    if (Work)
      Pad.push_back(
          statement(call("release_first", kDtor, {exception()}, true)));
    Pad.push_back(anchor(Later));
    Pad.push_back(resume(exception()));
    return body(emit(
        located(cleanupFunction(std::move(Table), {First, Second, ret(use(2))},
                                std::move(Pad))),
        /*Structured=*/false));
  };

  for (bool Reversed : {false, true}) {
    const auto C = Source(Reversed, false);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_EQ(llvm::StringRef(C).count("break;"), 2u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("} while (0);"), 1u) << C;
    EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
    EXPECT_LT(C.find("L_401040:"), C.find("L_401050:")) << C;
    EXPECT_LT(C.find("L_401050:"), C.find("_Unwind_Resume(")) << C;

    const auto Other = Source(Reversed, true);
    EXPECT_NE(Other.find("goto "), std::string::npos) << Other;
    EXPECT_LT(Other.find("L_401040:"), Other.find("release_first(")) << Other;
    EXPECT_LT(Other.find("release_first("), Other.find("L_401050:")) << Other;
    EXPECT_EQ(Other.find("} while (0);"), std::string::npos) << Other;
  }
}

TEST(ItaniumHandlerBodies, OnlyFailureSavesTheSharedExceptionAtTheNextPad) {
  constexpr va_t Later = kPad + 0x10;
  auto First = statement(callAt("open", kRisky, kCall, true), kCall);
  auto Second = statement(callAt("read", kRisky2, kOther, true), kOther);
  auto Save = assign(7, constant(9));
  Save.IsPhiCopy = true;
  auto F = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, Later}}),
      {assign(7, call("seed", kDtor, {}), kEntry), First, Second, Save},
      {anchor(Later), statement(call("release", kRelease, {use(7)}, true)),
       resume(exception())});
  const auto C = body(emit(located(F), /*Structured=*/false));
  const llvm::StringRef Code(C);
  EXPECT_EQ(Code.count("goto "), 0u) << C;
  EXPECT_EQ(Code.count("if (eh_landed) break;"), 2u) << C;
  EXPECT_EQ(Code.count("if (eh_landed) {"), 1u) << C;
  EXPECT_LT(C.rfind("break;"), C.find(" = 9;")) << C;
  EXPECT_LT(C.find(" = 9;"), C.find("} while (0);")) << C;
  EXPECT_LT(C.find("} while (0);"), C.find("if (eh_landed) {")) << C;
  EXPECT_LT(C.find("if (eh_landed) {"), C.find("L_401040:")) << C;
  EXPECT_LT(C.find("L_401050:"), C.find("release(")) << C;
}

TEST(ItaniumHandlerBodies, AReturnBeforeThePadNeedsNoSavedStatus) {
  auto A = statement(callAt("acquire", kRisky, kCall, true), kCall);
  auto B = statement(callAt("update", kRisky2, kOther, true), kOther);
  auto C = statement(callAt("finish", kRelease, kLater, true), kLater);
  auto Sites = cleanupSites({{kCall, kPad}, {kOther, kPad}, {kLater, kPad}});
  auto F = cleanupFunction(std::move(Sites), {A, B, C, ret(constant(7))},
                           {resume(exception())});
  const auto Text = body(emit(located(F), /*Structured=*/false));
  const llvm::StringRef Code(Text);
  EXPECT_EQ(Code.count("eh_landed"), 0u) << Text;
  EXPECT_EQ(Code.count("goto "), 0u) << Text;
  EXPECT_EQ(Code.count("if (neverd_eh_invoke("), 3u) << Text;
  EXPECT_EQ(Code.count(")) break;"), 3u) << Text;
  EXPECT_EQ(Code.count("void *eh_object;"), 1u) << Text;
  EXPECT_LT(Text.find('}', Text.rfind(")) break;")), Text.find("return 7;"))
      << Text;
  EXPECT_LT(Text.rfind("break;"), Text.find("return 7;")) << Text;
  EXPECT_LT(Text.find("return 7;"), Text.find("} while (0);")) << Text;
  EXPECT_LT(Text.find("} while (0);"), Text.rfind("eh_object;")) << Text;
  EXPECT_LT(Text.rfind("eh_object;"), Text.find("L_401040:")) << Text;
  EXPECT_NE(Text.find("L_401040:"), std::string::npos) << Text;
}

TEST(ItaniumHandlerBodies, ALabelBeforeTheFirstCallKeepsAStatement) {
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = kCall;
  auto First = statement(callAt("open_part", kRisky, kCall, true), kCall);
  auto Second = statement(callAt("read_part", kRisky2, kOther, true), kOther);
  auto F = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, kPad}}),
      {assign(7, call("seed", kDtor, {}), kEntry), branch(use(7), {Jump}),
       statement(call("prepare_part", kDtor, {}, true)), First, Second},
      {resume(exception())});
  const auto C = body(emit(located(F), /*Structured=*/false));
  EXPECT_LT(C.find("goto L_401004;"), C.find("prepare_part(")) << C;
  EXPECT_LT(C.find("prepare_part("), C.find("L_401004:")) << C;
  EXPECT_NE(C.find("L_401004:\n    do {"), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
}

TEST(ItaniumHandlerBodies, NormalCopiesCanFallThroughAdjacentPadNames) {
  constexpr va_t Later = kPad + 0x10;
  auto Source = [&](bool Reversed, bool Separate) {
    auto First = statement(callAt("first", kRisky, kCall, true), kCall);
    auto Second = statement(callAt("next", kRisky2, kOther, true), kOther);
    auto Save = assign(7, constant(9));
    Save.IsPhiCopy = true;
    auto Table = cleanupSites(
        {{kCall, Reversed ? Later : kPad}, {kOther, Reversed ? kPad : Later}});
    std::vector<HighStmt> Pad;
    if (Separate)
      Pad.push_back(ret(constant(3)));
    Pad.push_back(anchor(Later));
    Pad.push_back(ret(use(7)));
    auto F = cleanupFunction(
        std::move(Table),
        {assign(7, call("seed", kDtor, {}), kEntry), First, Second, Save},
        std::move(Pad));
    return body(emit(located(F), /*Structured=*/false));
  };
  for (bool Reversed : {false, true}) {
    const auto C = Source(Reversed, false);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("break;"), 2u) << C;
    EXPECT_LT(C.rfind("break;"), C.find(" = 9;")) << C;
    EXPECT_LT(C.find(" = 9;"), C.find("} while (0);")) << C;
    EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
    EXPECT_LT(C.find("L_401040:"), C.find("L_401050:")) << C;

    const auto Other = Source(Reversed, true);
    EXPECT_NE(Other.find("goto L_401050;"), std::string::npos) << Other;
    EXPECT_LT(Other.find(" = 9;"), Other.find("L_401040:")) << Other;
    EXPECT_LT(Other.find("L_401040:"), Other.find("return 3;")) << Other;
    EXPECT_LT(Other.find("return 3;"), Other.find("L_401050:")) << Other;
    EXPECT_EQ(Other.find("} while (0);"), std::string::npos) << Other;
  }
}

TEST(ItaniumHandlerBodies, GuardedReturnAndStoppingCallBothEndTheNormalPath) {
  auto Source = [&](bool OtherEntry) {
    auto First = assign(1, callAt("first", kRisky, kCall), kCall);
    auto Next = callAt("next", kRisky2, kOther);
    Next->Operands.push_back(use(1));
    auto Second = assign(2, Next, kOther);
    auto Result = ret(constant(9));
    Result.Addr = kLater;
    auto Stop = call("stop_now", kRelease, {}, true);
    Stop->DoesNotReturn = true;
    std::vector<HighStmt> Body;
    if (OtherEntry) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kLater;
      Body = {assign(3, constant(0)), branch(use(3), {Jump})};
    }
    Body.insert(Body.end(), {First, Second, branch(equals(use(2), 8), {Result}),
                             statement(Stop)});
    auto Sites = cleanupSites({{kCall, kPad}, {kOther, kPad}});
    return body(
        emit(located(cleanupFunction(std::move(Sites), std::move(Body))),
             /*Structured=*/false));
  };
  const auto C = Source(false);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("break;"), 2u) << C;
  EXPECT_LT(C.rfind("break;"), C.find("return 9;")) << C;
  EXPECT_LT(C.find("return 9;"), C.find("stop_now(")) << C;
  EXPECT_LT(C.find("stop_now("), C.find("} while (0);")) << C;
  EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
  EXPECT_NE(C.find("L_401040:"), std::string::npos) << C;

  const auto Entered = Source(true);
  EXPECT_NE(Entered.find("goto L_401040;"), std::string::npos) << Entered;
  EXPECT_LT(Entered.find("L_401020:"), Entered.find("return 9;")) << Entered;
  EXPECT_EQ(Entered.find("} while (0);"), std::string::npos) << Entered;
}

void checkLandingSpans(const HighFunc &F, const HighSourceMap &Locations,
                       llvm::StringRef C, llvm::StringRef FirstLabel,
                       llvm::StringRef Transfer) {
  CSourceMap Map;
  Map.HighSources = &Locations;
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.EmitComments = false;
  Options.StructuredExceptionSyntax = false;
  Options.Format = BinaryFormat::ELF;
  Options.SourceMap = &Map;
  std::string Mapped;
  llvm::raw_string_ostream Out(Mapped);
  ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options));
  Out.flush();
  EXPECT_EQ(C, Mapped);
  ASSERT_EQ(Map.Anchors.size(), 2u);
  const auto Span = [&](size_t I) {
    const auto &A = Map.Anchors[I];
    return llvm::StringRef(Mapped).slice(A.Span.Begin, A.Span.End);
  };
  EXPECT_TRUE(Span(0).contains(FirstLabel));
  EXPECT_TRUE(Span(1).contains(Transfer));
}

TEST(ItaniumHandlerBodies, AdjacentPadsShareAJumpButKeepTheirOwnLocations) {
  constexpr va_t Middle = kPad + 0x10;
  constexpr va_t Last = kPad + 0x20;
  auto Check = [&](bool Shared, bool Marked, bool Work, bool Nested) {
    SCOPED_TRACE(Nested);
    SCOPED_TRACE(Marked);
    SCOPED_TRACE(Work);
    SCOPED_TRACE(Shared);
    auto First = statement(callAt("first", kRisky, kCall, true), kCall);
    auto Next = statement(callAt("next", kRisky2, kOther, true), kOther);
    auto Third = assign(1, callAt("third", kRelease, kLater), kLater);
    auto Sites =
        cleanupSites({{kCall, kPad}, {kOther, Middle}, {kLater, Last}});
    auto F =
        cleanupFunction(std::move(Sites), {First, Next, Third, ret(use(1))},
                        {anchor(Middle), anchor(Last)});
    auto &A = F.Body[4];
    auto &B = F.Body[5];
    A.Kind = B.Kind = StmtKind::Goto;
    A.GotoTarget = kPad + 0x30;
    B.GotoTarget = Shared ? A.GotoTarget : Last;
    const HighSourceMap Locations{
        observeHighStatement(F.Entry, {kPad, 0}, A),
        observeHighStatement(F.Entry, {Middle, 0}, B)};
    if (Marked) {
      // A label-only no-op and its jump may share the landing address.
      auto Marker = anchor(Middle);
      Marker.Kind = StmtKind::Nop;
      F.Body.insert(F.Body.begin() + 5, Marker);
      if (Work)
        F.Body.insert(F.Body.begin() + 6,
                      statement(call("extra", kDtor, {}, true), Middle));
      Marker.Addr = kPad;
      F.Body.insert(F.Body.begin() + 4, Marker);
    }
    F.Body.push_back(statement(call("drop", kDtor, {}, true)));
    F.Body.push_back(anchor(kPad + 0x30));
    F.Body.push_back(resume(exception()));
    if (Nested) {
      // Both entries are in this loop, not on its header. Reaching
      // either must still skip the local work at the third pad.
      HighStmt Loop;
      Loop.Kind = StmtKind::While;
      Loop.Cond = call("again", kDtor, {});
      Loop.Body = std::move(F.Body);
      F.Body = {std::move(Loop), ret(constant(0))};
    }
    F = located(F);
    const auto C = emit(F, /*Structured=*/false);
    EXPECT_EQ(llvm::StringRef(body(C)).count("neverd_eh_invoke("), 3u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("goto L_401070;"), Work ? 2u : 1u) << C;
    const auto FirstLabel = C.find("L_401040:");
    const auto SecondLabel = C.find("L_401050:");
    const auto LastLabel = C.find("L_401060:");
    const auto Jump = C.find("goto L_401070;");
    ASSERT_NE(LastLabel, std::string::npos) << C;
    EXPECT_LT(FirstLabel, SecondLabel) << C;
    EXPECT_LT(SecondLabel, LastLabel) << C;
    EXPECT_NE(C.find("drop(", LastLabel), std::string::npos) << C;
    EXPECT_LT(FirstLabel, Jump) << C;
    EXPECT_LT(Jump, LastLabel) << C;
    if (!Shared || Work) {
      EXPECT_LT(Jump, SecondLabel) << C;
      if (Work) {
        EXPECT_LT(SecondLabel, C.find("extra(", SecondLabel)) << C;
        EXPECT_LT(C.find("extra(", SecondLabel), C.rfind("goto L_401070;"))
            << C;
      }
      return;
    }
    EXPECT_LT(SecondLabel, Jump) << C;
    checkLandingSpans(F, Locations, C, "L_401040:", "goto L_401070;");
  };
  for (bool Nested : {false, true}) {
    for (bool Marked : {false, true}) {
      Check(false, Marked, false, Nested);
      Check(true, Marked, false, Nested);
    }
    Check(true, true, true, Nested);
  }
}

TEST(ItaniumHandlerBodies, AnEmptyPadCanPointAcrossOtherEmptyEntries) {
  constexpr va_t Middle = kPad + 0x10;
  constexpr va_t Last = kPad + 0x20;
  auto Source = [&](bool Work, bool Back) {
    auto First = statement(callAt("first", kRisky, kCall, true), kCall);
    auto Next = statement(callAt("next", kRisky2, kOther, true), kOther);
    auto Third = assign(1, callAt("third", kRelease, kLater), kLater);
    auto Sites =
        cleanupSites({{kCall, Middle}, {kOther, kPad}, {kLater, Last}});
    auto F = cleanupFunction(
        std::move(Sites), {First, Next, Third, ret(use(1))}, {anchor(Middle)});
    auto &Jump = F.Body[F.Body.size() - 2];
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = Back ? kPad : Last;
    if (Work)
      F.Body.push_back(
          statement(call("release_first", kDtor, {exception()}, true)));
    F.Body.push_back(anchor(Last));
    F.Body.push_back(resume(exception()));
    return body(emit(located(F), /*Structured=*/false));
  };
  const auto C = Source(false, false);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("break;"), 3u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 3u) << C;
  EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
  EXPECT_LT(C.find("L_401040:"), C.find("L_401050:")) << C;
  EXPECT_LT(C.find("L_401050:"), C.find("L_401060:")) << C;
  EXPECT_LT(C.find("L_401060:"), C.find("_Unwind_Resume(")) << C;
  EXPECT_NE(C.find("_Unwind_Resume("), std::string::npos) << C;

  const auto Nonempty = Source(true, false);
  // Only the middle landing performs the release. The first one
  // enters the resume directly, just like the last.
  const llvm::StringRef Part(Nonempty);
  EXPECT_EQ(Part.count("neverd_eh_invoke("), 3u) << Nonempty;
  EXPECT_EQ(Part.count("release_first("), 1u) << Nonempty;
  EXPECT_EQ(Part.count("goto L_401040;"), 1u) << Nonempty;
  EXPECT_EQ(Part.count("goto L_401050;"), 1u) << Nonempty;
  EXPECT_EQ(Part.count("goto L_401060;"), 1u) << Nonempty;
  EXPECT_LT(Part.find("L_401050:"), Part.find("release_first(")) << Nonempty;
  EXPECT_LT(Part.find("release_first("), Part.find("L_401040:")) << Nonempty;
  EXPECT_TRUE(Part.contains("L_401040:\nL_401060:")) << Nonempty;
  EXPECT_LT(Part.find("L_401060:"), Part.find("_Unwind_Resume(")) << Nonempty;
  EXPECT_EQ(Part.count("_Unwind_Resume("), 1u) << Nonempty;

  const auto Back = Source(false, true);
  EXPECT_LT(Back.find("L_401040:"), Back.rfind("goto L_401040;")) << Back;
  EXPECT_NE(Back.rfind("goto L_401040;"), std::string::npos) << Back;
}

TEST(ItaniumHandlerBodies, AnInvokeDoesNotPreventAnOrdinaryLoopExit) {
  for (bool Named : {false, true}) {
    SCOPED_TRACE(Named);
    HighStmt Repeat, Stop;
    Repeat.Kind = StmtKind::Continue;
    Stop.Kind = StmtKind::Break;
    auto Step = statement(callAt("step", kRisky, kCall, true), kCall);
    std::vector<HighStmt> Take{Step, Repeat};
    if (Named) {
      Take.back().Addr = kOther;
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther;
      Take.insert(Take.begin(),
                  branch(call("skip_step", kRelease, {}), {Jump}));
    }
    auto Loop =
        branch(call("has_more", kRisky2, {}),
               {branch(call("ready", kDtor, {}), std::move(Take)), Stop});
    Loop.Kind = StmtKind::While;
    const auto Func = located(cleanupFunction(cleanupSites({{kCall, kPad}}),
                                              {Loop, ret(constant(7))}));
    const auto C = body(emit(Func, false));
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 1u) << C;
    EXPECT_EQ(Text.count("ready("), 1u) << C;
    EXPECT_EQ(Text.count("break;"), 1u) << C;
    EXPECT_EQ(Text.count("continue;"), Named ? 1u : 0u) << C;
    EXPECT_LT(C.find("ready("), C.find("neverd_eh_invoke(")) << C;
    if (Named)
      EXPECT_LT(C.find("neverd_eh_invoke("), C.find("break;")) << C;
    else
      EXPECT_LT(C.find("break;"), C.find("neverd_eh_invoke(")) << C;
  }
}

TEST(ItaniumHandlerBodies, AnEarlyReturnCannotBypassTheOtherArmsWork) {
  for (bool FallsThrough : {false, true}) {
    SCOPED_TRACE(FallsThrough);
    auto Check = branch(call("nested", kDtor, {}), {ret(constant(3))});
    std::vector<HighStmt> Path{Check,
                               statement(call("consume", kRelease, {}, true))};
    if (!FallsThrough)
      Path.push_back(ret(constant(2)));
    auto Split = branch(call("ready", kRisky2, {}), std::move(Path));
    auto Work = statement(callAt("step", kRisky, kCall, true), kCall);
    auto Gate =
        branch(call("scheduled", kBeginCatch, {}), {Split, ret(constant(1))});
    const auto Func = located(cleanupFunction(cleanupSites({{kCall, kPad}}),
                                              {Gate, Work, ret(constant(7))}));
    const auto C = body(emit(Func, false));
    EXPECT_EQ(llvm::StringRef(C).count("ready("), 1u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("return 1;"), 1u) << C;
    EXPECT_LT(C.find("nested("), C.find("consume(")) << C;
    if (FallsThrough)
      EXPECT_LT(C.find("consume("), C.find("return 1;")) << C;
    else {
      EXPECT_LT(C.find("return 1;"), C.find("nested(")) << C;
      EXPECT_LT(C.find("consume("), C.find("return 2;")) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, OneFailureArmCanOwnTheWholeRunsCleanup) {
  constexpr va_t Other = kPad + 16;
  enum class Path { Sequence, Choice, Later, Jump, Interior, Returns };
  for (Path P : {Path::Sequence, Path::Choice, Path::Later, Path::Jump,
                 Path::Interior, Path::Returns}) {
    SCOPED_TRACE(static_cast<int>(P));
    std::vector<std::pair<va_t, va_t>> Sites{
        {kCall, kPad}, {kOther, kPad}, {kLater, Other}};
    auto First = statement(callAt("first", kRisky, kCall, true), kCall);
    auto Second = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto Gate = branch(call("needed", kDtor + 64, {}), {First});
    if (P == Path::Choice) {
      Gate.Kind = StmtKind::IfElse;
      Gate.ElseBody.push_back(Second);
    } else {
      Gate.Body.push_back(Second);
    }
    std::vector<HighStmt> Work{
        Gate, statement(callAt("close", kRelease, kLater, true), kLater)};
    if (P == Path::Later) {
      Sites.emplace_back(kLater + 8, kPad);
      Work.push_back(
          statement(callAt("more", kDtor + 32, kLater + 8, true), kLater + 8));
    } else if (P == Path::Jump || P == Path::Interior) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = P == Path::Jump ? kPad : kPad + 8;
      Work.insert(Work.begin(),
                  branch(call("pending", kDtor + 72, {}), {Jump}));
    }
    Work.push_back(ret(constant(4)));
    auto Exit = P == Path::Returns
                    ? statement(call("notice", kDtor + 8, {}, true))
                    : resume(exception());
    if (P == Path::Interior)
      Exit.Addr = kPad + 8;
    auto F = located(cleanupFunction(
        cleanupSites(Sites), std::move(Work),
        {statement(call("release_one", kDtor, {}, true)), Exit, anchor(Other),
         statement(call("release_two", kDtor + 16, {}, true)),
         resume(exception())}));
    const auto C = body(emit(F, false));
    const llvm::StringRef Code(C);
    EXPECT_EQ(Code.count("neverd_eh_invoke("), P == Path::Later ? 4u : 3u) << C;
    EXPECT_EQ(Code.count("release_one("), 1u) << C;
    EXPECT_EQ(Code.count("release_two("), 1u) << C;
    EXPECT_EQ(Code.count("_Unwind_Resume("), P == Path::Returns ? 1u : 2u) << C;
    if (P == Path::Sequence || P == Path::Choice) {
      EXPECT_EQ(Code.count("goto L_401040;"), 0u) << C;
      EXPECT_EQ(Code.count("L_401040:"), 0u) << C;
      const auto Failed = C.find("if (eh_landed)");
      const auto Copy = C.find("eh_exception = ", Failed);
      EXPECT_LT(C.find("neverd_eh_invoke("), Failed) << C;
      EXPECT_LT(Failed, Copy) << C;
      EXPECT_LT(Copy, C.find("release_one(")) << C;
      EXPECT_LT(C.find("release_one("), C.find("_Unwind_Resume(")) << C;
      EXPECT_LT(C.find("_Unwind_Resume("), C.rfind("neverd_eh_invoke(")) << C;
    } else {
      EXPECT_NE(C.find("goto L_401040;"), std::string::npos) << C;
      EXPECT_LT(C.find("L_401040:"), C.find("release_one(")) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, ARelayCanCarryAVisibleSelectorOrClearItsKnownBit) {
  constexpr va_t Other = kPad + 16, Join = kPad + 32;
  enum class Path { Selector, Missing, Compute, NonPhi, Work, Entry, Deep };
  for (auto P : {Path::Selector, Path::Missing, Path::Compute, Path::NonPhi,
                 Path::Work, Path::Entry, Path::Deep}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto First = statement(callAt("read", kRisky, kCall, true), kCall);
    auto Next = statement(callAt("commit", kRisky2, kOther, true), kOther);
    if (P == Path::Deep) {
      for (unsigned I = 0; I < 6; ++I) {
        auto Guard = branch(call("needed", kDtor + 16, {}), {First});
        Guard.Body.insert(Guard.Body.begin(),
                          statement(call("begin", kDtor + 32, {}, true)));
        Guard.Kind = StmtKind::IfElse;
        Guard.ElseBody.push_back(statement(call("skip", kDtor + 64, {}, true)));
        First = std::move(Guard);
      }
    }
    auto Arm = branch(call("selected", kDtor, {}), {First});
    Arm.Kind = StmtKind::IfElse;
    Arm.ElseBody = {Next};

    auto Value = HighExpr::makeUnary(NdOp::INT_ZEXT, selector());
    Value->Type = NdType::makeInt(8, false);
    if (P == Path::Missing)
      Value = HighExpr::makeUndef(8);
    if (P == Path::Compute)
      Value = HighExpr::makeBinop(NdOp::INT_ADD, use(6), constant(3));
    auto Copy = assign(6, Value, kPad + 4);
    Copy.IsPhiCopy = P != Path::NonPhi;
    auto Go = anchor(kPad + 12);
    Go.Kind = StmtKind::Goto;
    Go.GotoTarget = Join;
    std::vector<HighStmt> Calls{assign(6, constant(7)), Arm, ret(use(6))};
    if (P == Path::Entry) {
      auto Also = Go;
      Also.Addr = kEntry + 4;
      Also.GotoTarget = kPad;
      Calls.insert(Calls.begin() + 1,
                   branch(call("already", kDtor + 8, {}), {Also}));
    }
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}, {kOther, Other}}),
                             std::move(Calls), {Copy});
    if (P == Path::Work)
      F.Body.push_back(statement(call("cleanup", kDtor + 16, {}, true)));
    const size_t From = F.Body.size();
    F.Body.push_back(Go);
    F.Body.push_back(anchor(Other));
    F.Body.push_back(assign(6, constant(9)));
    F.Body.push_back(anchor(Join));
    const size_t Consumer = F.Body.size();
    F.Body.push_back(
        statement(call("share", kRelease, {use(6)}, true), Join + 4));
    F.Body.push_back(resume(exception()));
    F = located(F);
    const auto Full = emit(F, /*Structured=*/false);
    const auto C = body(Full);
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(Text.count("share("), 1u) << C;
    ASSERT_EQ(Text.count("goto L_401060;"), 1u) << C;
    const auto Jump = C.find("goto L_401060;");
    if (P != Path::Selector && P != Path::Missing) {
      EXPECT_NE(C.find("goto L_401040;"), std::string::npos) << C;
      EXPECT_LT(C.find("L_401040:"), Jump) << C;
      continue;
    }
    EXPECT_EQ(Text.count("L_401040"), 0u) << C;
    EXPECT_LT(C.find("neverd_eh_invoke("), Jump) << C;
    EXPECT_LT(Jump, C.rfind("neverd_eh_invoke(")) << C;
    EXPECT_LT(Jump, C.find("L_401060:")) << C;
    EXPECT_LT(C.find("L_401060:"), C.find("share(")) << C;
    if (P == Path::Missing)
      EXPECT_NE(C.find("no recovered"), std::string::npos) << C;
    const auto Landing = C.find("eh_exception = ");
    const auto Transfer =
        C.find(P == Path::Missing ? "_known = 0;" : "eh_selector", Landing);
    EXPECT_LT(Landing, Transfer) << C;
    EXPECT_LT(Transfer, Jump) << C;
    // A PHI copy owns an edge, not a machine instruction. Only the
    // real jump and the call at the join should acquire source spans.
    const HighSourceMap Locations{
        observeHighStatement(F.Entry, {kPad + 4, 0}, F.Body[From - 1]),
        observeHighStatement(F.Entry, {kPad + 12, 0}, F.Body[From]),
        observeHighStatement(F.Entry, {Join + 4, 0}, F.Body[Consumer])};
    checkLandingSpans(F, Locations, Full, "goto L_401060;", "share(");
  }
}

TEST(ItaniumHandlerBodies, APrivateReleaseCanSupplyTheNextPadsIncomingCopies) {
  constexpr va_t Other = kPad + 16, Join = kPad + 32;
  enum class Path { Private, Selector, Twice, After, Ordinary, Bare, Deep };
  for (auto P : {Path::Private, Path::Selector, Path::Twice, Path::After,
                 Path::Ordinary, Path::Bare, Path::Deep}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto First = statement(callAt("read", kRisky, kCall, true), kCall);
    auto Last = statement(callAt("check", kRisky2, kOther, true), kOther);
    if (P == Path::Deep) {
      for (unsigned I = 0; I < 6; ++I) {
        auto Guard = branch(call("needed", kDtor + 16, {}), {First});
        Guard.Body.insert(Guard.Body.begin(),
                          statement(call("begin", kDtor + 32, {}, true)));
        Guard.Kind = StmtKind::IfElse;
        Guard.ElseBody.push_back(statement(call("skip", kDtor + 64, {}, true)));
        First = std::move(Guard);
      }
    }
    auto Release = statement(call("release_inner", kDtor, {}, true), kPad + 4);
    auto Value = constant(3);
    if (P == Path::Selector) {
      Value = HighExpr::makeUnary(NdOp::INT_ZEXT, selector());
      Value->Type = NdType::makeInt(8, false);
    }
    auto Copy = assign(6, Value, kPad + 8);
    Copy.IsPhiCopy = P != Path::Ordinary;
    auto Go = anchor(kPad + 12);
    Go.Kind = StmtKind::Goto;
    Go.GotoTarget = Join;
    std::vector<HighStmt> Tail{Release};
    if (P == Path::Twice)
      Tail.push_back(statement(call("another", kDtor + 80, {}, true)));
    if (P != Path::Bare)
      Tail.push_back(Copy);
    if (P == Path::After)
      std::swap(Tail.front(), Tail.back());
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}, {kOther, Other}}),
                             {assign(6, constant(7)), First, Last, ret(use(6))},
                             std::move(Tail));
    const size_t From = F.Body.size();
    F.Body.push_back(Go);
    F.Body.push_back(anchor(Other));
    F.Body.push_back(assign(6, constant(9)));
    F.Body.push_back(anchor(Join));
    F.Body.push_back(
        statement(call("release_outer", kRelease, {use(6)}, true), Join + 4));
    F.Body.push_back(resume(exception()));
    F = located(F);
    const auto Full = emit(F, /*Structured=*/false);
    const auto C = body(Full);
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(Text.count("release_inner("), 1u) << C;
    EXPECT_EQ(Text.count("release_outer("), 1u) << C;
    EXPECT_EQ(Text.count("another("), P == Path::Twice ? 1u : 0u) << C;
    ASSERT_EQ(Text.count("goto L_401060;"), 1u) << C;
    const auto Jump = C.find("goto L_401060;");
    const auto Work = C.find("release_inner(");
    EXPECT_LT(Work, Jump) << C;
    EXPECT_LT(Jump, C.find("release_outer(")) << C;
    if (P != Path::Private && P != Path::Selector) {
      EXPECT_NE(C.find("goto L_401040;"), std::string::npos) << C;
      EXPECT_LT(C.find("L_401040:"), Work) << C;
      continue;
    }
    EXPECT_EQ(Text.count("L_401040"), 0u) << C;
    EXPECT_LT(C.find("neverd_eh_invoke("), Work) << C;
    const auto Edge =
        C.find(P == Path::Selector ? "eh_selector" : " = 3;", Work);
    EXPECT_LT(Work, Edge) << C;
    EXPECT_LT(Edge, Jump) << C;
    EXPECT_LT(Jump, C.rfind("neverd_eh_invoke(")) << C;
    const HighSourceMap Locations{
        observeHighStatement(F.Entry, {kPad + 4, 0}, F.Body[From - 2]),
        observeHighStatement(F.Entry, {kPad + 12, 0}, F.Body[From])};
    checkLandingSpans(F, Locations, Full, "release_inner(", "goto L_401060;");
  }
}

TEST(ItaniumHandlerBodies, APrivateCleanupKeepsItsLandingCopiesInOrder) {
  enum class Path { Selector, Missing, Folded, Compute, NonPhi, Continue };
  for (auto P : {Path::Selector, Path::Missing, Path::Folded, Path::Compute,
                 Path::NonPhi, Path::Continue}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto Risk = statement(callAt("read", kRisky, kCall, true), kCall);
    auto Gate = branch(use(1), {Risk});
    Gate.Kind = StmtKind::IfElse;
    Gate.ElseBody = {statement(call("observe", kDtor, {}, true))};
    auto Source = HighExpr::makeUnary(NdOp::INT_ZEXT, selector());
    Source->Type = NdType::makeInt(8, false);
    if (P == Path::Compute)
      Source = HighExpr::makeBinop(NdOp::INT_ADD, use(1), constant(3));
    if (P == Path::Missing || P == Path::Folded)
      Source = HighExpr::makeUndef(8);
    auto Copy = assign(6, Source, kPad + 4);
    Copy.IsPhiCopy = P != Path::NonPhi;
    auto Stop = resume(exception());
    if (P == Path::Continue) {
      Stop = anchor(kPad + 12);
      Stop.Kind = StmtKind::Goto;
      Stop.GotoTarget = kPad + 24;
    }
    auto F = cleanupFunction(
        cleanupSites({{kCall, kPad}}),
        {assign(1, call("test", kRelease, {})), Gate, ret(constant(4))},
        {Copy, statement(call("release", kDtor + 8, {use(6)}, true)), Stop});
    if (P == Path::Missing) {
      F.Body[2] = ret(use(6));
      F.Body.insert(F.Body.begin(), assign(6, constant(7)));
    }
    if (P == Path::Continue) {
      F.Body.push_back(anchor(kPad + 24));
      F.Body.push_back(ret(constant(7)));
    }
    const auto C = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("release("), 1u) << C;
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 1u) << C;
    if (P != Path::Selector && P != Path::Missing) {
      EXPECT_NE(C.find("goto L_401040;"), std::string::npos) << C;
      EXPECT_LT(C.find("L_401040:"), C.find("release(")) << C;
      continue;
    }
    EXPECT_EQ(Text.count("goto "), 0u) << C;
    EXPECT_EQ(Text.count("_Unwind_Resume("), 1u) << C;
    EXPECT_LT(C.find("neverd_eh_invoke("), C.find("release(")) << C;
    EXPECT_LT(C.find("release("), C.find("_Unwind_Resume(")) << C;
    EXPECT_LT(C.find("_Unwind_Resume("), C.find("observe(")) << C;
    if (P == Path::Selector)
      EXPECT_LT(C.find("eh_selector = "), C.find("release(")) << C;
    else {
      EXPECT_LT(C.find("_known = 0;", C.find("neverd_eh_invoke(")),
                C.find("release("))
          << C;
      EXPECT_NE(C.find("no recovered"), std::string::npos) << C;
      EXPECT_LT(C.find("no recovered"), C.find("observe(")) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, APrivateCleanupReloadsItsSpillAfterTheCall) {
  constexpr va_t Other = kPad + 0x20;
  enum class Path { Own, Different, Replaced, Ordinary };
  for (auto P : {Path::Own, Path::Different, Path::Replaced, Path::Ordinary}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto Arg = [] {
      MedVar V = var(0);
      V.Kind = MedVar::Param;
      return HighExpr::makeVar(V, NdType::makeInt(8, false));
    };
    auto Slot = [&](unsigned Offset) {
      return HighExpr::makeBinop(NdOp::INT_ADD, Arg(), constant(Offset));
    };
    auto First = statement(callAt("open", kRisky, kCall, true), kCall);
    auto Last = statement(callAt("read", kRisky2, kOther, true), kOther);
    auto Handle = branch(call("needed", kDtor + 64, {}), {First});
    Handle.Kind = StmtKind::IfElse;
    Handle.ElseBody = {statement(call("skip", kDtor + 48, {}, true))};
    HighStmt Spill;
    Spill.Kind = StmtKind::Store;
    Spill.Addr = kPad + 4;
    Spill.StoreAddr = Slot(16);
    Spill.StoreVal = P == Path::Replaced ? constant(7) : exception();
    auto Kind = Spill;
    Kind.Addr = kPad + 8;
    Kind.StoreAddr = Slot(24);
    Kind.StoreVal = selector();
    auto Release =
        statement(call("release", kDtor, {Slot(16)}, true), kPad + 12);
    auto Read = HighExpr::makeLoad(Slot(P == Path::Different ? 32 : 16),
                                   NdType::makeInt(8, false));
    auto Reload = assign(6, Read, kPad + 16);
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}, {kOther, Other}}),
                             {Handle, Last, ret(constant(4))},
                             {Spill, Kind, Release, Reload, resume(use(6)),
                              anchor(Other), resume(exception())});
    F.Params = {{"arg0", NdType::makeInt(8, false)}};
    if (P == Path::Ordinary) {
      auto Jump = anchor(kLater);
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = Spill.Addr;
      F.Body.insert(F.Body.begin(), branch(Arg(), {Jump}));
    }
    F = located(F);
    const auto Full = emit(F, false);
    const auto Begin = Full.find("guarded(uint64_t arg0) {");
    ASSERT_NE(Begin, std::string::npos) << Full;
    const auto C = Full.substr(Begin);
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(Text.count("release("), 1u) << C;
    EXPECT_EQ(Text.count("_Unwind_Resume("), 2u) << C;
    if (P != Path::Own) {
      EXPECT_NE(C.find("goto L_401040;"), std::string::npos) << C;
      continue;
    }
    EXPECT_EQ(Text.count("L_401040"), 0u) << C;
    EXPECT_EQ(Text.count("no recovered semantics"), 0u) << C;
    auto Save = C.find("*(uint64_t *)(arg0 + 0x10) = eh_exception;");
    auto Select = C.find("*(int32_t *)(arg0 + 0x18) = eh_selector;");
    auto Call = C.find("release(arg0 + 0x10);");
    auto Load = C.find("t6 = *(uint64_t *)(arg0 + 0x10);", Call);
    auto Exit = C.find("_Unwind_Resume((void *)t6);");
    EXPECT_LT(Save, Select) << C;
    EXPECT_LT(Select, Call) << C;
    EXPECT_LT(Call, Load) << C;
    EXPECT_LT(Load, Exit) << C;
    EXPECT_NE(C.find("skip("), std::string::npos);
    EXPECT_LT(Exit, C.find("skip(")) << C;
    const HighSourceMap Locations{
        observeHighStatement(F.Entry, {Spill.Addr, 0}, F.Body[4]),
        observeHighStatement(F.Entry, {Reload.Addr, 0}, F.Body[7])};
    checkLandingSpans(F, Locations, Full, "eh_exception", "t6 =");
  }
}

TEST(ItaniumHandlerBodies, APrivateExitCanResumeAtTheFailingBridge) {
  constexpr va_t Other = kPad + 0x10;
  enum class Path {
    Straight,
    Direct,
    Release,
    Unused,
    Terminal,
    Save,
    Single,
    Scalar,
    Fetch,
    Ordinary,
    Interior,
    Shared,
    Returns,
    Pair,
    Longer
  };
  for (Path P : {Path::Straight, Path::Direct, Path::Release, Path::Unused,
                 Path::Terminal, Path::Save, Path::Single, Path::Scalar,
                 Path::Fetch, Path::Ordinary, Path::Interior, Path::Shared,
                 Path::Returns, Path::Pair, Path::Longer}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto Sites = cleanupSites({{kCall, kPad},
                               {kOther, Other},
                               {kLater, P == Path::Shared ? kPad : Other}});
    std::vector<HighStmt> Body{
        statement(callAt("open", kRisky, kCall, true), kCall),
        statement(callAt("read", kRisky2, kOther, true), kOther),
        statement(callAt("close", kRelease, kLater, true), kLater),
        ret(constant(4))};
    if (P == Path::Single) {
      Sites = cleanupSites({{kCall, kPad}});
      Body.erase(Body.begin() + 1, Body.begin() + 3);
    }
    // For a straight call, the pad is already next inside its break scope.
    // A choice cannot fall through to the pad from one arm.
    if (P != Path::Straight) {
      auto Gate = branch(call("needed", kDtor + 0x40, {}), {Body.front()});
      Gate.Kind = StmtKind::IfElse;
      Gate.ElseBody = {statement(call("observe", kDtor + 0x48, {}, true))};
      Body.front() = std::move(Gate);
    }
    if (P == Path::Ordinary || P == Path::Interior) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = P == Path::Ordinary ? kPad : kPad + 8;
      Body.insert(Body.begin(),
                  branch(call("pending", kBeginCatch, {}), {Jump}));
    }
    std::vector<HighStmt> Pad;
    if (P == Path::Save || P == Path::Single)
      Pad.push_back(assign(6, exception()));
    if (P == Path::Scalar)
      Pad.push_back(assign(6, constant(3)));
    if (P == Path::Fetch)
      Pad.push_back(assign(6, call("fetch_object", kDtor + 0x50, {})));
    if (P == Path::Scalar)
      Pad.push_back(statement(call("release_one", kDtor, {use(6)}, true)));
    else if (P == Path::Unused)
      Pad.push_back(assign(7, call("release_one", kDtor, {})));
    else if (P != Path::Direct)
      Pad.push_back(statement(call("release_one", kDtor, {}, true)));
    if (P == Path::Pair || P == Path::Longer)
      Pad.push_back(statement(call("release_two", kDtor + 8, {}, true)));
    if (P == Path::Longer)
      Pad.push_back(statement(call("release_three", kDtor + 16, {}, true)));
    auto Exit =
        P == Path::Returns
            ? statement(call("notify", kDtor + 16, {}, true))
            : resume(P == Path::Save || P == Path::Fetch || P == Path::Single
                         ? use(6)
                         : exception());
    if (P == Path::Interior)
      Exit.Addr = kPad + 8;
    if (P == Path::Unused || P == Path::Terminal)
      Exit = assign(8, Exit.CallExpr);
    Pad.push_back(Exit);
    if (P != Path::Single) {
      Pad.push_back(anchor(Other));
      Pad.push_back(statement(call("other_release", kDtor + 24, {}, true)));
      Pad.push_back(resume(exception()));
    }
    auto F = located(
        cleanupFunction(std::move(Sites), std::move(Body), std::move(Pad)));
    const auto C = body(emit(F, false));
    const llvm::StringRef Code(C);
    EXPECT_EQ(Code.count("neverd_eh_invoke("), P == Path::Single ? 1u : 3u)
        << C;
    EXPECT_EQ(Code.count("release_one("), P == Path::Direct ? 0u : 1u) << C;
    EXPECT_EQ(Code.count("other_release("), P == Path::Single ? 0u : 1u) << C;
    EXPECT_EQ(Code.count("_Unwind_Resume("),
              P == Path::Returns || P == Path::Single ? 1u : 2u)
        << C;
    if (P == Path::Single) {
      // The success path and the other arm must not enter the cleanup.
      EXPECT_EQ(Code.count("goto "), 0u) << C;
      EXPECT_EQ(Code.count("L_401040:"), 0u) << C;
      EXPECT_EQ(Code.count(" = eh_exception;"), 0u) << C;
      EXPECT_EQ(Code.count("observe("), 1u) << C;
      auto End = C.find("_Unwind_Resume((void *)eh_exception);");
      EXPECT_LT(C.find("if (neverd_eh_invoke("), C.find("release_one(")) << C;
      EXPECT_LT(C.find("release_one("), End) << C;
      EXPECT_LT(End, C.find("observe(")) << C;
      EXPECT_LT(C.find("observe("), C.find("return ")) << C;
    } else if (P == Path::Straight) {
      EXPECT_EQ(Code.count("L_401040:"), 1u) << C;
      EXPECT_EQ(Code.count("goto L_401040;"), 0u) << C;
      EXPECT_LT(C.find("L_401040:"), C.find("release_one(")) << C;
    } else if (P == Path::Direct || P == Path::Release || P == Path::Save ||
               P == Path::Scalar || P == Path::Unused || P == Path::Terminal ||
               P == Path::Pair) {
      EXPECT_EQ(Code.count("goto L_401040;"), 0u) << C;
      EXPECT_EQ(Code.count("L_401040:"), 0u) << C;
      const auto Leave = C.find("_Unwind_Resume(");
      EXPECT_LT(C.find("neverd_eh_invoke("), Leave) << C;
      EXPECT_LT(Leave, C.rfind("neverd_eh_invoke(")) << C;
      if (P != Path::Direct)
        EXPECT_LT(C.find("release_one("), Leave) << C;
      if (P == Path::Unused || P == Path::Terminal) {
        EXPECT_EQ(Code.count(" = release_one("), 0u) << C;
        EXPECT_EQ(Code.count(" = _Unwind_Resume("), 0u) << C;
      }
      if (P == Path::Save) {
        EXPECT_EQ(Leave, C.find("_Unwind_Resume((void *)eh_exception);")) << C;
        EXPECT_EQ(Code.count(" = eh_exception;"), 0u) << C;
      }
      if (P == Path::Scalar) {
        EXPECT_EQ(Code.count(" = 3;"), 0u) << C;
        EXPECT_EQ(Code.count("release_one((uint64_t)3);"), 1u) << C;
        EXPECT_LT(C.find("neverd_eh_invoke("), C.find("release_one(")) << C;
      }
    } else {
      EXPECT_EQ(Code.count("L_401040:"), 1u) << C;
      EXPECT_LT(C.find("L_401040:"), C.find("release_one(")) << C;
    }
    if (P == Path::Pair || P == Path::Longer) {
      EXPECT_EQ(Code.count("release_two("), 1u) << C;
      EXPECT_LT(C.find("release_one("), C.find("release_two(")) << C;
      EXPECT_LT(C.find("release_two("), C.find("_Unwind_Resume(")) << C;
    }
    if (P == Path::Longer) {
      EXPECT_EQ(Code.count("release_three("), 1u) << C;
      EXPECT_LT(C.find("release_two("), C.find("release_three(")) << C;
      EXPECT_LT(C.find("release_three("), C.find("_Unwind_Resume(")) << C;
    }
    if (P == Path::Fetch)
      EXPECT_LT(C.find("L_401040:"), C.find("fetch_object(")) << C;
    if (P == Path::Interior)
      EXPECT_NE(Code.find("goto L_401048;"), llvm::StringRef::npos) << C;
  }
}

TEST(ItaniumHandlerBodies, KeepADeepCleanupOutOfTheInnermostArm) {
  // A ladder of else-if tests is still shallow. A prefix in every
  // nested arm forces actual scopes before the call.
  for (unsigned Levels : {1u, 4u, 5u, 6u})
    for (bool Ladder : {false, true}) {
      SCOPED_TRACE(Levels);
      SCOPED_TRACE(Ladder);
      auto Action = statement(callAt("open", kRisky, kCall, true), kCall);
      for (unsigned I = 0; I < Levels; ++I) {
        auto Arm = branch(call("needed", kDtor + 16, {}), {std::move(Action)});
        if (!Ladder)
          Arm.Body.insert(Arm.Body.begin(),
                          statement(call("step", kDtor + 32, {}, true)));
        Arm.Kind = StmtKind::IfElse;
        Arm.ElseBody = {statement(call("observe", kDtor + 24, {}, true))};
        Action = std::move(Arm);
      }
      auto F = cleanupFunction(cleanupSites({{kCall, kPad}}),
                               {std::move(Action), ret(constant(4))});
      const auto C = body(emit(located(F), /*Structured=*/false));
      const llvm::StringRef Code(C);
      EXPECT_EQ(Code.count("neverd_eh_invoke("), 1u) << C;
      EXPECT_EQ(Code.count("held_dtor("), 1u) << C;
      EXPECT_EQ(Code.count("_Unwind_Resume("), 1u) << C;
      const bool Inside = Ladder || Levels <= 4;
      EXPECT_EQ(Code.count("step("), Ladder ? 0u : Levels) << C;
      EXPECT_EQ(Code.count("observe("), Levels) << C;
      EXPECT_EQ(Code.count("goto L_401040;"), Inside ? 0u : 1u) << C;
      EXPECT_EQ(Code.count("L_401040:"), Inside ? 0u : 1u) << C;
      EXPECT_LT(C.find("neverd_eh_invoke("), C.find("held_dtor(")) << C;
      EXPECT_LT(C.find("held_dtor("), C.find("_Unwind_Resume(")) << C;
      EXPECT_EQ(C.find("held_dtor(") < C.find("return 4;"), Inside) << C;
    }
}

TEST(ItaniumHandlerBodies, APrivateCopyCanFollowANonreturningCleanup) {
  constexpr va_t Relay = kPad + 16, Other = kPad + 32, Join = kPad + 48;
  enum class Entry { Closed, Fallthrough, Branch };
  for (auto Path : {Entry::Closed, Entry::Fallthrough, Entry::Branch}) {
    SCOPED_TRACE(static_cast<int>(Path));
    auto First = statement(callAt("open", kRisky, kCall, true), kCall);
    auto Second = statement(callAt("read", kRisky2, kOther, true), kOther);
    auto Third = statement(callAt("close", kRelease, kLater, true), kLater);
    auto Stop = call("stop", kDtor, {exception()}, true);
    Stop->DoesNotReturn = Path != Entry::Fallthrough;
    auto Jump = anchor(Relay + 8);
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = Join;
    auto Copy = assign(6, constant(3), Relay + 4);
    Copy.IsPhiCopy = true;
    std::vector<HighStmt> Calls{First, Second, Third, ret(constant(4))};
    if (Path == Entry::Branch) {
      auto Direct = Jump;
      Direct.Addr = kEntry + 1;
      Direct.GotoTarget = Relay;
      Calls.insert(Calls.begin(),
                   branch(call("retry", kEndCatch, {}), {Direct}));
    }
    auto F = cleanupFunction(
        cleanupSites({{kCall, kPad}, {kOther, Relay}, {kLater, Other}}),
        std::move(Calls),
        {statement(Stop), anchor(Relay), Copy, Jump, anchor(Other),
         assign(6, constant(8)), anchor(Join),
         statement(call("finish", kBeginCatch, {use(6)}, true)),
         resume(exception())});
    const auto Text = body(emit(located(F), false));
    const llvm::StringRef C(Text);
    EXPECT_EQ(C.count("neverd_eh_invoke("), 3u) << Text;
    EXPECT_EQ(C.count("stop("), 1u) << Text;
    EXPECT_EQ(C.count("finish("), 1u) << Text;
    EXPECT_EQ(C.count(" = 3;"), 1u) << Text;
    EXPECT_EQ(C.count("goto L_401070;"), 1u) << Text;
    EXPECT_LT(C.find(" = 3;"), C.find("goto L_401070;")) << Text;
    EXPECT_LT(C.find(" = 8;"), C.find("L_401070:")) << Text;
    EXPECT_LT(C.find("L_401070:"), C.find("finish(")) << Text;
    if (Path == Entry::Closed) {
      EXPECT_FALSE(C.contains("L_401050")) << Text;
      EXPECT_LT(C.find("neverd_eh_invoke("), C.find(" = 3;")) << Text;
      EXPECT_LT(C.find("goto L_401070;"), C.rfind("neverd_eh_invoke(")) << Text;
    } else {
      EXPECT_TRUE(C.contains("goto L_401050;")) << Text;
      EXPECT_LT(C.find("stop("), C.find("L_401050:")) << Text;
      EXPECT_LT(C.find("L_401050:"), C.find(" = 3;")) << Text;
    }
  }
}

TEST(ItaniumHandlerBodies, OnlyTheFailingBridgeSuppliesAPrivateCleanupCopy) {
  constexpr va_t Other = kPad + 0x10, Finish = kPad + 0x30;
  enum class Entry { Private, Deep, Shared, Ordinary, Interior, Work, Missing };
  for (auto Kind : {Entry::Private, Entry::Deep, Entry::Shared, Entry::Ordinary,
                    Entry::Interior, Entry::Work, Entry::Missing}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    auto One = statement(callAt("open", kRisky, kCall, true), kCall);
    auto Two = statement(callAt("read", kRisky2, kOther, true), kOther);
    auto Last = statement(callAt("close", kRelease, kLater, true), kLater);
    auto Table = cleanupSites({{kCall, kPad},
                               {kOther, Other},
                               {kLater, Kind == Entry::Shared ? kPad : Other}});
    HighStmt Jump;
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = Finish;
    auto Extra = statement(call("also_release", kRelease, {}, true));
    std::vector<HighStmt> Body{One, Two, Last, ret(constant(4))};
    if (Kind == Entry::Deep) {
      for (unsigned I = 0; I != 6; ++I) {
        auto Arm = branch(call("needed", kDtor + 16, {}), {Body.front()});
        Arm.Body.insert(Arm.Body.begin(),
                        statement(call("step", kDtor + 32, {}, true)));
        Arm.Kind = StmtKind::IfElse;
        Arm.ElseBody.push_back(
            statement(call("observe", kDtor + 64, {}, true)));
        Body.front() = std::move(Arm);
      }
    }
    if (Kind == Entry::Ordinary || Kind == Entry::Interior) {
      auto Direct = Jump;
      Direct.GotoTarget = Kind == Entry::Ordinary ? kPad : kPad + 8;
      Body.insert(Body.begin(),
                  branch(call("pending", kBeginCatch, {}), {Direct}));
    }
    std::vector<HighStmt> Tail{
        assign(6, constant(3)),
        Jump,
        anchor(Other),
        assign(6, constant(8)),
        Jump,
        anchor(Finish),
        statement(call("release_saved", kDtor, {use(6)}, true)),
        resume(exception())};
    if (Kind == Entry::Interior)
      Tail.front().Addr = kPad + 8;
    if (Kind == Entry::Missing) {
      // A private bridge still has to name the cleanup it jumps to.
      Tail[1].GotoTarget = kPad + 0x28;
      auto F = located(
          cleanupFunction(std::move(Table), std::move(Body), std::move(Tail)));
      EXPECT_THROW(emit(F, false), std::invalid_argument);
      continue;
    }
    if (Kind == Entry::Work)
      Tail.insert(Tail.begin(), Extra);
    auto C = body(emit(located(cleanupFunction(
                           std::move(Table), std::move(Body), std::move(Tail))),
                       false));
    const llvm::StringRef Code(C);
    EXPECT_EQ(Code.count("neverd_eh_invoke("), 3u) << C;
    EXPECT_EQ(Code.count("release_saved("), 1u) << C;
    EXPECT_EQ(Code.count("also_release("), Kind == Entry::Work ? 1u : 0u) << C;
    if (Kind == Entry::Ordinary)
      EXPECT_NE(Code.count("goto L_401040;"), 0u) << C;
    if (Kind == Entry::Interior) {
      EXPECT_NE(Code.count("goto L_401048;"), 0u) << C;
      EXPECT_EQ(Code.count("L_401048:"), 1u) << C;
    }
    if (Kind == Entry::Deep)
      EXPECT_EQ(Code.count("step("), 6u) << C;
    if (Kind == Entry::Private || Kind == Entry::Deep) {
      EXPECT_EQ(Code.count("goto L_401040;"), 0u) << C;
      EXPECT_EQ(Code.count("L_401040:"), 0u) << C;
      EXPECT_NE(Code.count("goto L_401070;"), 0u) << C;
      EXPECT_LT(C.find("neverd_eh_invoke("), C.find(" = 3;")) << C;
      EXPECT_LT(C.find(" = 3;"), C.find("goto L_401070;")) << C;
      EXPECT_LT(C.find("goto L_401070;"), C.rfind("neverd_eh_invoke(")) << C;
    } else {
      EXPECT_NE(Code.count("L_401040:"), 0u) << C;
      EXPECT_LT(C.find("L_401040:"), C.find(" = 3;")) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, ADetachedRelayCanJoinALaterPeerButNotItsWork) {
  constexpr va_t Last = kEntry + 0x30, Left = kPad + 0x10, Other = kPad + 0x20;
  constexpr va_t Right = kPad + 0x30, Detour = kPad + 0x34,
                 Finish = kPad + 0x38;
  auto Source = [&](bool Detached, bool Marked, bool HasWork) {
    auto Sites = cleanupSites(
        {{kCall, kPad}, {kOther, Left}, {kLater, Other}, {Last, Right}});
    auto First = statement(callAt("first", kRisky, kCall, true), kCall);
    auto Second = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto Third = statement(callAt("third", kRelease, kLater, true), kLater);
    auto Fourth = assign(1, callAt("fourth", kRelease + 16, Last), Last);
    auto F = cleanupFunction(std::move(Sites),
                             {First, Second, Third, Fourth, ret(use(1))},
                             {statement(call("handle", kDtor, {}, true))});
    auto Jump = [](va_t From, va_t To) {
      auto J = anchor(From);
      J.Kind = StmtKind::Goto;
      J.GotoTarget = To;
      return J;
    };
    if (Detached)
      F.Body.push_back(ret(constant(7)));
    const size_t From = F.Body.size();
    F.Body.push_back(Jump(Left, Finish));
    F.Body.push_back(anchor(Other));
    F.Body.push_back(statement(call("other_work", kBeginCatch, {}, true)));
    F.Body.push_back(Jump(Other + 4, Detour));
    if (Marked) {
      auto Entry = anchor(Right);
      Entry.Kind = StmtKind::Nop;
      F.Body.push_back(Entry);
    }
    if (HasWork)
      F.Body.push_back(
          statement(callAt("right_work", kDtor, Right, true), Right));
    const size_t To = F.Body.size();
    F.Body.push_back(Jump(Right, Finish));
    F.Body.push_back(anchor(Detour));
    F.Body.push_back(ret(constant(9)));
    F.Body.push_back(anchor(Finish));
    F.Body.push_back(resume(exception()));
    F = located(F);
    const auto C = emit(F, /*Structured=*/false);
    if (Detached && !HasWork) {
      const HighSourceMap Locations{
          observeHighStatement(F.Entry, {Left, 0}, F.Body[From]),
          observeHighStatement(F.Entry, {Right, 0}, F.Body[To])};
      checkLandingSpans(F, Locations, C, "L_401050:", "goto L_401078;");
    }
    return body(C);
  };
  for (bool Marked : {false, true}) {
    const auto Together = Source(true, Marked, false);
    const llvm::StringRef Text(Together);
    EXPECT_EQ(Text.count("goto L_401078;"), 1u) << Together;
    EXPECT_LT(Text.find("other_work("), Text.find("L_401050:")) << Together;
    EXPECT_LT(Text.find("L_401050:"), Text.find("L_401070:")) << Together;
    EXPECT_LT(Text.find("L_401070:"), Text.find("goto L_401078;")) << Together;
    EXPECT_LT(Text.find("goto L_401078;"), Text.find("L_401074:")) << Together;
    EXPECT_LT(Text.find("L_401074:"), Text.find("return 9;")) << Together;
    const auto Falls = Source(false, Marked, false);
    EXPECT_EQ(llvm::StringRef(Falls).count("goto L_401078;"), 2u) << Falls;
    EXPECT_LT(Falls.find("L_401050:"), Falls.find("other_work(")) << Falls;
    const auto Separate = Source(true, Marked, true);
    EXPECT_LT(Separate.find("L_401050:"), Separate.find("other_work("))
        << Separate;
    EXPECT_LT(Separate.find("goto L_401078;"), Separate.find("right_work("))
        << Separate;
  }
}

TEST(ItaniumHandlerBodies, ADetachedPadKeepsItsLabelAtTheCleanup) {
  constexpr va_t LastCall = kEntry + 0x30;
  constexpr va_t Relay = kPad + 0x10, Other = kPad + 0x20, Shared = kPad + 0x30;
  enum class Check {
    None,
    BeforeLabel,
    AfterLabel,
    Action,
    Choice,
    AlternativeEntry,
    NestedEntry,
    Copies,
    Visible,
    Gap
  };
  enum class Scope { Function, Arm, Loop, Outside };
  auto Source = [&](bool FallsThrough, bool Marked, bool EmptyFirst = false,
                    Check Place = Check::None, Scope List = Scope::Function) {
    auto Sites = cleanupSites(
        {{kCall, kPad}, {kOther, Relay}, {kLater, Other}, {LastCall, Shared}});
    auto First = statement(callAt("first", kRisky, kCall, true), kCall);
    auto Second = statement(callAt("second", kRisky2, kOther, true), kOther);
    auto Third = statement(callAt("third", kRelease, kLater, true), kLater);
    auto Fourth =
        assign(1, callAt("fourth", kRelease + 16, LastCall), LastCall);
    auto Jump = anchor(Relay);
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = Shared;
    auto F = cleanupFunction(std::move(Sites),
                             {First, Second, Third, Fourth, ret(use(1))},
                             {statement(call("handle", kDtor, {}, true))});
    const size_t Start = F.Body.size();
    if (EmptyFirst) {
      F.Body.pop_back();
      auto &ToRelay = F.Body.back();
      ToRelay.Kind = StmtKind::Goto;
      ToRelay.GotoTarget = Relay;
    } else if (!FallsThrough)
      F.Body.push_back(ret(constant(7)));
    if (Marked) {
      auto Marker = anchor(Relay);
      Marker.Kind = StmtKind::Nop;
      F.Body.push_back(Marker);
    }
    if (Place == Check::Copies || Place == Check::Visible ||
        Place == Check::Gap) {
      F.Body.push_back(assign(7, constant(8), Relay));
      if (Place == Check::Visible)
        F.Body.push_back(assign(8, callAt("update", kDtor, Relay), Relay));
      F.Body.push_back(
          assign(9, constant(10), Place == Check::Gap ? Relay + 1 : Relay));
    }
    F.Body.push_back(Jump);
    F.Body.push_back(anchor(Other));
    F.Body.push_back(statement(call("release_other", kBeginCatch, {}, true)));
    auto Decide = branch(call("finish", kRisky2, {}), {ret(constant(9))});
    if (Place == Check::BeforeLabel)
      F.Body.push_back(Decide);
    if (Place == Check::Action || Place == Check::NestedEntry ||
        Place == Check::Choice || Place == Check::AlternativeEntry) {
      auto Guard = branch(call("ready", kRisky2, {}),
                          {statement(call("adjust", kDtor, {}, true))});
      if (Place == Check::Choice || Place == Check::AlternativeEntry) {
        Guard.Kind = StmtKind::IfElse;
        Guard.ElseBody = {statement(call("alternate", kDtor + 8, {}, true))};
        if (Place == Check::AlternativeEntry)
          Guard.ElseBody.insert(Guard.ElseBody.begin(), anchor(Shared));
      }
      if (Place == Check::NestedEntry)
        Guard.Body.insert(Guard.Body.begin(), anchor(Shared));
      F.Body.push_back(Guard);
    }
    const size_t AtCleanup = F.Body.size();
    F.Body.push_back(anchor(Shared));
    if (Place == Check::AfterLabel)
      F.Body.push_back(Decide);
    F.Body.push_back(resume(exception()));
    if (List != Scope::Function) {
      auto Guard = branch(call("again", kDtor, {}), {});
      if (List == Scope::Loop)
        Guard.Kind = StmtKind::While;
      const size_t End = List == Scope::Outside ? AtCleanup : F.Body.size();
      Guard.Body.assign(F.Body.begin() + Start, F.Body.begin() + End);
      F.Body.erase(F.Body.begin() + Start, F.Body.begin() + End);
      F.Body.insert(F.Body.begin() + Start, std::move(Guard));
    }
    return body(emit(located(F), /*Structured=*/false));
  };
  for (bool Marker : {false, true}) {
    for (auto List : {Scope::Arm, Scope::Loop, Scope::Outside}) {
      for (bool Falls : {true, false}) {
        SCOPED_TRACE(static_cast<int>(List));
        SCOPED_TRACE(Marker);
        SCOPED_TRACE(Falls);
        const auto Nested = Source(Falls, Marker, false, Check::None, List);
        const llvm::StringRef Text(Nested);
        EXPECT_EQ(Text.count("L_401050:"), 1u) << Nested;
        EXPECT_EQ(Text.count("L_401070:"), 1u) << Nested;
        EXPECT_EQ(Text.count("neverd_eh_invoke("), 4u) << Nested;
        EXPECT_LT(Text.find("again("), Text.find("L_401050:")) << Nested;
        EXPECT_LT(Text.find("release_other("), Text.find("L_401070:"))
            << Nested;
        if (!Falls && List != Scope::Outside) {
          EXPECT_TRUE(Text.contains("L_401050:\nL_401070:")) << Nested;
          EXPECT_LT(Text.find("release_other("), Text.find("L_401050:"))
              << Nested;
        } else {
          EXPECT_LT(Text.find("L_401050:"), Text.rfind("goto L_401070;"))
              << Nested;
          EXPECT_LT(Text.rfind("goto L_401070;"), Text.find("release_other("))
              << Nested;
        }
      }
    }
    const auto C = Source(false, Marker);
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("L_401050:"), 1u) << C;
    EXPECT_EQ(Text.count("L_401070:"), 1u) << C;
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 4u) << C;
    EXPECT_TRUE(Text.contains("L_401050:\nL_401070:")) << C;
    EXPECT_LT(C.find("release_other("), C.find("L_401050:")) << C;
    // An unrelated later choice cannot disable an otherwise
    // landing. A conditional return is not a plain action.
    const auto Later = Source(false, Marker, false, Check::AfterLabel);
    EXPECT_NE(Later.find("L_401050:\nL_401070:"), std::string::npos) << Later;
    EXPECT_LT(Later.find("release_other("), Later.find("L_401050:")) << Later;
    EXPECT_LT(Later.find("L_401070:"), Later.find("finish(")) << Later;
    // Hidden copies at the pad do not need a separate jump. Keep
    // a visible call at that address, and a live incoming fallthrough.
    const auto Clean = Source(false, Marker, false, Check::Copies);
    EXPECT_NE(Clean.find("L_401050:\nL_401070:"), std::string::npos) << Clean;
    EXPECT_LT(Clean.find("release_other("), Clean.find("L_401050:")) << Clean;
    const auto Falls = Source(true, Marker, false, Check::Copies);
    EXPECT_LT(Falls.find("L_401050:"), Falls.rfind("goto L_401070;")) << Falls;
    EXPECT_LT(Falls.rfind("goto L_401070;"), Falls.find("release_other("))
        << Falls;
    const auto Gap = Source(false, Marker, false, Check::Gap);
    EXPECT_LT(Gap.find("L_401050:"), Gap.rfind("goto L_401070;")) << Gap;
    EXPECT_LT(Gap.rfind("goto L_401070;"), Gap.find("release_other(")) << Gap;
    const auto Work = Source(false, Marker, false, Check::Visible);
    EXPECT_EQ(llvm::StringRef(Work).count("update("), 1u) << Work;
    EXPECT_LT(Work.find("L_401050:"), Work.find("update(")) << Work;
    EXPECT_LT(Work.find("update("), Work.rfind("goto L_401070;")) << Work;
    EXPECT_LT(Work.rfind("goto L_401070;"), Work.find("release_other("))
        << Work;
    const auto Earlier = Source(false, Marker, false, Check::BeforeLabel);
    EXPECT_LT(Earlier.find("L_401050:"), Earlier.rfind("goto L_401070;"))
        << Earlier;
    EXPECT_LT(Earlier.rfind("goto L_401070;"), Earlier.find("finish("))
        << Earlier;
    EXPECT_LT(Earlier.find("finish("), Earlier.find("L_401070:")) << Earlier;
    const auto Skip = Source(false, Marker, false, Check::Action);
    EXPECT_NE(Skip.find("L_401050:\nL_401070:"), std::string::npos) << Skip;
    EXPECT_LT(Skip.find("ready("), Skip.find("adjust(")) << Skip;
    EXPECT_LT(Skip.find("adjust("), Skip.find("L_401050:")) << Skip;
    const auto Choice = Source(false, Marker, false, Check::Choice);
    EXPECT_NE(Choice.find("L_401050:\nL_401070:"), std::string::npos) << Choice;
    EXPECT_LT(Choice.find("ready("), Choice.find("adjust(")) << Choice;
    EXPECT_LT(Choice.find("adjust("), Choice.find("alternate(")) << Choice;
    EXPECT_LT(Choice.find("alternate("), Choice.find("L_401050:")) << Choice;
    const auto Enter = Source(false, Marker, false, Check::AlternativeEntry);
    EXPECT_LT(Enter.find("L_401050:"), Enter.rfind("goto L_401070;")) << Enter;
    EXPECT_LT(Enter.rfind("goto L_401070;"), Enter.find("ready(")) << Enter;
    EXPECT_LT(Enter.find("adjust("), Enter.find("L_401070:")) << Enter;
    EXPECT_LT(Enter.find("L_401070:"), Enter.find("alternate(")) << Enter;
    const auto Inside = Source(false, Marker, false, Check::NestedEntry);
    EXPECT_LT(Inside.find("L_401050:"), Inside.rfind("goto L_401070;"))
        << Inside;
    EXPECT_LT(Inside.rfind("goto L_401070;"), Inside.find("ready(")) << Inside;
    EXPECT_LT(Inside.find("ready("), Inside.find("L_401070:")) << Inside;
    EXPECT_LT(Inside.find("L_401070:"), Inside.find("adjust(")) << Inside;
    // The first pad jumps to its neighbour. That jump may have
    // disappeared already, so the second must still skip release_other.
    const auto Neighbour = Source(false, Marker, true);
    const llvm::StringRef Path(Neighbour);
    EXPECT_LT(Path.find("L_401040:"), Path.find("L_401050:")) << Neighbour;
    EXPECT_LT(Path.find("L_401050:"), Path.rfind("goto L_401070;"))
        << Neighbour;
    EXPECT_LT(Path.rfind("goto L_401070;"), Path.find("release_other("))
        << Neighbour;
    EXPECT_LT(Path.find("release_other("), Path.find("L_401070:")) << Neighbour;
    EXPECT_EQ(Path.count("release_other("), 1u) << Neighbour;
    const auto Keep = Source(true, Marker);
    EXPECT_LT(Keep.find("L_401050:"), Keep.find("release_other(")) << Keep;
    EXPECT_LT(Keep.find("L_401050:"), Keep.rfind("goto L_401070;")) << Keep;
    EXPECT_LT(Keep.rfind("goto L_401070;"), Keep.find("release_other("))
        << Keep;
  }
}

TEST(ItaniumHandlerBodies, AScopedTryCanLandInsideItsOwnLoop) {
  enum class Path { Returns, Continues, AnotherPad };
  for (Path P : {Path::Returns, Path::Continues, Path::AnotherPad}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto F = function({}, {assign(6, exception()), resume(use(6))}, {0});
    const va_t Last = P == Path::AnotherPad ? kPad + 16 : kPad;
    F.ExceptionMetadata->Itanium =
        cleanupSites({{kCall, kPad}, {kOther, kPad}, {kLater, Last}});
    auto &Try = F.Body.front();
    Try.EHRange.End = kLater + 5;
    Try.Body.front().Val = callAt("risky", kRisky, kCall);
    Try.Body.push_back(assign(2, callAt("second", kRisky2, kOther), kOther));
    Try.Body.push_back(assign(3, callAt("third", kDtor, kLater), kLater));
    F.Body[1] = ret(use(3));
    if (P == Path::Continues) {
      HighStmt Again;
      Again.Kind = StmtKind::Continue;
      F.Body[1] = std::move(Again);
    }
    if (P == Path::AnotherPad) {
      F.Body.push_back(anchor(Last));
      F.Body.push_back(ret(constant(7)));
    }
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Body.swap(F.Body);
    F.Body.push_back(std::move(Loop));
    const auto Source = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef C(Source);
    ASSERT_EQ(C.count("neverd_eh_invoke("), 3u) << Source;
    const auto Pad = C.find("L_401040:");
    ASSERT_NE(Pad, llvm::StringRef::npos) << Source;
    EXPECT_LT(Pad, C.find("_Unwind_Resume(")) << Source;
    if (P == Path::Returns) {
      EXPECT_EQ(C.count("goto "), 0u) << Source;
      EXPECT_EQ(C.count("break;"), 3u) << Source;
      EXPECT_LT(C.rfind("break;"), C.find("return ")) << Source;
      EXPECT_LT(C.find("return "), C.find("} while (0);")) << Source;
      EXPECT_LT(C.find("} while (0);"), Pad) << Source;
    } else if (P == Path::Continues) {
      EXPECT_LT(C.find("goto L_401040;"), C.find("continue;")) << Source;
      EXPECT_LT(C.find("continue;"), Pad) << Source;
    } else {
      EXPECT_LT(C.find("goto L_401050;"), Pad) << Source;
      EXPECT_LT(Pad, C.find("L_401050:")) << Source;
    }
  }
}

TEST(ItaniumHandlerBodies, NestedLoopEntryIsNotAnAdjacentLanding) {
  constexpr va_t Inner = kPad + 0x10;
  for (bool Jump : {false, true}) {
    // Entering the loop at Inner skips the condition for the first iteration.
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.LoopHeaderAddr = Inner;
    Loop.Cond = call("again", kDtor, {});
    Loop.Body.push_back(anchor(Inner));
    Loop.Body.push_back(statement(call("release_inside", kRelease, {}, true)));
    auto First = statement(callAt("first", kRisky, kCall, true), kCall);
    auto Next = assign(1, callAt("next", kRisky2, kOther), kOther);
    auto F = cleanupFunction(cleanupSites({{kCall, kPad}, {kOther, Inner}}),
                             {First, Next, ret(use(1))},
                             {Loop, resume(exception())});
    auto &Head = F.Body[F.Body.size() - 3];
    if (Jump) {
      Head.Kind = StmtKind::Goto;
      Head.GotoTarget = Inner;
    }
    const auto C = body(emit(located(F), /*Structured=*/false));
    const auto Pad = C.find("L_401040:");
    EXPECT_LT(C.find("goto L_401050;"), Pad) << C;
    EXPECT_LT(Pad, C.find("again(")) << C;
    EXPECT_LT(C.find("again("), C.find("L_401050:")) << C;
    EXPECT_LT(C.find("L_401050:"), C.find("release_inside(")) << C;
    EXPECT_NE(C.find("release_inside("), std::string::npos) << C;
    if (Jump)
      EXPECT_LT(C.find("goto L_401050;", Pad), C.find("again(")) << C;
  }
}

TEST(ItaniumHandlerBodies, BreakingToTheNextLoopCannotSkipItsTest) {
  constexpr va_t Inner = kPad + 0x10;
  HighStmt Outer;
  Outer.Kind = StmtKind::While;
  Outer.Body = {statement(callAt("first", kRisky, kCall, true), kCall),
                ret(constant(0))};
  HighStmt Next;
  Next.Kind = StmtKind::While;
  Next.LoopHeaderAddr = Inner;
  Next.Cond = call("again", kDtor, {});
  Next.Body = {anchor(Inner),
               statement(call("release_inside", kRelease, {}, true))};
  auto F = cleanupFunction(cleanupSites({{kCall, Inner}}), {Outer, Next},
                           {resume(exception())});
  const auto C = body(emit(located(F), /*Structured=*/false));
  EXPECT_LT(C.find("goto L_401050;"), C.find("again(")) << C;
  EXPECT_LT(C.find("again("), C.find("L_401050:")) << C;
  EXPECT_LT(C.find("L_401050:"), C.find("release_inside(")) << C;
  EXPECT_NE(C.find("release_inside("), std::string::npos) << C;
}

TEST(ItaniumHandlerBodies, AProtectedArmCanLeaveACommonTerminalCleanup) {
  auto Source = [&](bool Enter, bool Stop) {
    auto Open = assign(1, callAt("open_part", kRisky, kCall), kCall);
    auto Read = callAt("read_part", kRisky2, kOther);
    Read->Operands.push_back(Enter ? constant(1) : use(1));
    auto Part = assign(2, Read, kOther);
    auto Arm = branch(equals(use(1), 7), {Part, ret(use(2))});
    auto Final = callAt("send_part", kRelease, kLater, true);
    Final->DoesNotReturn = Stop;
    std::vector<HighStmt> Work;
    if (Enter) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kOther;
      Work = {assign(3, call("select_part", kRelease + 0x10, {}), kEntry),
              branch(use(3), {Jump})};
    }
    Work.insert(Work.end(), {Open, Arm, statement(Final, kLater)});
    if (!Stop)
      Work.push_back(ret(constant(29)));
    auto F = cleanupFunction(
        cleanupSites({{kCall, kPad}, {kOther, kPad}, {kLater, kPad}}),
        std::move(Work));
    return body(emit(located(F), /*Structured=*/false));
  };

  for (bool Stop : {false, true}) {
    const auto C = Source(false, Stop);
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 3u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("} while (0);"), 1u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("break;"), Stop ? 2u : 3u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("(void)neverd_eh_invoke("),
              Stop ? 1u : 0u)
        << C;
    EXPECT_LT(C.find("break;"), C.find("return ")) << C;
    EXPECT_LT(C.find("return "), C.rfind("neverd_eh_invoke(")) << C;
    EXPECT_LT(C.rfind("neverd_eh_invoke("), C.find("} while (0);")) << C;
    EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
    EXPECT_LT(C.find("L_401040:"), C.find("held_dtor(")) << C;
    EXPECT_NE(C.find("held_dtor("), std::string::npos) << C;

    // An ordinary entry into the arm cannot acquire another break owner.
    const auto Jumped = Source(true, Stop);
    EXPECT_NE(Jumped.find("goto L_401010;"), std::string::npos) << Jumped;
    EXPECT_LT(Jumped.find("goto L_401040;"), Jumped.find("L_401010:"))
        << Jumped;
    EXPECT_NE(Jumped.find("L_401010:"), std::string::npos) << Jumped;
  }
}

TEST(ItaniumHandlerBodies, AnInnerLoopStillOwnsItsBreak) {
  auto Source = [&](bool Loop) {
    auto First = assign(1, callAt("first", kRisky, kCall), kCall);
    auto Part = statement(callAt("part", kRisky2, kOther, true), kOther);
    auto Other = statement(callAt("other", kRelease, kLater, true), kLater);
    auto Arm = branch(equals(use(1), 9), {Part});
    Arm.Kind = StmtKind::IfElse;
    Arm.ElseBody = {Other};
    if (Loop) {
      HighStmt Inner, Stop;
      Inner.Kind = StmtKind::While;
      Stop.Kind = StmtKind::Break;
      Inner.Body = {Other, Stop};
      Arm.ElseBody = {Inner};
    }
    auto Sites = cleanupSites({{kCall, kPad}, {kOther, kPad}, {kLater, kPad}});
    return body(emit(
        located(cleanupFunction(std::move(Sites), {First, Arm, ret(use(1))})),
        /*Structured=*/false));
  };
  const auto C = Source(false);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("break;"), 3u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 3u) << C;
  EXPECT_LT(C.rfind("break;"), C.find("return ")) << C;
  EXPECT_LT(C.find("return "), C.find("} while (0);")) << C;
  EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;

  const auto Nested = Source(true);
  EXPECT_LT(Nested.rfind("neverd_eh_invoke("), Nested.rfind("goto L_401040;"))
      << Nested;
  EXPECT_NE(Nested.rfind("goto L_401040;"), std::string::npos) << Nested;
}

TEST(ItaniumHandlerBodies, CleanupRetriesOnlyAtItsOwnEntry) {
  constexpr va_t Again = kPad + 8;
  constexpr va_t Outer = kPad + 0x20;
  auto Source = [&](bool MoreEntries, bool ChangesPad) {
    auto Start = assign(1, callAt("start_part", kRisky, kCall), kCall);
    auto Capture = assign(2, exception(), kPad + 4);
    auto Final = callAt("finish_part", kRisky2, Again);
    Final->Operands.push_back(use(2));
    auto Finish = assign(3, Final, Again);
    std::vector<HighStmt> Body{Start, ret(use(1))};
    if (MoreEntries) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = Again;
      Body.insert(Body.begin(), {assign(2, call("incoming", kDtor, {}), kEntry),
                                 branch(use(2), {Jump})});
    }
    auto Sites =
        cleanupSites({{kCall, kPad}, {Again, ChangesPad ? Outer : kPad}});
    auto F = cleanupFunction(std::move(Sites), std::move(Body),
                             {Capture, Finish, ret(use(3))});
    if (ChangesPad) {
      F.Body.push_back(anchor(Outer));
      F.Body.push_back(resume(exception()));
    }
    return body(emit(located(F), /*Structured=*/false));
  };
  auto C = Source(false, false);
  const auto Loop = C.find("while (1) {");
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
  EXPECT_LT(C.find("L_401040:"), Loop) << C;
  EXPECT_LT(Loop, C.rfind("neverd_eh_invoke(")) << C;
  EXPECT_LT(C.rfind("neverd_eh_invoke("), C.rfind("eh_exception = ")) << C;
  EXPECT_LT(C.rfind("eh_exception = "), C.find("break;")) << C;
  EXPECT_LT(C.find("break;"), C.rfind("return ")) << C;
  EXPECT_NE(C.rfind("return "), std::string::npos) << C;
  const auto Entered = Source(true, false);
  EXPECT_NE(Entered.find("goto L_401048;"), std::string::npos) << Entered;
  EXPECT_LT(Entered.find("L_401048:"), Entered.rfind("goto L_401040;"))
      << Entered;
  EXPECT_NE(Entered.rfind("goto L_401040;"), std::string::npos) << Entered;
  EXPECT_EQ(Entered.find("while (1)"), std::string::npos) << Entered;

  const auto Other = Source(false, true);
  EXPECT_EQ(Other.find("while (1)"), std::string::npos) << Other;
  EXPECT_LT(Other.find("L_401040:"), Other.find("L_401060:")) << Other;
  EXPECT_LT(Other.find("L_401060:"), Other.find("_Unwind_Resume(")) << Other;
  EXPECT_NE(Other.find("_Unwind_Resume("), std::string::npos) << Other;
}

TEST(ItaniumHandlerBodies, ALastBridgeNeedsNoSecondBreakScope) {
  constexpr va_t Outer = kPad + 0x10;
  for (bool Rethrow : {false, true}) {
    auto First = statement(callAt("prepare", kRisky, kCall, true), kCall);
    auto Last =
        Rethrow
            ? statement(callAt("__cxa_rethrow", kRisky2, kLater, true), kLater)
            : ret(callAt("result", kRisky2, kLater));
    auto Sites = cleanupSites({{kCall, kPad}, {kLater, Outer}});
    auto Func = cleanupFunction(std::move(Sites), {First, Last});
    Func.Body.push_back(anchor(Outer));
    Func.Body.push_back(resume(exception()));
    const auto C = body(emit(located(Func), /*Structured=*/false));
    const auto Exit = C.find("} while (0);");
    const auto Invoke = C.rfind("neverd_eh_invoke(");
    EXPECT_EQ(C.find("goto "), std::string::npos) << C;
    EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("break;"), 1u) << C;
    EXPECT_EQ(llvm::StringRef(C).count("} while (0);"), 1u) << C;
    EXPECT_LT(C.find("break;"), C.find("L_401040:")) << C;
    EXPECT_LT(C.find("L_401040:"), C.find("held_dtor(")) << C;
    EXPECT_LT(C.find("held_dtor("), C.find("_Unwind_Resume(")) << C;
    EXPECT_LT(C.find("_Unwind_Resume("), Exit) << C;
    EXPECT_LT(Exit, Invoke) << C;
    EXPECT_LT(Invoke, C.find("L_401050:")) << C;
    EXPECT_LT(C.find("L_401050:"), C.rfind("_Unwind_Resume(")) << C;
    if (Rethrow) {
      EXPECT_EQ(llvm::StringRef(C).count("(void)neverd_eh_invoke("), 1u) << C;
    } else {
      EXPECT_LT(Invoke, C.find("return neverd_eh_call.result;")) << C;
      EXPECT_LT(C.find("return neverd_eh_call.result;"), C.find("L_401050:"))
          << C;
    }
  }
}

TEST(ItaniumHandlerBodies, OnlyAnUnwindCanReturnFromAStoppingBridge) {
  auto Source = [](bool Stops) {
    auto Call = callAt("act", kRisky, kCall, true);
    Call->DoesNotReturn = Stops;
    auto Choose = assign(7, call("choose", kDtor, {}), kEntry);
    HighStmt Jump;
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = kLater;
    auto Done = ret(constant(9));
    Done.Addr = kLater;
    auto Func = cleanupFunction(
        cleanupSites({{kCall, kPad}}),
        {Choose, branch(use(7), {Jump}), statement(Call, kCall), Done});
    return body(emit(located(Func), /*Structured=*/false));
  };
  for (bool Stops : {false, true}) {
    const auto C = Source(Stops);
    // The other entry still returns 9. Returning void doesn't rule out
    // normal completion. A known non-returning callee does.
    const auto Invoke =
        C.find(Stops ? "(void)neverd_eh_invoke(" : "if (neverd_eh_invoke(");
    EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 1u) << C;
    EXPECT_LT(C.find("goto L_401020;"), Invoke) << C;
    EXPECT_LT(Invoke, C.find("eh_exception = ")) << C;
    EXPECT_LT(C.find("eh_exception = "), C.find("goto L_401040;")) << C;
    EXPECT_LT(C.find("goto L_401040;"), C.find("L_401020:")) << C;
    EXPECT_LT(C.find("L_401020:"), C.find("return 9;")) << C;
    EXPECT_LT(C.find("return 9;"), C.find("L_401040:")) << C;
    EXPECT_LT(C.find("L_401040:"), C.find("_Unwind_Resume(")) << C;
    EXPECT_NE(C.find("_Unwind_Resume("), std::string::npos) << C;
  }
}

TEST(ItaniumHandlerBodies, APrivateLatchCanFeedTheCommonReturnOnce) {
  enum class Path { Normal, Copy, Condition, Fallthrough, Shared, Early };
  for (Path P : {Path::Normal, Path::Copy, Path::Condition, Path::Fallthrough,
                 Path::Shared, Path::Early}) {
    SCOPED_TRACE(static_cast<int>(P));
    auto F = function({clause(1, "")}, {}, {1});
    auto &Catch = F.ExceptionMetadata->Itanium->TypeTable.emplace_back();
    Catch.Index = 1;
    Catch.IsCatchAll = true;
    F.Body.resize(1);
    auto &Try = F.Body.front();
    auto &Site = F.ExceptionMetadata->Itanium->CallSites.front();
    Site.GuardedRange.End = kOther + 5;
    Try.EHRange.End = Site.GuardedRange.End;
    Try.Body.front().Val = callAt("risky", kRisky, kCall);
    Try.Body.push_back(branch(
        use(1), {statement(callAt("next", kRisky2, kOther, true), kOther)}));
    if (P == Path::Copy) {
      auto Success = assign(2, constant(17));
      Success.IsPhiCopy = true;
      F.Body.push_back(Success);
    }
    if (P == Path::Shared) {
      HighStmt Jump;
      Jump.Kind = StmtKind::Goto;
      Jump.GotoTarget = kPad;
      F.Body.insert(F.Body.begin(),
                    branch(call("early", kDtor + 16, {}), {Jump}));
    }
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    if (P == Path::Condition)
      Loop.Cond = call("repeat", kDtor + 32, {});
    auto Check =
        branch(call("allowed", kDtor, {}), {ret(use(P == Path::Copy ? 2 : 1))});
    auto Denied = call("denied", kDtor + 48, {}, true);
    Denied->DoesNotReturn = P != Path::Fallthrough;
    auto Fail = assign(P == Path::Copy ? 2 : 1, constant(19));
    Fail.IsPhiCopy = true;
    HighStmt Again;
    Again.Kind = StmtKind::Continue;
    Loop.Body = {Check,        statement(Denied),
                 anchor(kPad), statement(beginCatch(exception())),
                 endCatch(),   Fail,
                 Again};
    if (P == Path::Early)
      Loop.Body.insert(Loop.Body.end() - 2,
                       branch(call("retry", kDtor + 64, {}), {Again}));
    F.Body.push_back(Loop);
    const auto C = body(emit(located(F), false));
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 2u) << C;
    EXPECT_EQ(Text.count("allowed("), 1u) << C;
    EXPECT_EQ(Text.count("denied("), 1u) << C;
    EXPECT_EQ(Text.count("__cxa_begin_catch("), 1u) << C;
    EXPECT_EQ(Text.count("__cxa_end_catch("), 1u) << C;
    if (P != Path::Normal && P != Path::Copy) {
      EXPECT_NE(Text.count("goto L_401040;"), 0u) << C;
      EXPECT_NE(Text.count("while ("), 0u) << C;
      continue;
    }
    EXPECT_EQ(Text.count("goto "), 0u) << C;
    EXPECT_EQ(Text.count("while (1)"), 0u) << C;
    EXPECT_EQ(Text.count("continue;"), 0u) << C;
    EXPECT_EQ(Text.count("if (eh_landed) break;"), 2u) << C;
    EXPECT_LT(C.find("} while (0);"), C.find("if (eh_landed) {")) << C;
    EXPECT_LT(C.find("if (eh_landed) {"), C.find("__cxa_begin_catch(")) << C;
    EXPECT_LT(C.find("__cxa_end_catch("), C.find("allowed(")) << C;
    EXPECT_LT(C.find("allowed("), C.find("denied(")) << C;
    if (P == Path::Copy) {
      EXPECT_LT(C.rfind("if (eh_landed) break;"), C.find(" = 0x11;")) << C;
      EXPECT_LT(C.find(" = 0x11;"), C.find("} while (0);")) << C;
      EXPECT_LT(C.find("__cxa_end_catch("), C.find(" = 0x13;")) << C;
      EXPECT_LT(C.find(" = 0x13;"), C.find("allowed(")) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, ConditionalBridgesInsideATryLeaveForTheSamePad) {
  enum PadLayout { Same, Adjacent, Reversed, Separate };
  for (auto Layout : {Same, Adjacent, Reversed, Separate}) {
    SCOPED_TRACE(Layout);
    auto Func = function({}, {assign(6, exception()), resume(use(6))}, {0});
    constexpr va_t Next = kPad + 16;
    Func.ExceptionMetadata->Itanium = cleanupSites(
        {{kCall, Layout == Reversed ? Next : kPad},
         {kOther, Layout == Adjacent || Layout == Separate ? Next : kPad},
         {kLater, kPad}});
    if (Layout == Adjacent || Layout == Reversed)
      Func.Body.insert(Func.Body.begin() + 3, anchor(Next));
    auto &Try = Func.Body.front();
    Try.EHRange.End = kLater + 5;
    Try.Body.front().Val = callAt("risky", kRisky, kCall);
    Try.Body.push_back(branch(
        use(1), {statement(callAt("probe", kDtor, kOther, true), kOther)}));
    Try.Body.push_back(assign(2, callAt("second", kRisky2, kLater), kLater));
    Func.Body[1] = ret(use(2));
    if (Layout == Separate) {
      Func.Body.push_back(anchor(Next));
      Func.Body.push_back(ret(constant(7)));
    }
    const auto C = body(emit(located(Func), /*Structured=*/false));
    const llvm::StringRef Text(C);
    EXPECT_EQ(Text.count("neverd_eh_invoke("), 3u) << C;
    EXPECT_EQ(Text.count("eh_exception = "), 3u) << C;
    if (Layout == Separate) {
      EXPECT_EQ(Text.count("goto L_401040;"), 2u) << C;
      EXPECT_EQ(Text.count("goto L_401050;"), 1u) << C;
      EXPECT_EQ(Text.count("break;"), 0u) << C;
      continue;
    }
    EXPECT_EQ(Text.count("goto "), 0u) << C;
    EXPECT_EQ(Text.count("break;"), 3u) << C;
    EXPECT_EQ(Text.count("do {"), 1u) << C;
    const auto Guard = C.find("if (", C.find("break;"));
    const auto Middle = C.find("neverd_eh_invoke(", Guard);
    const auto Leave = C.find("break;", Middle);
    EXPECT_LT(Guard, Middle) << C;
    EXPECT_LT(Middle, Leave) << C;
    EXPECT_LT(Leave, C.find("neverd_eh_invoke(", Leave)) << C;
    EXPECT_LT(C.rfind("break;"), C.find("return ")) << C;
    EXPECT_LT(C.find("return "), C.find("} while (0);")) << C;
    EXPECT_LT(C.find("} while (0);"), C.find("L_401040:")) << C;
    EXPECT_NE(C.find("L_401040:"), std::string::npos) << C;
    if (Layout != Same) {
      EXPECT_LT(C.find("L_401040:"), C.find("L_401050:")) << C;
      EXPECT_LT(C.find("L_401050:"), C.find("_Unwind_Resume(")) << C;
    }
  }
}

TEST(ItaniumHandlerBodies, ProtectedCallsCanLeaveOneCleanupScope) {
  auto Func = function({}, {assign(6, exception()), resume(use(6))}, {0});
  Func.ExceptionMetadata->Itanium =
      cleanupSites({{kCall, kPad}, {kLater, kPad}});
  auto &Try = Func.Body.front();
  Try.EHRange.End = kLater + 5;
  Try.Body.front().Val = callAt("risky", kRisky, kCall);
  Try.Body.push_back(
      statement(call("consume", kRelease, {use(1)}, true), kOther));
  Try.Body.push_back(assign(2, callAt("second", kRisky2, kLater), kLater));
  Func.Body[1] = ret(use(2));
  const auto C = body(emit(located(Func), /*Structured=*/false));
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("break;"), 2u) << C;
  EXPECT_EQ(llvm::StringRef(C).count("eh_exception = "), 2u) << C;
  const auto FirstExit = C.find("break;");
  const auto SecondExit = C.find("break;", FirstExit + 1);
  const auto Return = C.find("return ");
  const auto Close = C.find("} while (0);");
  EXPECT_LT(C.find("do {"), FirstExit) << C;
  EXPECT_LT(FirstExit, C.find("consume(")) << C;
  EXPECT_LT(C.find("consume("), SecondExit) << C;
  EXPECT_LT(SecondExit, Return) << C;
  EXPECT_LT(Return, Close) << C;
  EXPECT_LT(Close, C.find("L_401040:")) << C;
  EXPECT_NE(C.find("L_401040:"), std::string::npos) << C;

  // Do not enclose other control flow in a new break scope.
  Try.Body.insert(Try.Body.begin() + 1,
                  branch(use(1), {assign(3, constant(7))}));
  const auto Separate = body(emit(located(Func), /*Structured=*/false));
  EXPECT_EQ(Separate.find("} while (0);"), std::string::npos) << Separate;
  EXPECT_EQ(llvm::StringRef(Separate).count("goto L_401040;"), 2u) << Separate;
}

TEST(ItaniumHandlerBodies, ADirectReturnDoesNotNeedAnUnusedCapture) {
  auto Func = cleanupFunction(cleanupSites({{kCall, kPad}}),
                              {ret(callAt("risky", kRisky, kCall))},
                              {ret(constant(7))});
  const auto C = body(emit(located(Func), /*Structured=*/false));
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  const auto Test = C.find("if (!neverd_eh_invoke(");
  const auto Normal = C.find("return neverd_eh_call.result;");
  const auto Pad = C.find("L_401040:");
  EXPECT_LT(Test, Normal) << C;
  EXPECT_LT(Normal, Pad) << C;
  EXPECT_LT(Pad, C.find("return 7;")) << C;
  EXPECT_NE(C.find("return 7;"), std::string::npos) << C;
}

TEST(ItaniumHandlerBodies, OnlyTheFailingArmReachesTheSecondPad) {
  auto Choose = assign(7, callAt("choose", kDtor, kEntry), kEntry);
  auto Risk = assign(1, callAt("risky", kRisky, kCall), kCall);
  auto Func = cleanupFunction(
      cleanupSites({{kCall, kPad}}),
      {Choose, branch(use(7), {Risk, ret(use(1))}), ret(constant(9))},
      {ret(constant(7))});
  const auto C = body(emit(located(Func), /*Structured=*/false));
  const auto Other = C.find("return 9;");
  const auto Invoke = C.find("if (!neverd_eh_invoke(");
  const auto Copy = C.find("neverd_eh_call.result;");
  const auto Normal = C.find("return ", Copy);
  const auto Pad = C.find("L_401040:");
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_EQ(C.find("} else {"), std::string::npos) << C;
  EXPECT_LT(C.find("if (!"), Other) << C;
  EXPECT_LT(Other, Invoke) << C;
  EXPECT_LT(Invoke, Copy) << C;
  EXPECT_LT(Copy, Normal) << C;
  EXPECT_LT(Normal, Pad) << C;
  EXPECT_LT(Pad, C.find("return 7;")) << C;
  EXPECT_NE(C.find("return 7;"), std::string::npos) << C;
  EXPECT_EQ(llvm::StringRef(C).count("return "), 3u) << C;

  // The normal outcome can also run the code after the arm. It cannot
  // be separated into a distinct alternative in that case.
  Func.Body[1].Body.pop_back();
  const auto Joined = body(emit(located(Func), /*Structured=*/false));
  EXPECT_NE(Joined.find("goto L_401040;"), std::string::npos) << Joined;
}

TEST(ItaniumHandlerBodies, ALandingMayBeTheExitOfTheCurrentLoop) {
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  auto Call = statement(callAt("risky", kRisky, kCall, true), kCall);
  HighStmt Retry;
  Retry.Kind = StmtKind::Continue;
  HighStmt Done;
  Done.Kind = StmtKind::Break;
  Loop.Body = {branch(use(7), {Call, Retry}), Done};
  auto Choose = assign(7, callAt("choose", kDtor, kEntry), kEntry);
  auto Source = [&](const HighStmt &Outer) {
    auto Func = cleanupFunction(cleanupSites({{kCall, kPad}}), {Choose, Outer});
    return body(emit(located(Func), /*Structured=*/false));
  };
  const auto C = Source(Loop);
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_LT(C.find("eh_exception = "), C.find("break;")) << C;
  EXPECT_LT(C.find("break;"), C.find("continue;")) << C;
  EXPECT_LT(C.find("continue;"), C.find("L_401040:")) << C;
  EXPECT_NE(C.find("L_401040:"), std::string::npos) << C;

  // An enclosing loop's exit is not the inner loop's break.
  HighStmt Outer;
  Outer.Kind = StmtKind::While;
  Outer.Body = {Loop, statement(call("consume", kRelease, {}, true)), Done};
  const auto Nested = Source(Outer);
  EXPECT_NE(Nested.find("goto L_401040;"), std::string::npos) << Nested;
}

TEST(ItaniumHandlerBodies, AnInvokeOfANoreturnCallCanOnlyUnwind) {
  auto Source = [&](bool NeverReturns) {
    auto End = callAt("transfer", kRisky, kCall, true);
    End->DoesNotReturn = NeverReturns;
    return body(emit(located(cleanupFunction(cleanupSites({{kCall, kPad}}),
                                             {statement(End, kCall)})),
                     /*Structured=*/false));
  };
  // Returning from the bridge means this pad took the exception. Do
  // not introduce a second path reaching it with no exception object.
  const auto Throws = Source(true);
  EXPECT_EQ(Throws.find("if (neverd_eh_invoke("), std::string::npos) << Throws;
  const auto Invoke = Throws.find("(void)neverd_eh_invoke(");
  const auto Object = Throws.find("eh_exception = ");
  EXPECT_LT(Invoke, Object) << Throws;
  EXPECT_LT(Object, Throws.find("L_401040:")) << Throws;
  EXPECT_NE(Throws.find("L_401040:"), std::string::npos) << Throws;
  EXPECT_EQ(Throws.find("goto "), std::string::npos) << Throws;

  // A void result alone does not imply that the callee cannot return.
  const auto Void = Source(false);
  EXPECT_NE(Void.find("if (neverd_eh_invoke("), std::string::npos) << Void;
}

TEST(ItaniumHandlerBodies, ANoreturnBridgeCanFallIntoAJumpOnlyPad) {
  constexpr va_t Other = kPad + 0x10, Shared = kPad + 0x20;
  for (bool Marker : {false, true}) {
    SCOPED_TRACE(Marker);
    auto Sites =
        cleanupSites({{kCall, Shared}, {kOther, Other}, {kLater, kPad}});
    auto Last = callAt("transfer", kRelease, kLater, true);
    Last->DoesNotReturn = true;
    auto Jump = anchor(kPad);
    Jump.Kind = StmtKind::Goto;
    Jump.GotoTarget = Shared;
    auto F = cleanupFunction(
        std::move(Sites),
        {statement(callAt("first", kRisky, kCall, true), kCall),
         statement(callAt("second", kRisky2, kOther, true), kOther),
         statement(Last, kLater)},
        {Jump, anchor(Other), statement(call("release_other", kDtor, {}, true)),
         anchor(Shared), resume(exception())});
    if (Marker)
      F.Body[3].Kind = StmtKind::Nop;
    else
      F.Body.erase(F.Body.begin() + 3);
    const auto Source = body(emit(located(F), /*Structured=*/false));
    const llvm::StringRef Text(Source);
    const auto Bridge = Text.find("(void)neverd_eh_invoke(");
    const auto Pad = Text.find("L_401040:");
    const auto Transfer = Text.find("goto L_401060;", Pad);
    const auto OtherWork = Text.find("release_other(");
    EXPECT_LT(Bridge, Pad) << Source;
    EXPECT_LT(Pad, Transfer) << Source;
    EXPECT_LT(Transfer, Text.find("L_401050:")) << Source;
    EXPECT_LT(Text.find("L_401050:"), OtherWork) << Source;
    EXPECT_LT(OtherWork, Text.find("L_401060:")) << Source;
    EXPECT_EQ(Text.count("L_401060:"), 1u) << Source;
    EXPECT_EQ(Text.count("release_other("), 1u) << Source;
  }
}

TEST(ItaniumHandlerBodies, ACheckBeforeReturnRunsOnSuccessOnly) {
  auto Risk = assign(1, callAt("risky", kRisky, kCall), kCall);
  auto Stop = callAt("stop", kDtor, kOther, true);
  Stop->DoesNotReturn = true;
  auto Check = branch(use(1), {statement(Stop, kOther)});
  auto Source = [&](const HighStmt &Check) {
    return body(emit(located(cleanupFunction(cleanupSites({{kCall, kPad}}),
                                             {Risk, Check, ret(use(1))},
                                             {ret(constant(7))})),
                     /*Structured=*/false));
  };
  const auto C = Source(Check);
  const auto Test = C.find("if (!neverd_eh_invoke(");
  const auto Copy = C.find("neverd_eh_call.result;");
  const auto Fail = C.find("stop(");
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_LT(Test, Copy) << C;
  EXPECT_LT(Copy, Fail) << C;
  EXPECT_LT(Fail, C.find("return ", Copy)) << C;
  EXPECT_LT(C.find("return ", Copy), C.find("L_401040:")) << C;
  EXPECT_NE(C.find("L_401040:"), std::string::npos) << C;

  // A second entry to the check makes it unsafe to enclose it.
  Check.Body.front().Addr = kPad;
  const auto OtherEntry = Source(Check);
  EXPECT_NE(OtherEntry.find("goto L_401040;"), std::string::npos) << OtherEntry;
}

TEST(ItaniumHandlerBodies, AGuardedThrowHasNoSuccessPath) {
  auto Source = [](bool NeverReturns) {
    auto Choose = assign(7, callAt("choose", kDtor, kEntry), kEntry);
    auto Stop = callAt("stop", kDtor + 64, kOther, true);
    Stop->DoesNotReturn = true;
    auto Bad = HighExpr::makeBinop(NdOp::INT_EQUAL, use(7), constant(2));
    Bad->Type = NdType::makeInt(1, false);
    auto Check = branch(Bad, {statement(Stop, kOther)});
    auto End = callAt("transfer", kRisky, kCall, true);
    End->DoesNotReturn = NeverReturns;
    auto Arm = branch(use(7), {Check, statement(End, kCall)});
    auto Func = cleanupFunction(cleanupSites({{kCall, kPad}}),
                                {Choose, Arm, ret(constant(9))});
    return body(emit(located(Func), /*Structured=*/false));
  };
  const auto C = Source(true);
  const auto Other = C.find("return 9;");
  const auto Stop = C.find("stop(");
  const auto Invoke = C.find("(void)neverd_eh_invoke(");
  const auto Object = C.find("eh_exception = ");
  const auto Pad = C.find("L_401040:");
  EXPECT_EQ(C.find("goto "), std::string::npos) << C;
  EXPECT_LT(C.find("if (!"), Other) << C;
  EXPECT_LT(Other, Stop) << C;
  EXPECT_LT(Stop, Invoke) << C;
  EXPECT_LT(Invoke, Object) << C;
  EXPECT_LT(Object, Pad) << C;
  EXPECT_NE(Pad, std::string::npos) << C;

  // If it returns, both paths still need the ordinary continuation.
  const auto Void = Source(false);
  const llvm::StringRef Text(Void);
  EXPECT_EQ(Text.count("goto "), 0u) << Void;
  EXPECT_EQ(Text.count("held_dtor("), 1u) << Void;
  EXPECT_EQ(Text.count("_Unwind_Resume("), 1u) << Void;
  EXPECT_EQ(Text.count("return 9;"), 1u) << Void;
  EXPECT_LT(Void.find("if (neverd_eh_invoke("), Void.find("held_dtor("))
      << Void;
  EXPECT_LT(Void.find("held_dtor("), Void.find("_Unwind_Resume(")) << Void;
  EXPECT_TRUE(Text.contains(
      "_Unwind_Resume((void *)eh_exception);\n        }\n    }\n    return 9;"))
      << Void;
}

TEST(ItaniumHandlerBodies, AnInvokeFallsThroughOnlyToItsOwnNextPad) {
  auto Raise =
      statement(callAt("__cxa_rethrow", kRisky2, kLater, true), kLater);
  auto Source = [&](std::vector<HighStmt> Body) {
    return body(emit(
        located(cleanupFunction(cleanupSites({{kCall, kPad}, {kLater, kPad}}),
                                std::move(Body))),
        /*Structured=*/false));
  };
  const auto Direct = Source({Raise});
  EXPECT_EQ(llvm::StringRef(Direct).count("neverd_eh_invoke("), 1u) << Direct;
  EXPECT_NE(Direct.find("eh_exception = "), std::string::npos) << Direct;
  EXPECT_EQ(Direct.find("goto L_401040;"), std::string::npos) << Direct;
  EXPECT_NE(Direct.find("held_dtor("), std::string::npos) << Direct;
  EXPECT_NE(Direct.find("_Unwind_Resume"), std::string::npos) << Direct;

  // Failure of the first call skips the rethrow. Success reaches it
  // once, then the rethrow can return to the bridge only on failure.
  const auto Shared =
      Source({statement(callAt("risky", kRisky, kCall, true), kCall), Raise});
  EXPECT_EQ(llvm::StringRef(Shared).count("neverd_eh_invoke("), 2u) << Shared;
  EXPECT_EQ(Shared.find("goto "), std::string::npos) << Shared;
  EXPECT_EQ(llvm::StringRef(Shared).count("break;"), 1u) << Shared;
  EXPECT_EQ(llvm::StringRef(Shared).count("eh_exception = "), 2u) << Shared;
  const auto RaiseCall = Shared.find("(void)neverd_eh_invoke(");
  EXPECT_LT(Shared.find("neverd_eh_invoke("), Shared.find("eh_exception = "))
      << Shared;
  EXPECT_LT(Shared.find("eh_exception = "), Shared.find("break;")) << Shared;
  EXPECT_LT(Shared.find("break;"), RaiseCall) << Shared;
  EXPECT_LT(RaiseCall, Shared.rfind("eh_exception = ")) << Shared;
  EXPECT_LT(Shared.rfind("eh_exception = "), Shared.find("} while (0);"))
      << Shared;
  EXPECT_LT(Shared.find("} while (0);"), Shared.find("L_401040:")) << Shared;
  EXPECT_EQ(llvm::StringRef(Shared).count("L_401040:"), 1u) << Shared;

  // The normal result must not be returned on the exceptional edge.
  const auto Returned = Source({ret(callAt("risky", kRisky, kCall))});
  EXPECT_EQ(Returned.find("goto L_401040;"), std::string::npos) << Returned;
  EXPECT_LT(Returned.find("eh_exception = "), Returned.find("} else {"))
      << Returned;
  EXPECT_LT(Returned.find("} else {"), Returned.find("return neverd_eh_call."))
      << Returned;
  EXPECT_LT(Returned.find("return neverd_eh_call."), Returned.find("L_401040:"))
      << Returned;
  EXPECT_NE(Returned.find("L_401040:"), std::string::npos) << Returned;
  EXPECT_EQ(Returned.find("no recovered result"), std::string::npos)
      << Returned;
  EXPECT_NE(Returned.find("return neverd_eh_call.result;"), std::string::npos)
      << Returned;

  const auto Missing = Source(
      {statement(callAt("risky", kRisky, kCall, true), kCall), ret(use(7))});
  EXPECT_NE(Missing.find("no recovered result"), std::string::npos) << Missing;
}

/// Where \p Source's try at or after \p From opens, its catch-all opens,
/// and that handler ends.
struct Scope {
  size_t Try = std::string::npos;
  size_t Catch = std::string::npos;
  size_t End = std::string::npos;
};
Scope scopeAfter(const std::string &Source, size_t From = 0) {
  Scope S;
  S.Try = Source.find("try {", From);
  if (S.Try != std::string::npos)
    S.Catch = Source.find("} catch (...) {", S.Try);
  if (S.Catch != std::string::npos)
    S.End = Source.find("throw;", S.Catch);
  return S;
}

TEST(ItaniumHandlerBodies, APadPassingItsExceptionToARecordKeepsThePointer) {
  // clang -O2 calls an empty class's destructor with whatever X0 holds, in
  // a pad the exception's pointer: the pad's exception is then declared the
  // class's pointer, which takes the support routine's void pointer as it
  // is, not through an integer C converts to no pointer.
  class Callee : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != kDtor)
        return std::nullopt;
      FunctionSym Function;
      Function.Name = "held_dtor";
      Function.Addr = kDtor;
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {
          {"this", NdType::makePtr(NdType::makeNamedRecord("Held", 1))}};
      return Function;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  std::vector<HighStmt> Pad;
  Pad.push_back(statement(call("held_dtor", kDtor, {exception()}, true)));
  Pad.push_back(resume(exception()));
  HighFunc Func = function({clause(1, "_ZTIi")}, std::move(Pad), {0});
  Func.Body.erase(Func.Body.begin());
  Func.Body.insert(Func.Body.begin(),
                   assign(1, callAt("risky", kRisky, kCall), kCall));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.EmitComments = false;
  Options.StructuredExceptionSyntax = false;
  Options.Format = BinaryFormat::ELF;
  ASSERT_TRUE(HighCEmitter().emit({located(Func)}, OS, Options, &Debug));
  OS.flush();
  ASSERT_NE(Source.find("Held* eh_exception"), std::string::npos) << Source;
  EXPECT_NE(Source.find("eh_exception = neverd_eh_exception;"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("(intptr_t)neverd_eh_exception"), std::string::npos)
      << Source;
}

TEST(ItaniumHandlerBodies, ACleanupOnlyPadBecomesACatchAllThatRethrows) {
  // v1 = risky(); return v1;  L_pad: v6 = exc; held_dtor(); resume(v6);
  std::vector<HighStmt> Body;
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(ret(use(1)));
  const HighFunc Func =
      cleanupFunction(cleanupSites({{kCall, kPad}}), std::move(Body));
  const std::string Source = body(emit(Func));
  const Scope S = scopeAfter(Source);
  ASSERT_NE(S.End, std::string::npos) << Source;
  EXPECT_LT(Source.find("risky()"), S.Catch) << Source;
  EXPECT_GT(Source.find("held_dtor("), S.Catch) << Source;
  EXPECT_LT(Source.find("held_dtor("), S.End) << Source;
  EXPECT_GT(Source.find("return v1;"), S.End) << Source;
  EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("L_401040"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("eh_exception"), std::string::npos) << Source;
  // C has no try: the pad stays, outside the successful return path.
  const std::string C = body(emit(located(Func), /*Structured=*/false));
  EXPECT_NE(C.find("L_401040:"), std::string::npos) << C;
  checkNormalExit(C);
}

TEST(ItaniumHandlerBodies, ConditionalCleanupResumesTheSameException) {
  for (bool WrongException : {false, true}) {
    std::vector<HighStmt> Body;
    Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
    Body.push_back(ret(use(1)));
    std::vector<HighStmt> Early;
    Early.push_back(assign(7, exception()));
    Early.push_back(statement(call("early_dtor", kDtor, {}, true)));
    Early.push_back(resume(WrongException ? constant(42) : use(7)));
    std::vector<HighStmt> Pad;
    Pad.push_back(branch(equals(use(1), 0), std::move(Early)));
    Pad.push_back(assign(6, exception()));
    Pad.push_back(statement(call("late_dtor", kDtor + 16, {}, true)));
    Pad.push_back(resume(use(6)));
    const HighFunc Func = cleanupFunction(cleanupSites({{kCall, kPad}}),
                                          std::move(Body), std::move(Pad));
    const std::string Source = body(emit(Func));
    if (WrongException) {
      EXPECT_NE(Source.find("L_401040"), std::string::npos) << Source;
      EXPECT_NE(Source.find("_Unwind_Resume"), std::string::npos) << Source;
    } else {
      EXPECT_NE(Source.find("} catch (...) {"), std::string::npos) << Source;
      EXPECT_NE(Source.find("early_dtor("), std::string::npos) << Source;
      EXPECT_NE(Source.find("late_dtor("), std::string::npos) << Source;
      EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("eh_exception"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("L_401040"), std::string::npos) << Source;
    }
  }
}

TEST(ItaniumHandlerBodies, ConditionalCleanupSharesOnlyTheWholeContinuation) {
  for (bool DifferentArgument : {false, true}) {
    std::vector<HighStmt> Body;
    Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
    Body.push_back(ret(use(1)));
    const auto Shared = [&](uint64_t Argument) {
      auto Call = call("shared_dtor", kDtor, {constant(Argument)}, true);
      Call->CallSiteAddr = kPad + 8;
      return statement(std::move(Call), kPad + 8);
    };
    std::vector<HighStmt> Early;
    Early.push_back(statement(call("early_dtor", kDtor + 16, {}, true)));
    Early.push_back(Shared(DifferentArgument ? 2 : 1));
    // Tail duplication can assign the jump PC to the copied statement;
    // the call itself retains the occurrence that owns its EH coverage.
    Early.back().Addr = kPad + 4;
    Early.push_back(resume(exception()));
    std::vector<HighStmt> Pad;
    Pad.push_back(branch(equals(use(1), 0), std::move(Early)));
    Pad.push_back(Shared(1));
    Pad.push_back(resume(exception()));
    const auto Source = body(emit(cleanupFunction(
        cleanupSites({{kCall, kPad}}), std::move(Body), std::move(Pad))));
    const auto First = Source.find("shared_dtor(");
    ASSERT_NE(First, std::string::npos) << Source;
    EXPECT_EQ(Source.find("shared_dtor(", First + 1) != std::string::npos,
              DifferentArgument)
        << Source;
    EXPECT_NE(Source.find("early_dtor("), std::string::npos) << Source;
    EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
  }
}

TEST(ItaniumHandlerBodies, ACleanupScopeHoldsNoCallItsPadDoesNotCover) {
  // risky() and risky2() reach the pad; other() between them reaches none, so
  // a handler must not destroy the object when it throws.
  std::vector<HighStmt> Body;
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(assign(2, callAt("other", kRelease, kOther), kOther));
  Body.push_back(assign(3, callAt("risky2", kRisky2, kLater), kLater));
  Body.push_back(ret(use(3)));
  const HighFunc Func = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, 0}, {kLater, kPad}}),
      std::move(Body));
  const std::string Source = body(emit(Func));
  const Scope First = scopeAfter(Source);
  ASSERT_NE(First.End, std::string::npos) << Source;
  const Scope Second = scopeAfter(Source, First.End);
  ASSERT_NE(Second.End, std::string::npos) << Source;
  EXPECT_LT(Source.find("risky()"), First.Catch) << Source;
  const size_t Other = Source.find("other()");
  EXPECT_GT(Other, First.End) << Source;
  EXPECT_LT(Other, Second.Try) << Source;
  EXPECT_GT(Source.find("risky2()"), Second.Try) << Source;
  EXPECT_LT(Source.find("risky2()"), Second.Catch) << Source;
}

TEST(ItaniumHandlerBodies, ACopiedCallKeepsTheCoverOfItsInstruction) {
  // A tail duplicated over a jump takes the jump's address, here one the
  // pad's call site covers; the call it copies is made at kOther, which no
  // pad covers, so it stays out of the scope.
  std::vector<HighStmt> Body;
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(
      statement(callAt("release", kRelease, kOther, true), kCall + 2));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, 0}}), std::move(Body));
  const std::string Source = body(emit(Func));
  const Scope S = scopeAfter(Source);
  ASSERT_NE(S.End, std::string::npos) << Source;
  EXPECT_LT(Source.find("risky()"), S.Catch) << Source;
  EXPECT_GT(Source.find("release()"), S.End) << Source;
  EXPECT_EQ(scopeAfter(Source, S.End).Try, std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, ACopyWithoutAnAddressKeepsItsCallsInstruction) {
  // Work copied into both arms has no address of its own; its call is still
  // the one instruction the pad covers.
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = kEntry;
  Branch.Cond = equals(use(4, 4), 0);
  Branch.Body.push_back(assign(1, callAt("risky", kRisky, kCall), 0));
  Branch.ElseBody.push_back(assign(1, callAt("risky", kRisky, kCall), 0));
  Branch.ElseBody.push_back(
      assign(2, callAt("other", kRelease, kOther), kOther));
  std::vector<HighStmt> Body;
  Body.push_back(std::move(Branch));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, 0}}), std::move(Body));
  const std::string Source = body(emit(Func));
  const Scope First = scopeAfter(Source);
  ASSERT_NE(First.End, std::string::npos) << Source;
  const Scope Second = scopeAfter(Source, First.End);
  ASSERT_NE(Second.End, std::string::npos) << Source;
  EXPECT_GT(Source.find("other()"), Second.End) << Source;
  EXPECT_EQ(Source.find("L_401040"), std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, AnExceptionSpilledThroughAFrameAddressIsResumed) {
  // A frame too large for an immediate offset keeps the address of the slot
  // the pad spills the exception to in another slot:
  //   *(*(fp + 0x40)) = exc; held_dtor(); v7 = *(fp + 0x40); v8 = *v7;
  //   _Unwind_Resume(v8);
  auto SlotAddress = [] {
    return HighExpr::makeLoad(
        HighExpr::makeBinop(NdOp::INT_ADD, use(10), constant(0x40)),
        NdType::makeInt(8, false));
  };
  HighStmt Spill;
  Spill.Kind = StmtKind::Store;
  Spill.StoreAddr = SlotAddress();
  Spill.StoreVal = exception();
  std::vector<HighStmt> Pad;
  Pad.push_back(std::move(Spill));
  Pad.push_back(statement(call("held_dtor", kDtor, {}, true)));
  Pad.push_back(assign(7, SlotAddress()));
  Pad.push_back(
      assign(8, HighExpr::makeLoad(use(7), NdType::makeInt(8, false))));
  Pad.push_back(resume(use(8)));
  std::vector<HighStmt> Body;
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(cleanupSites({{kCall, kPad}}),
                                        std::move(Body), std::move(Pad));
  const std::string Source = body(emit(Func));
  const Scope S = scopeAfter(Source);
  ASSERT_NE(S.End, std::string::npos) << Source;
  EXPECT_GT(Source.find("held_dtor("), S.Catch) << Source;
  EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("eh_exception"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("v7 ="), std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, AnExceptionSpilledOffACopiedFrameBaseIsResumed) {
  // clang -O0 reaches the far slots of a frame too large for an immediate
  // offset from a base it keeps in a slot, and reloads the exception through
  // a copy of that base:
  //   *(*(v10 + 296) + 56) = exc; held_dtor(); v7 = *(v10 + 296);
  //   v8 = *(v7 + 56); _Unwind_Resume(v8);
  // A base held in a variable reads the same way.
  const std::function<ExprPtr()> Bases[] = {
      [] {
        return HighExpr::makeLoad(
            HighExpr::makeBinop(NdOp::INT_ADD, use(10), constant(296)),
            NdType::makeInt(8, false));
      },
      [] { return use(10); }};
  for (const auto &Base : Bases) {
    HighStmt Spill;
    Spill.Kind = StmtKind::Store;
    Spill.StoreAddr = HighExpr::makeBinop(NdOp::INT_ADD, Base(), constant(56));
    Spill.StoreVal = exception();
    std::vector<HighStmt> Pad;
    Pad.push_back(std::move(Spill));
    Pad.push_back(statement(call("held_dtor", kDtor, {}, true)));
    Pad.push_back(assign(7, Base()));
    Pad.push_back(
        assign(8, HighExpr::makeLoad(
                      HighExpr::makeBinop(NdOp::INT_ADD, use(7), constant(56)),
                      NdType::makeInt(8, false))));
    Pad.push_back(resume(use(8)));
    std::vector<HighStmt> Body;
    Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
    Body.push_back(ret(use(1)));
    const HighFunc Func = cleanupFunction(cleanupSites({{kCall, kPad}}),
                                          std::move(Body), std::move(Pad));
    const std::string Source = body(emit(Func));
    const Scope S = scopeAfter(Source);
    ASSERT_NE(S.End, std::string::npos) << Source;
    EXPECT_GT(Source.find("held_dtor("), S.Catch) << Source;
    EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("eh_exception"), std::string::npos) << Source;
    // The copy of the base served the reload alone.
    EXPECT_EQ(Source.find("v7 ="), std::string::npos) << Source;
  }
}

TEST(ItaniumHandlerBodies, ASpillAndAReloadThroughTwoBaseCopiesMatch) {
  // The pad copies the base before the spill and again before the reload:
  //   v5 = *(v10 + 1552); *(v5 + 208) = exc; held_dtor();
  //   v7 = *(v10 + 1552); v8 = *(v7 + 208); _Unwind_Resume(v8);
  auto Base = [] {
    return HighExpr::makeLoad(
        HighExpr::makeBinop(NdOp::INT_ADD, use(10), constant(1552)),
        NdType::makeInt(8, false));
  };
  HighStmt Spill;
  Spill.Kind = StmtKind::Store;
  Spill.StoreAddr = HighExpr::makeBinop(NdOp::INT_ADD, use(5), constant(208));
  Spill.StoreVal = exception();
  std::vector<HighStmt> Pad;
  Pad.push_back(assign(5, Base()));
  Pad.push_back(std::move(Spill));
  Pad.push_back(statement(call("held_dtor", kDtor, {}, true)));
  Pad.push_back(assign(7, Base()));
  Pad.push_back(
      assign(8, HighExpr::makeLoad(
                    HighExpr::makeBinop(NdOp::INT_ADD, use(7), constant(208)),
                    NdType::makeInt(8, false))));
  Pad.push_back(resume(use(8)));
  std::vector<HighStmt> Body;
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(cleanupSites({{kCall, kPad}}),
                                        std::move(Body), std::move(Pad));
  const std::string Source = body(emit(Func));
  const Scope S = scopeAfter(Source);
  ASSERT_NE(S.End, std::string::npos) << Source;
  EXPECT_GT(Source.find("held_dtor("), S.Catch) << Source;
  EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("v5 ="), std::string::npos) << Source;
  EXPECT_EQ(Source.find("v7 ="), std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, AReadThroughABaseRewrittenAfterTheSpillKeepsThePad) {
  // The slot holding the base changes between the spill and its copy, so
  // the reload through the copy reads another slot: the pad keeps its place.
  //   *(*(v10 + 296) + 56) = exc; *(v10 + 296) = v11; v7 = *(v10 + 296);
  //   v8 = *(v7 + 56); _Unwind_Resume(v8);
  auto BaseSlot = [] {
    return HighExpr::makeBinop(NdOp::INT_ADD, use(10), constant(296));
  };
  auto Base = [&] {
    return HighExpr::makeLoad(BaseSlot(), NdType::makeInt(8, false));
  };
  HighStmt Spill;
  Spill.Kind = StmtKind::Store;
  Spill.StoreAddr = HighExpr::makeBinop(NdOp::INT_ADD, Base(), constant(56));
  Spill.StoreVal = exception();
  HighStmt Rebase;
  Rebase.Kind = StmtKind::Store;
  Rebase.StoreAddr = BaseSlot();
  Rebase.StoreVal = use(11);
  std::vector<HighStmt> Pad;
  Pad.push_back(std::move(Spill));
  Pad.push_back(std::move(Rebase));
  Pad.push_back(assign(7, Base()));
  Pad.push_back(
      assign(8, HighExpr::makeLoad(
                    HighExpr::makeBinop(NdOp::INT_ADD, use(7), constant(56)),
                    NdType::makeInt(8, false))));
  Pad.push_back(resume(use(8)));
  std::vector<HighStmt> Body;
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(cleanupSites({{kCall, kPad}}),
                                        std::move(Body), std::move(Pad));
  const std::string Source = body(emit(Func));
  EXPECT_NE(Source.find("L_401040: /* landing pad"), std::string::npos)
      << Source;
}

TEST(ItaniumHandlerBodies, ACallOfNoInstructionKeepsTheCleanupPad) {
  // A call no instruction makes cannot be told covered or not.
  std::vector<HighStmt> Body;
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(statement(call("release", kRelease, {}, true), kOther));
  Body.push_back(ret(use(1)));
  const HighFunc Func =
      cleanupFunction(cleanupSites({{kCall, kPad}}), std::move(Body));
  const std::string Source = body(emit(Func));
  EXPECT_EQ(Source.find("} catch (...) {"), std::string::npos) << Source;
  EXPECT_NE(Source.find("L_401040: /* landing pad"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("_Unwind_Resume"), std::string::npos) << Source;
  // The C view cannot say whether the pad receives that call's exception.
  std::string C;
  llvm::raw_string_ostream OS(C);
  CEmitterOptions Options;
  Options.EmitIncludes = false;
  Options.StructuredExceptionSyntax = false;
  Options.Format = BinaryFormat::ELF;
  EXPECT_THROW(HighCEmitter().emit({Func}, OS, Options), std::invalid_argument);
}

TEST(ItaniumHandlerBodies, ArmsReturningTheirCallsCallThroughThePad) {
  // `if (c) v1 = risky(); else v1 = release(); return v1;` returns each
  // call on its own path, which the plain C view would print as `return
  // risky();`: each call that may unwind into the pad prints as its own
  // statement instead, entering the pad when it unwinds.
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = kEntry;
  Branch.Cond = equals(use(2), 0);
  Branch.Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Branch.ElseBody.push_back(
      assign(1, callAt("release", kRelease, kOther), kOther));
  std::vector<HighStmt> Body;
  Body.push_back(std::move(Branch));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kOther, kPad}}), std::move(Body));
  const std::string C = body(emit(located(Func), /*Structured=*/false));
  EXPECT_EQ(llvm::StringRef(C).count("neverd_eh_invoke("), 2u) << C;
  EXPECT_EQ(C.find("return risky("), std::string::npos) << C;
  EXPECT_EQ(C.find("return release("), std::string::npos) << C;
  EXPECT_NE(C.find("L_401040:"), std::string::npos) << C;
}

TEST(ItaniumHandlerBodies, ABranchWhoseArmsCallThroughThePadIsOneScope) {
  // if (v4) v1 = risky(); else v1 = risky2();  Both calls reach the pad.
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = kEntry;
  Branch.Cond = equals(use(4, 4), 0);
  Branch.Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Branch.ElseBody.push_back(
      assign(1, callAt("risky2", kRisky2, kLater), kLater));
  std::vector<HighStmt> Body;
  Body.push_back(std::move(Branch));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kLater, kPad}}), std::move(Body));
  const std::string Source = body(emit(Func));
  const Scope S = scopeAfter(Source);
  ASSERT_NE(S.End, std::string::npos) << Source;
  EXPECT_LT(S.Try, Source.find("if (")) << Source;
  EXPECT_LT(Source.find("risky2()"), S.Catch) << Source;
  EXPECT_EQ(scopeAfter(Source, S.End).Try, std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, AJumpBetweenProtectedCallsSplitsTheCleanupScope) {
  // if (v4) goto L_later;  v1 = risky();  L_later: v2 = risky2();
  // C++ jumps into no try block.
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = kLater;
  std::vector<HighStmt> Body;
  Body.push_back(branch(equals(use(4, 4), 0), {}));
  Body.back().Body.push_back(std::move(Jump));
  Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  Body.push_back(assign(2, callAt("risky2", kRisky2, kLater), kLater));
  Body.push_back(ret(use(2)));
  const HighFunc Func = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kLater, kPad}}), std::move(Body));
  const std::string Source = body(emit(Func));
  const Scope First = scopeAfter(Source);
  ASSERT_NE(First.End, std::string::npos) << Source;
  const Scope Second = scopeAfter(Source, First.End);
  ASSERT_NE(Second.End, std::string::npos) << Source;
  EXPECT_LT(Source.find("risky()"), First.Catch) << Source;
  EXPECT_GT(Source.find("risky2()"), Second.Try) << Source;
  EXPECT_LT(Source.find("risky2()"), Second.Catch) << Source;
  EXPECT_GT(Source.find("L_401020:"), First.End) << Source;
  EXPECT_EQ(Source.find("_Unwind_Resume"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("landing pad"), std::string::npos) << Source;
}

TEST(ItaniumHandlerBodies, ACoveredCallOnlyAJumpReachesKeepsThePad) {
  // v2 = risky2(); goto L_call; if (v4 == 0) { L_call: v1 = risky(); }
  // The branch is entered only by the jump to its body, so no walk over
  // ordinary statements reaches the call in it; the pad stays.
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = kCall;
  std::vector<HighStmt> Inside;
  Inside.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
  std::vector<HighStmt> Body;
  Body.push_back(assign(2, callAt("risky2", kRisky2, kLater), kLater));
  Body.push_back(std::move(Jump));
  Body.push_back(branch(equals(use(4, 4), 0), std::move(Inside)));
  Body.push_back(ret(use(1)));
  const HighFunc Func = cleanupFunction(
      cleanupSites({{kCall, kPad}, {kLater, kPad}}), std::move(Body));
  const std::string Source = body(emit(Func));
  EXPECT_EQ(Source.find("} catch (...) {"), std::string::npos) << Source;
  EXPECT_NE(Source.find("L_401040: /* landing pad"), std::string::npos)
      << Source;
}

TEST(ItaniumHandlerBodies, NothingFallsOutOfAnEndlessLoop) {
  // while (1) { v1 = risky(); if (v1 == 0) return v1; }  return 7;
  // With the pad gone the loop ends the function; the return after it, which
  // nothing reaches, is not printed.  A loop a break leaves still continues.
  for (const bool Breaks : {false, true}) {
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Addr = kEntry;
    Loop.Cond = constant(1, 1);
    Loop.Body.push_back(assign(1, callAt("risky", kRisky, kCall), kCall));
    std::vector<HighStmt> Leave;
    if (Breaks) {
      HighStmt Break;
      Break.Kind = StmtKind::Break;
      Leave.push_back(std::move(Break));
    } else {
      Leave.push_back(ret(use(1)));
    }
    Loop.Body.push_back(branch(equals(use(1), 0), std::move(Leave)));
    std::vector<HighStmt> Body;
    Body.push_back(std::move(Loop));
    Body.push_back(ret(constant(7)));
    const HighFunc Func =
        cleanupFunction(cleanupSites({{kCall, kPad}}), std::move(Body));
    const std::string Source = body(emit(Func));
    EXPECT_NE(Source.find("} catch (...) {"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("return 7;") != std::string::npos, Breaks) << Source;
  }
}

TEST(ItaniumHandlerBodies, ACatchParameterPointerIsItsValue) {
  std::vector<HighStmt> Pad;
  Pad.push_back(assign(2, beginCatch(exception())));
  Pad.push_back(
      assign(3, HighExpr::makeLoad(
                    HighExpr::makeBinop(NdOp::INT_ADD, use(2), constant(8)),
                    NdType::makeInt(8, false))));
  Pad.push_back(endCatch());
  Pad.push_back(ret(use(3)));
  const HighFunc Func =
      function({clause(1, "P15CxxEhProbeError")}, std::move(Pad), {1});
  const std::string Source = body(emit(Func));
  EXPECT_NE(Source.find("} catch (CxxEhProbeError *e) {"), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("&e"), std::string::npos) << Source;
}

} // namespace
