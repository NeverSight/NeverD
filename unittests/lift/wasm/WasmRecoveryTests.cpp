//===- WasmRecoveryTests.cpp - C of WebAssembly modules -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The C of WebAssembly modules, read and compiled and run against the
/// values the WebAssembly specification gives.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"
#include "loader/WasmModuleWriter.h"

#include "neverd/pipeline/WasmRecovery.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>
#include <string>

using namespace wasm_test;

namespace {

constexpr uint8_t Get = 0x20, Set = 0x21, Const32 = 0x41;

/// A module of functions, each a type index, locals and code, exported under
/// \p Names; types are (i32 i32)->i32, (i32)->i32, (f64 f64)->f64,
/// (f64)->f64, (f64)->i32, (i32 i32 i32)->i32 and (f32 f32)->f32.
Bytes module(const std::vector<std::tuple<uint8_t, Bytes, Bytes>> &Functions,
             const std::vector<std::string> &Names) {
  const Bytes Types = section(
      1, vec({Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}}),
              Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
              Bytes{FuncType} + vec({{F64}, {F64}}) + vec({{F64}}),
              Bytes{FuncType} + vec({{F64}}) + vec({{F64}}),
              Bytes{FuncType} + vec({{F64}}) + vec({{I32}}),
              Bytes{FuncType} + vec({{I32}, {I32}, {I32}}) + vec({{I32}}),
              Bytes{FuncType} + vec({{F32}, {F32}}) + vec({{F32}})}));
  Bytes Declared = unsignedLEB(Functions.size()), Bodies = Declared,
        Exports = unsignedLEB(Names.size());
  for (const auto &[Type, Locals, Code] : Functions) {
    Declared.push_back(Type);
    const Bytes Body = Locals + Code;
    Bodies = Bodies + unsignedLEB(Body.size()) + Body;
  }
  for (size_t K = 0; K < Names.size(); ++K)
    Exports = Exports + name(Names[K]) + Bytes{0x00} + unsignedLEB(K);
  return header() + Types + section(3, Declared) + section(7, Exports) +
         section(10, Bodies);
}

const Bytes NoLocals = {0x00};

/// The module the tests read: each function a WebAssembly rule C's own
/// operators would get wrong without care.
Bytes arithmetic() {
  return module(
      {// add: i32.add wraps.
       {0, NoLocals, {Get, 0, Get, 1, 0x6A, End}},
       // fac: a loop.
       {1,
        {0x01, 0x01, I32},
        {Const32, 1,       Set,  1,    0x02, 0x40, 0x03,    0x40, Get,
         0,       Const32, 2,    0x48, 0x0D, 1,    Get,     1,    Get,
         0,       0x6C,    Set,  1,    Get,  0,    Const32, 1,    0x6B,
         Set,     0,       0x0C, 0,    End,  End,  Get,     1,    End}},
       // divs and rems: traps, and INT_MIN % -1.
       {0, NoLocals, {Get, 0, Get, 1, 0x6D, End}},
       {0, NoLocals, {Get, 0, Get, 1, 0x6F, End}},
       // rot: rotl masks its count.
       {0, NoLocals, {Get, 0, Get, 1, 0x77, End}},
       // fmin: NaN propagates and -0 is below +0.
       {2, NoLocals, {Get, 0, Get, 1, 0xA4, End}},
       // near: ties to even.
       {3, NoLocals, {Get, 0, 0x9E, End}},
       // sat: i32.trunc_sat_f64_s.
       {4, NoLocals, {Get, 0, 0xFC, 0x02, End}},
       // sel: select.
       {5, NoLocals, {Get, 0, Get, 1, Get, 2, 0x1B, End}},
       // twice: a call.
       {1, NoLocals, {Get, 0, Get, 0, 0x10, 0, End}},
       // trunc_s: i32.trunc_f64_s, which traps on NaN and out of range.
       {4, NoLocals, {Get, 0, 0xAA, End}},
       // whole: f64.trunc, toward zero and still a double.
       {3, NoLocals, {Get, 0, 0x9D, End}}},
      {"add", "fac", "divs", "rems", "rot", "fmin_", "near", "sat", "sel",
       "twice", "trunc_s", "whole"});
}

std::string clang() {
#ifdef NEVERD_TEST_CLANG
  return NEVERD_TEST_CLANG;
#else
  auto Program = llvm::sys::findProgramByName("clang");
  return Program ? *Program : std::string();
#endif
}

/// A C unit clang builds into a temporary program.
class Program {
public:
  explicit Program(std::string Compiler) : Compiler(std::move(Compiler)) {
    EXPECT_FALSE(
        llvm::sys::fs::createTemporaryFile("neverd-wasm", "c", Source));
    EXPECT_FALSE(
        llvm::sys::fs::createTemporaryFile("neverd-wasm", "exe", Binary));
  }
  ~Program() {
    llvm::sys::fs::remove(Source);
    llvm::sys::fs::remove(Binary);
  }

  /// Whether \p Unit builds at \p Level, into an object only unless
  /// \p Link; Error says why not.
  bool build(const std::string &Unit, llvm::StringRef Level, bool Link = true) {
    {
      std::error_code EC;
      llvm::raw_fd_ostream Out(Source, EC);
      if (EC) {
        Error = EC.message();
        return false;
      }
      Out << Unit;
    }
    llvm::SmallVector<llvm::StringRef, 8> Arguments = {Compiler, Level, Source,
                                                       "-o", Binary};
    if (!Link)
      Arguments.push_back("-c");
#ifndef _WIN32
    else
      Arguments.push_back("-lm");
#endif
    return llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt, {}, 120,
                                     0, &Error) == 0;
  }

  /// The program's status, run with \p Argument.
  int run(llvm::StringRef Argument) {
    return llvm::sys::ExecuteAndWait(Binary, {Binary, Argument}, std::nullopt,
                                     {}, 60, 0, &Error);
  }

  std::string Error;

private:
  std::string Compiler;
  llvm::SmallString<128> Source, Binary;
};

TEST(WasmRecovery, FunctionsReadAsTheirCWithTheirSignatures) {
  auto Result = neverd::recoverWasmSource(arithmetic());
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  EXPECT_NE(C.find("int32_t add(int32_t a0, int32_t a1)"), std::string::npos)
      << C;
  EXPECT_NE(C.find("double fmin_(double a0, double a1)"), std::string::npos)
      << C;
  // Division by zero and INT_MIN / -1 trap, each check a guard before the
  // division rather than the division nested in it.
  EXPECT_NE(C.find("__builtin_trap()"), std::string::npos) << C;
  EXPECT_NE(C.find("if (a1 == 0) {\n        __builtin_trap();\n    }"),
            std::string::npos)
      << C;
  EXPECT_NE(C.find("\n    return a0 / a1;\n"), std::string::npos) << C;
  // A call names its callee, and no header is needed for a trap.
  EXPECT_NE(C.find("add((int32_t)(a0), (int32_t)(a0))"), std::string::npos)
      << C;
  EXPECT_EQ(C.find("#include <arm_"), std::string::npos) << C;
  ASSERT_EQ(Result->Functions.size(), 12u);
  for (const auto &F : Result->Functions)
    EXPECT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
}

TEST(WasmRecovery, TheCComputesWhatTheModuleComputes) {
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  auto Result = neverd::recoverWasmSource(arithmetic());
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  // Values the WebAssembly specification gives each function.
  const std::string Driver = R"(
#include <math.h>
int main(void) {
  if (add(2147483647, 1) != (int32_t)0x80000000) return 1;
  if (fac(10) != 3628800 || fac(1) != 1) return 2;
  if (divs(7, -2) != -3 || divs(-7, 2) != -3) return 3;
  if (rems((int32_t)0x80000000, -1) != 0 || rems(-7, 2) != -1) return 4;
  if (rot((int32_t)0x80000001, 33) != 3) return 5;
  double m = fmin_(-0.0, 0.0);
  if (m != 0.0 || !signbit(m) || !isnan(fmin_(NAN, 1.0))) return 6;
  if (near(2.5) != 2.0 || near(3.5) != 4.0 || near(-2.5) != -2.0) return 7;
  if (sat(1e20) != 2147483647 || sat(-1e20) != (int32_t)0x80000000 ||
      sat(NAN) != 0 || sat(-1.9) != -1) return 8;
  if (sel(10, 20, 0) != 20 || sel(10, 20, 5) != 10) return 9;
  if (twice(21) != 42) return 10;
  if (trunc_s(-2147483648.9) != (int32_t)0x80000000 ||
      trunc_s(2147483647.9) != 2147483647 || trunc_s(-1.5) != -1) return 11;
  double z = whole(-0.5);
  if (whole(2.7) != 2.0 || whole(-2.7) != -2.0 || z != 0.0 || !signbit(z) ||
      whole(1e300) != 1e300 || !isinf(whole(-INFINITY)) ||
      !isnan(whole(NAN))) return 12;
  return 0;
}
)";
  Program P(Compiler);
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << Result->Source;
  }
}

TEST(WasmRecovery, LocalThrowsRequireAnUnambiguousHandler) {
  auto Recover = [&](Bytes Code) {
    const auto Module =
        header() +
        section(1, vec({{FuncType, 0, 1, I32}, {FuncType, 1, I32, 0}})) +
        section(2, vec({name("env") + name("a") + Bytes{4, 0, 1},
                        name("env") + name("b") + Bytes{4, 0, 1}})) +
        section(3, vec({{0}})) + section(13, vec({{0, 1}})) +
        section(10, vec({body({}, Code + Bytes{End})}));
    return neverd::recoverWasmSource(Module);
  };
  auto Matched =
      Recover({0x06, I32, Const32, 5, 0x08, 2, 0x07, 2, Const32, 2, 0x6a, End});
  ASSERT_TRUE(bool(Matched)) << llvm::toString(Matched.takeError());
  ASSERT_EQ(Matched->Functions.size(), 1u);
  EXPECT_TRUE(Matched->Functions.front().Refusal.empty());
  EXPECT_NE(Matched->Source.find("return 7;"), std::string::npos)
      << Matched->Source;
  auto Check = [&](Bytes Code, llvm::StringRef Reason) {
    auto R = Recover(Code);
    ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
    ASSERT_EQ(R->Functions.size(), 1u);
    const auto &Why = R->Functions.front().Refusal;
    EXPECT_NE(Why.find("offset 0x"), std::string::npos) << Why;
    EXPECT_NE(Why.find(Reason.str()), std::string::npos) << Why;
  };
  Check({0x06, I32, Const32, 5, 0x08, 1, 0x07, 0, 0x19, Const32, 1, End},
        "may alias");
  for (const auto &Code : std::vector<Bytes>{
           {Const32, 5, 0x08, 2},
           {0x06, I32, Const32, 5, 0x08, 2, 0x19, 0x09, 0, End}}) {
    auto R = Recover(Code);
    ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
    EXPECT_TRUE(R->Functions[0].Refusal.empty()) << R->Functions[0].Refusal;
    EXPECT_NE(R->Source.find("__nd_wasm_new_exception("), std::string::npos);
    EXPECT_NE(R->Source.find("__nd_wasm_resume("), std::string::npos);
  }
}

TEST(WasmRecovery, ExceptionsCrossAnUnprotectedFrameBeforeReachingTheCaller) {
  // probe is an import. A raised token must bypass both probe and the
  // ordinary arithmetic continuation in relay, including on indirect calls.
  const auto File =
      header() +
      section(1, vec({{FuncType, 1, I32, 1, I32}, {FuncType, 1, I32, 0}})) +
      section(2, vec({name("env") + name("probe") + Bytes{0, 1}})) +
      section(3, vec({{0}, {0}, {0}, {0}})) + section(4, vec({{0x70, 0, 1}})) +
      section(13, vec({{0, 1}})) +
      section(7,
              vec({name("leaf") + Bytes{0, 1}, name("relay") + Bytes{0, 2},
                   name("outer") + Bytes{0, 3}, name("via") + Bytes{0, 4}})) +
      section(9, vec({Bytes{0, Const32, 0, End} + vec({{2}})})) +
      section(10, vec({body({}, {Get, 0, 0x04, I32, Get, 0, 0x08, 0, 0x05,
                                 Const32, 5, End, End}),
                       body({}, {Get, 0, 0x10, 1, Const32, 3, 0x10, 0, Const32,
                                 1, 0x6a, End}),
                       body({}, {0x06, I32, Get, 0, 0x10, 2, 0x07, 0, Const32,
                                 7, 0x6a, End, End}),
                       body({}, {0x06, I32, Get, 0, Const32, 0, 0x11, 0, 0,
                                 0x07, 0, Const32, 7, 0x6a, End, End})}));
  auto Result = neverd::recoverWasmSource(File);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << F.Refusal;
  const auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <stdlib.h>
static int64_t token,raised,bits;
static int probes,publications;
void probe(int32_t v){probes+=v;}
int64_t __nd_wasm_new_exception(int32_t tag){if(tag)abort();return token=0x100000007LL;}
void __nd_wasm_set_payload_bits(int64_t t,int32_t n,int64_t b){if(t!=token||n)abort();bits=b;}
void __nd_wasm_publish(int64_t t){if(raised||t!=token)abort();raised=t;++publications;}
int64_t __nd_wasm_take_exception(void){int64_t t=raised;raised=0;return t;}
int32_t __nd_wasm_matches(int64_t t,int32_t tag){return t==token&&!tag;}
int32_t __nd_wasm_payload_i32(int64_t t,int32_t n){if(t!=token||n)abort();return (int32_t)bits;}
_Noreturn void __nd_wasm_resume(int64_t t){abort();}
int main(void){
 if(outer(0)!=6||probes!=3||publications)return 1;
 if(outer(35)!=42||probes!=3||publications!=2||raised)return 2;
 if(via(-10)!=-3||probes!=3||publications!=4||raised)return 3;
 if(via(0)!=6||probes!=6||raised)return 4;
 return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << Result->Source;
  }
}

TEST(WasmRecovery, EscapingPayloadKeepsScalarBitsAndOriginalIdentity) {
  // (i32, i64, f32, f64) -> void is also the tag's payload signature.
  const auto Input =
      header() + section(1, vec({{FuncType, 4, I32, I64, F32, F64, 0}})) +
      section(3, vec({{0}, {0}})) + section(13, vec({{0, 0}})) +
      section(7, vec({name("escape_bits") + Bytes{0, 0},
                      name("again_bits") + Bytes{0, 1}})) +
      section(10, vec({body({}, {Get, 0, Get, 1, Get, 2, Get, 3, 0x08, 0, End}),
                       body({}, {0x06, 0x40, Get, 0, Get, 1, Get, 2, Get, 3,
                                 0x08, 0, 0x19, 0x09, 0, End, End})}));
  auto Result = neverd::recoverWasmSource(Input);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << F.Refusal;
  const auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <setjmp.h>
#include <stdlib.h>
static jmp_buf done;
static int64_t token;
static uint64_t bits[4];
static int parts;
int64_t __nd_wasm_new_exception(int32_t tag){if(tag || parts)abort();return token=0x1122334455667788LL;}
void __nd_wasm_set_payload_bits(int64_t t,int32_t n,int64_t b){
  if(t!=token || n!=parts || n>=4)abort();
  bits[parts++]=(uint64_t)b;
}
_Noreturn void __nd_wasm_resume(int64_t t){if(t!=token || parts!=4)abort();longjmp(done,1);}
int main(void){
  for(volatile int i=0;i<2;++i){
    parts=0;
    if(!setjmp(done)){
      (i?again_bits:escape_bits)(-1,0x1234567887654321LL,
          __builtin_bit_cast(float,(uint32_t)0xffc12345),-0.0);
      return 1;
    }
    if(bits[0]!=0xffffffffu || bits[1]!=0x1234567887654321ULL ||
       bits[2]!=0xffc12345u || bits[3]!=0x8000000000000000ULL) return 2;
  }
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << Result->Source;
  }
}

TEST(WasmRecovery, ProtectedCallsKeepResultsCleanupAndOriginalException) {
  // A live stack value below a typed try, a delegated call skipping an
  // intervening handler, and a nested cleanup that catches another exception
  // before rethrowing the first. The shim simulates only the carrier ABI.
  const Bytes File =
      header() +
      section(1, vec({{FuncType, 1, I32, 1, I32}, {FuncType, 1, I32, 0}})) +
      section(2, vec({name("env") + name("invoke_test") + Bytes{0, 0}})) +
      section(3, vec({{0}, {0}, {0}, {0}})) + section(13, vec({{0, 1}})) +
      section(7,
              vec({name("typed") + Bytes{0, 1}, name("delegated") + Bytes{0, 2},
                   name("cleanup") + Bytes{0, 3},
                   name("forwarded") + Bytes{0, 4}})) +
      section(10, vec({body({}, {Const32, 3, 0x06, I32, Get, 0, 0x10, 0, 0x07,
                                 0, Const32, 2, 0x6A, 0x19, Const32, 6, End,
                                 0x6A, End}),
                       body({}, {0x06, I32,  0x06, I32,     0x06, I32,  Get,
                                 0,    0x10, 0,    0x18,    1,    0x19, Const32,
                                 8,    End,  0x19, Const32, 9,    End,  End}),
                       body({}, {0x06, I32,     Get,     0,    0x10, 0,    0x19,
                                 0x06, 0x40,    Const32, 2,    0x10, 0,    0x1A,
                                 0x19, Const32, 0,       0x10, 0,    0x1A, End,
                                 0x09, 0,       End,     End}),
                       body({}, {0x06, I32, 0x06, I32, Get, 0, 0x10, 0, 0x19,
                                 0x09, 0, End, 0x07, 0, End, End})}));
  auto Result = neverd::recoverWasmSource(File);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const std::string &C = Result->Source;
  ASSERT_NE(C.find("__attribute__((noreturn)) void __nd_wasm_resume("),
            std::string::npos)
      << C;
  ASSERT_EQ(C.find("__builtin_trap("), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <setjmp.h>
static jmp_buf target;
static int64_t pending, escaped;
static int calls;
int32_t invoke_test(int32_t a) {
  calls = calls * 10 + a;
  pending = a ? 0x100000000LL + a : 0;
  return 17;
}
int64_t __nd_wasm_take_exception(void) {
  int64_t e = pending;
  pending = 0;
  return e;
}
int32_t __nd_wasm_matches(int64_t e, int32_t tag) {
  return e == 0x100000001LL && tag == 0;
}
int32_t __nd_wasm_payload_i32(int64_t e, int32_t index) {
  return e == 0x100000001LL && !index ? 37 : -100;
}
_Noreturn void __nd_wasm_resume(int64_t e) {
  escaped = e;
  longjmp(target, 1);
}
int main(void) {
  if (typed(0) != 20 || typed(1) != 42 || typed(2) != 9) return 1;
  if (delegated(0) != 17 || delegated(1) != 9) return 2;
  if (forwarded(0) != 17 || forwarded(1) != 37) return 3;
  if (cleanup(0) != 17) return 4;
  calls = 0;
  if (!setjmp(target)) { cleanup(1); return 5; }
  if (escaped != 0x100000001LL || calls != 120) return 6;
  if (!setjmp(target)) { forwarded(2); return 7; }
  if (escaped != 0x100000002LL) return 8;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(C + Driver, Level)) << P.Error << C;
    EXPECT_EQ(P.run(""), 0) << P.Error << C;
  }
}

TEST(WasmRecovery, MinAndMaxPropagateNaNsAndOrderBothZeros) {
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  auto Result = neverd::recoverWasmSource(
      module({{6, NoLocals, {Get, 0, Get, 1, 0x96, End}},
              {6, NoLocals, {Get, 0, Get, 1, 0x97, End}},
              {2, NoLocals, {Get, 0, Get, 1, 0xA4, End}},
              {2, NoLocals, {Get, 0, Get, 1, 0xA5, End}}},
             {"lo32", "hi32", "lo64", "hi64"}));
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  // Unlike fmin and fmax, either NaN reaches the result. The sign of
  // equal zeros depends on both operands, including when the signs agree.
  const std::string Driver = R"(
#include <math.h>
int main(void) {
  double values[] = {-INFINITY, -1.0, -0.0, 0.0, 1.0, INFINITY, NAN};
  for (int i = 0; i < 7; ++i)
    for (int j = 0; j < 7; ++j) {
      double x = values[i], y = values[j];
      double actual[] = {lo32(x,y), hi32(x,y), lo64(x,y), hi64(x,y)};
      for (int k = 0; k < 4; ++k) {
        if (isnan(x) || isnan(y)) {
          if (!isnan(actual[k])) return 1;
        } else {
          double want = (k & 1 ? i > j : i < j) ? x : y;
          if (actual[k] != want || signbit(actual[k]) != signbit(want)) return 2;
        }
      }
    }
  // A signaling NaN becomes a quiet NaN, even when the host operation
  // would return the input bits unchanged.
  volatile uint64_t bits = 0x7ff0000000000001ULL;
  double snan = __builtin_bit_cast(double, bits);
  double lo = lo64(snan, 1.0), hi = hi64(1.0, snan);
  if (!isnan(lo) || !isnan(hi) ||
      !(__builtin_bit_cast(uint64_t, lo) & (1ULL << 51)) ||
      !(__builtin_bit_cast(uint64_t, hi) & (1ULL << 51))) return 3;
  return 0;
}
)";
  Program P(Compiler);
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << Result->Source;
  }
}

TEST(WasmRecovery, VectorLanesSurviveBranchesAndLocalUpdates) {
  const Bytes A{Get, 0, 0xFD, 0x11}, B{Get, 1, 0xFD, 0x11};
  const Bytes First{0xFD, 0x1B, 0, End}, Last{0xFD, 0x1B, 3, End};
  const Bytes Input = module(
      {// Move the result down over a discarded value on the taken edge.
       {0, NoLocals,
        Bytes{0x02, 0x7B, Const32, 9} + A + Bytes{Get, 1, 0x0D, 0, 0x1A, 0x1A} +
            B + Bytes{End} + Last},
       // local.tee leaves a snapshot independent of the following set.
       {0,
        {1, 1, 0x7B},
        A + Bytes{0x22, 2} + B + Bytes{Set, 2, Get, 2, 0xFD, 0xB1, 1} + First},
       // Mixed-source byte shuffle followed by extraction.
       {0, NoLocals,
        A + B +
            Bytes{0xFD, 0x0D, 31, 2, 16, 0, 0, 1, 2, 3, 8, 9, 10, 11, 12, 13,
                  14, 15} +
            First},
       {0, NoLocals, A + Bytes{Get, 1, 0xFD, 0xAC, 1} + First},
       {0, NoLocals, A + B + Bytes{0xFD, 0x37} + First},
       {5, NoLocals, A + B + Bytes{Get, 2, 0xFD, 0x11, 0xFD, 0x52} + First},
       {6, NoLocals, {Get,  0,    0xFD, 0x13, Get,  1, 0xFD, 0x20,
                      3,    0xFD, 0xE0, 1,    Get,  0, 0xFD, 0x13,
                      0xFD, 0xE6, 1,    0xFD, 0x1F, 3, End}}},
      {"carry", "snapshot", "mixbytes", "shifted", "samebits", "pickbits",
       "multiplied"});
  auto Result = neverd::recoverWasmSource(Input);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
int main(void) {
  if (carry(17, 1) != 17 || carry(17, 0) != 0) return 1;
  if (snapshot(17, 5) != 12 || snapshot(9, 22) != -13) return 2;
  if (mixbytes(0x11223344, 0x55667788) != 0x44882255) return 3;
  if (shifted(-32, 34) != -8 || shifted(13, 32) != 13) return 4;
  if (samebits(7, 7) != -1 || samebits(-4, 0) != 0) return 5;
  if (pickbits(0x76, 0x89, 0x0f) != 0x86) return 6;
  if (multiplied(3.0f, -2.0f) != 6.0f) return 7;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << Result->Source;
  }
}

TEST(WasmRecovery, VectorMasksAndConversionsUseTheWholeLane) {
  const Bytes A{Get, 0, 0xFD, 0x11}, B{Get, 1, 0xFD, 0x11};
  const Bytes First{0xFD, 0x1B, 0, End};
  const auto File = module(
      {{0, NoLocals, A + B + Bytes{0xFD, 0x4F, 0xFD, 0x4D} + First},
       {0, NoLocals, A + B + Bytes{0xFD, 0x43, 0xFD, 0xA4, 1, End}},
       {0, NoLocals, A + B + Bytes{0xFD, 0x44} + First},
       {1, NoLocals, A + Bytes{0xFD, 0xE1, 1} + First},
       {1, NoLocals, A + Bytes{0xFD, 0xF8, 1} + First},
       {1, NoLocals, A + Bytes{0xFD, 0xF9, 1} + First},
       {0, NoLocals, A + Bytes{Get, 1, 0xFD, 0x1C, 2, 0xFD, 0xA4, 1, End}}},
      {"inverted", "below", "above", "flip", "tosigned", "tounsigned",
       "signs"});
  auto Result = neverd::recoverWasmSource(File);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
int main(void) {
  if (inverted(0x55,0x13) != ~(0x55 & ~0x13)) return 1;
  if (below(0xbf800000,0) != 15 || below(0x7fc00000,0) != 0 ||
      above(0x3f800000,0) != -1 || above(0,0x7fc00000)) return 2;
  if ((uint32_t)flip(0x7fc12345) != 0xffc12345u || flip(0x80000000) != 0) return 3;
  if (tosigned(0x7fc00000) || tosigned(0x7f800000)!=INT32_MAX ||
      tosigned(0xff800000)!=INT32_MIN || tosigned(0xc0300000)!=-2) return 4;
  if (tounsigned(0x7fc12345) || tounsigned(0xbf800000) ||
      tounsigned(0x7f800000)!=-1 || tounsigned(0x40300000)!=2) return 5;
  if (signs(0,-1)!=4 || signs(-1,0)!=11) return 6;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run(""), 0) << Result->Source;
  }
}

TEST(WasmRecovery, WideningKeepsLaneOrderAndSignAndSqrtKeepsNegativeZero) {
  const Bytes A{Get, 0, 0xfd, 0x11, Get, 1, 0xfd, 0x1c, 3};
  const Bytes Last{0xfd, 0x1b, 3, End};
  const auto File =
      module({{0, NoLocals, A + Bytes{0xfd, 0x87, 1} + Last},
              {0, NoLocals, A + Bytes{0xfd, 0x8a, 1} + Last},
              {0, NoLocals, A + Bytes{0xfd, 0x88, 1, 0xfd, 0xa8, 1} + Last},
              {0, NoLocals, A + Bytes{0xfd, 0xa7, 1} + Last},
              {0, NoLocals, A + Bytes{0xfd, 0xaa, 1} + Last},
              {0, NoLocals, A + Bytes{0xfd, 0xe3, 1} + Last}},
             {"signedPair", "unsignedPair", "widenTwice", "lowWord", "highWord",
              "sqrtLast"});
  auto R = neverd::recoverWasmSource(File);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  for (const auto &F : R->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Refusal;
  const auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
int main(void) {
  if (signedPair(0x7f800000,0)!=0x007fff80) return 1;
  if (unsignedPair(0,0xff810000)!=0x00ff0081) return 2;
  if (widenTwice(0,0x80000000)!=-128) return 3;
  if (lowWord(0x80010000,0)!=-32767 || highWord(0,0xff810000)!=0xff81) return 4;
  if (sqrtLast(0,0x41100000)!=0x40400000 ||
      (uint32_t)sqrtLast(0,0x80000000)!=0x80000000u) return 5;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(R->Source + Driver, Level)) << P.Error << R->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << R->Source;
  }
}

TEST(WasmRecovery, WideVectorLanesPreserveBothHalves) {
  const Bytes Types = section(1, vec({{FuncType, 2, I32, I32, 1, I64}}));
  const Bytes V{Get, 0, 0xfd, 0x11, Get, 1, 0xfd, 0x1c, 3};
  const auto Input =
      header() + Types + section(3, vec({{0}, {0}, {0}})) +
      section(7,
              vec({name("pairbits") + Bytes{0, 0}, name("paired") + Bytes{0, 1},
                   name("promoted") + Bytes{0, 2}})) +
      section(10, vec({body({}, V + Bytes{0xfd, 0x1d, 1, End}),
                       body({}, V + Bytes{Get, 0, 0xfd, 0x11, 0xfd, 0xd6, 1,
                                          0xfd, 0x1d, 1, End}),
                       body({}, {Get, 0, 0xfd, 0x11, Get, 1, 0xfd, 0x1c, 1,
                                 0xfd, 0x5f, 0xfd, 0x1d, 1, End})}));
  auto R = neverd::recoverWasmSource(Input);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  for (const auto &F : R->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Refusal;
  auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
int main(void){
  if ((uint64_t)pairbits(0x89abcdef,0x01234567)!=0x0123456789abcdefULL) return 1;
  if (paired(0x1234,0x1235)!=0 || paired(-1,-1)!=-1) return 2;
  if ((uint64_t)promoted(0,0x3fc00000)!=0x3ff8000000000000ULL) return 3;
  if ((uint64_t)promoted(0,0x80000000)!=0x8000000000000000ULL) return 4;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(R->Source + Driver, Level)) << P.Error << R->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << R->Source;
  }
}

TEST(WasmRecovery, FieldViewsPreserveIntegerAddressesCallsAndAmbiguity) {
  const auto File =
      header() + section(1, vec({{FuncType, 1, I32, 1, I32}})) +
      section(3, vec({{0}, {0}, {0}, {0}})) + section(5, vec({{0, 1}})) +
      section(
          7,
          vec({name("link") + Bytes{0, 0}, name("difference") + Bytes{0, 1},
               name("update") + Bytes{0, 2}, name("overlap") + Bytes{0, 3}})) +
      section(10, vec({body({}, {Get, 0, 0x28, 2, 8, End}),
                       body({{1, I32}}, {Get, 0, 0x10, 0, 0x22, 1, 0x28, 2, 16,
                                         Get, 1, 0x28, 2, 24, 0x6b, End}),
                       body({}, {Get, 0, Const32, 42, 0x36, 2, 4, Get, 0, 0x28,
                                 2, 8, End}),
                       body({}, {Get, 0, 0x28, 2, 8, Get, 0, 0x2f, 1, 10, 0x6a,
                                 End})}));
  auto Original = neverd::recoverWasmSource(File);
  ASSERT_TRUE(bool(Original)) << llvm::toString(Original.takeError());
  EXPECT_EQ(Original->Source.find("->field_"), std::string::npos);
  neverd::WasmRecoveryOptions Options;
  Options.InferFields = true;
  auto R = neverd::recoverWasmSource(File, Options);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  for (const auto &F : R->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Refusal;
  const auto &C = R->Source;
  EXPECT_NE(C.find("int32_t difference(int32_t a0)"), std::string::npos) << C;
  EXPECT_NE(C.find("->field_16"), std::string::npos) << C;
  EXPECT_NE(C.find("->field_24"), std::string::npos) << C;
  EXPECT_NE(C.find("->field_4 = 42"), std::string::npos) << C;
  // Only one pointer conversion at the definition, no repeated casts at
  // the two reads of the returned object.
  EXPECT_NE(C.find("nd_record_f1_p0_at8* record"), std::string::npos) << C;
  EXPECT_EQ(C.find("nd_record_f3_"), std::string::npos) << C;
  auto Raw = neverd::recoverWasmSource(File);
  ASSERT_TRUE(bool(Raw)) << llvm::toString(Raw.takeError());
  EXPECT_EQ(Original->Source, Raw->Source);
  const auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  Program P(Compiler);
  EXPECT_TRUE(P.build(C, "-O2", false)) << P.Error << C;
}

TEST(WasmRecovery, FieldLayoutsShareOnlyUniqueDirectBindings) {
  // Three definitions read the same incoming object at 8, 16 and 24.
  // A fourth reads either of two objects and must retain its own view.
  const auto File =
      header() +
      section(1, vec({{FuncType, 1, I32, 1, I32},
                      {FuncType, 2, I32, I32, 1, I32}})) +
      section(3, vec({{0}, {0}, {0}, {0}, {1}})) + section(5, vec({{0, 1}})) +
      section(10, vec({body({}, {Get, 0, 0x28, 2, 8, End}),
                       body({}, {Get, 0, 0x28, 2, 16, End}),
                       body({}, {Get, 0, 0x10, 0, Get, 0, 0x10, 1, 0x6a, Get, 0,
                                 0x28, 2, 24, 0x6a, End}),
                       body({}, {Get, 0, 0x28, 2, 4, End}),
                       body({}, {Get,  0,    0x10, 3,    Get,  1,  0x10, 3,
                                 0x6a, Get,  0,    0x28, 2,    8,  0x6a, Get,
                                 1,    0x28, 2,    12,   0x6a, End})}));
  neverd::WasmRecoveryOptions Options;
  Options.InferFields = true;
  auto R = neverd::recoverWasmSource(File, Options);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  const auto &C = R->Source;
  for (const auto &F : R->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Refusal;
  EXPECT_EQ(C.find("nd_record_f0_"), std::string::npos) << C;
  EXPECT_EQ(C.find("nd_record_f1_"), std::string::npos) << C;
  for (const auto *Name :
       {"nd_record_f2_p0", "nd_record_f3_p0", "nd_record_f4_p0",
        "nd_record_f4_p1", "->field_8", "->field_16", "->field_24"})
    EXPECT_NE(C.find(Name), std::string::npos) << C;
  Options.Functions = {0};
  auto Alone = neverd::recoverWasmSource(File, Options);
  ASSERT_TRUE(bool(Alone)) << llvm::toString(Alone.takeError());
  EXPECT_NE(Alone->Source.find("nd_record_f0_p0"), std::string::npos);
  EXPECT_EQ(Alone->Source.find("field_24"), std::string::npos);
}

TEST(WasmRecovery, IndexedMemoryRetainsWasm32WrapAndAccessWidth) {
  // The address is evaluated modulo 2^32 before applying the memarg.
  const Bytes Scale{Get, 0, Const32, 2, 0x74};
  const Bytes Read = Bytes{0x28, 2} + unsignedLEB(0x20000) + Bytes{End};
  const auto File =
      header() +
      section(1, vec({{FuncType, 1, I32, 1, I32},
                      {FuncType, 2, I32, I32, 1, I32}})) +
      section(3, vec({{0}, {0}, {1}})) + section(5, vec({{0, 3}})) +
      section(10, vec({body({}, Scale + Read),
                       body({}, Bytes{Get, 0, Const32, 3, 0x74} + Read),
                       body({}, Scale + Bytes{Get, 1, 0x6a} + Read)}));
  neverd::WasmRecoveryOptions Options;
  Options.InferFields = true;
  for (unsigned N = 0; N < 3; ++N) {
    Options.Functions = {N};
    auto R = neverd::recoverWasmSource(File, Options);
    ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
    ASSERT_TRUE(R->Functions[N].Refusal.empty());
    const auto &C = R->Source;
    if (!N)
      EXPECT_NE(C.find("[a0 & 0x3FFFFFFF]"), std::string::npos) << C;
    else
      EXPECT_EQ(C.find(")["), std::string::npos) << C;
  }
}

TEST(WasmRecovery, GuardedRecordArrayRetainsStrideAndMemberWidths) {
  // Two stores share one scaled address, with the higher field first.
  // The element contains a 64-bit word, a byte and three bytes of padding.
  const auto File =
      header() + section(1, vec({{FuncType, 1, I32, 0}})) +
      section(3, vec({{0}, {0}})) + section(5, vec({{0, 1}})) +
      section(10,
              vec({body({{1, I32}},
                        {Get,  0,       Const32, 32,   0x49, 0x04, 0x40,    Get,
                         0,    Const32, 12,      0x6c, 0x22, 1,    Const32, 1,
                         0x3a, 0,       0x88,    8,    Get,  1,    0x42,    2,
                         0x37, 3,       0x80,    8,    End,  End}),
                   // Same stride without the unsigned guard. Multiplication can
                   // wrap.
                   body({}, {Get, 0, Const32, 12, 0x6c, Const32, 1, 0x3a, 0,
                             0x88, 8, End})}));
  neverd::WasmRecoveryOptions Options;
  Options.InferFields = true;
  auto R = neverd::recoverWasmSource(File, Options);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  const auto &C = R->Source;
  EXPECT_NE(C.find("uint64_t field_0;"), std::string::npos) << C;
  EXPECT_NE(C.find("uint8_t field_8;"), std::string::npos) << C;
  EXPECT_NE(C.find("_gap_9[3]"), std::string::npos) << C;
  EXPECT_NE(C.find("].field_8 ="), std::string::npos) << C;
  EXPECT_NE(C.find("].field_0 ="), std::string::npos) << C;
  EXPECT_EQ(C.find("nd_element_f1_"), std::string::npos) << C;
  auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  Program P(Compiler);
  EXPECT_TRUE(P.build(C, "-O2", false)) << P.Error << C;
}

TEST(WasmRecovery, VectorResultsSurviveBothKindsOfCall) {
  const Bytes Args{Get, 0, Get, 1, Get, 2, Get, 3};
  const Bytes V{Get, 0,    0xfd, 0x11, Get, 1, 0xfd, 0x1c, 1, Get,
                2,   0xfd, 0x1c, 2,    Get, 3, 0xfd, 0x1c, 3, End};
  const auto File =
      header() +
      section(1, vec({{FuncType, 4, I32, I32, I32, I32, 1, 0x7b},
                      {FuncType, 4, I32, I32, I32, I32, 1, I32}})) +
      section(3, vec({{0}, {0}, {0}, {1}})) + section(4, vec({{0x70, 0, 2}})) +
      section(7, vec({name("four") + Bytes{0, 0}, name("relay") + Bytes{0, 1},
                      name("viaTable") + Bytes{0, 2},
                      name("lastWord") + Bytes{0, 3}})) +
      section(9, vec({{0, Const32, 1, End, 1, 0}})) +
      section(10, vec({body({}, V), body({}, Args + Bytes{0x10, 0, End}),
                       body({}, Args + Bytes{Const32, 1, 0x11, 0, 0, End}),
                       body({}, Args + Bytes{0x10, 1, 0xfd, 0x1b, 3, End})}));
  auto R = neverd::recoverWasmSource(File);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  for (const auto &F : R->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Refusal;
  const auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
int main(void) {
  unsigned __int128 expected = ((unsigned __int128)0x89abcdef01234567ULL << 64)
                               | 0x800000007fc12345ULL;
  if (relay(0x7fc12345,0x80000000,0x01234567,0x89abcdef)!=expected) return 1;
  if (viaTable(0x7fc12345,0x80000000,0x01234567,0x89abcdef)!=expected) return 2;
  if (lastWord(1,2,3,-4)!=-4) return 3;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(R->Source + Driver, Level)) << P.Error << R->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << R->Source;
  }
}

TEST(WasmRecovery, VectorArgumentsCrossTheRegisterLimitWithTheirType) {
  // The last word of the second vector and the final scalar live on the
  // stack. A function with ten plain i32s has the same C shape but must
  // still fail the indirect call's original WebAssembly type check.
  const Bytes Types = section(
      1,
      vec({Bytes{FuncType} + vec({{0x7B}, {I32}, {0x7B}, {I32}}) + vec({{I32}}),
           Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
           Bytes{FuncType, 10} + Bytes(10, I32) + vec({{I32}})}));
  const Bytes Args = {Get, 0,       0xFD, 0x11, Const32, 7,    0xFD, 0x1C,
                      3,   Const32, 11,   Get,  0,       0xFD, 0x11, Const32,
                      13,  0xFD,    0x1C, 3,    Const32, 17};
  // a0[0] + a0[3] + a1 - a2[3] + a3
  const Bytes Sum = {Get,  0,    0xFD, 0x1B, 0,   Get,  0,    0xFD,
                     0x1B, 3,    0x6A, Get,  1,   0x6A, Get,  2,
                     0xFD, 0x1B, 3,    0x6B, Get, 3,    0x6A, End};
  const Bytes Input =
      header() + Types + section(3, vec({{0}, {1}, {1}, {2}})) +
      section(4, vec({{0x70, 0, 2}})) +
      section(7,
              vec({name("sumwords") + Bytes{0, 0}, name("direct") + Bytes{0, 1},
                   name("via") + Bytes{0, 2}, name("plain") + Bytes{0, 3}})) +
      section(9, vec({Bytes{0, Const32, 0, End} + vec({{0}, {3}})})) +
      section(10, vec({body({}, Sum), body({}, Args + Bytes{0x10, 0, End}),
                       body({}, Args + Bytes{Get, 0, 0x11, 0, 0, End}),
                       body({}, {Get, 0, End})}));
  auto Result = neverd::recoverWasmSource(Input);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <signal.h>
#include <stdlib.h>
static void trap(int sig) { (void)sig; _Exit(99); }
int main(int argc, char **argv) {
  signal(SIGILL, trap);
#ifdef SIGTRAP
  signal(SIGTRAP, trap);
#endif
  if (atoi(argv[1])) return via(1);
  if (sumwords(1,2,3,4,5,6,7,8,9,10) != 11) return 1;
  if (direct(5) != 27 || via(0) != 22) return 2;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run("0"), 0) << Result->Source;
    EXPECT_EQ(P.run("1"), 99) << Result->Source;
  }
}

TEST(WasmRecovery, ZeroLoadsReadOnlyTheirLowWordsAndTrapBeforeStores) {
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}})}));
  auto copy = [](uint8_t Op, uint8_t Offset) {
    // A hint of one byte and a nonzero immediate on both loads.
    return body({}, {Get, 0, Get, 1, 0xFD, Op, 0, 1, 0xFD, 0x0B, 0, 0, Get, 0,
                     0x28, 0, Offset, End});
  };
  const Bytes Module =
      header() + Types + section(3, vec({{0}, {0}, {0}, {0}})) +
      section(5, vec({{0, 2}})) +
      section(
          7, vec({name("zero32") + Bytes{0, 0}, name("zero64") + Bytes{0, 1},
                  name("high") + Bytes{0, 2}, name("splat32") + Bytes{0, 3}})) +
      section(10, vec({copy(0x5C, 0), copy(0x5D, 4),
                       body({}, {Get, 1, 0xFD, 0x5D, 0, 1, 0xFD, 0x1B, 3, End}),
                       copy(0x09, 12)}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  ASSERT_EQ(Result->Functions.size(), 4u);
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <signal.h>
#include <stdlib.h>
#if defined(__linux__)
#include <sys/mman.h>
#elif defined(_WIN32)
#include <windows.h>
#endif
static void trap(int sig) { (void)sig; _Exit(99); }
int main(int argc, char **argv) {
  signal(SIGILL, trap);
#ifdef SIGTRAP
  signal(SIGTRAP, trap);
#endif
  switch (atoi(argv[1])) {
  case 1: return zero32(0, 0x20000 - 4);
  case 2: return zero64(0, 0x20000 - 8);
  case 3: return high(0, -1);
  case 4: return splat32(0, 0x20000 - 4);
  }
#if defined(__linux__) || defined(_WIN32)
  unsigned char *m = 0;
  for (uintptr_t p = 0x10000; p < 0x1000000; p += 0x10000) {
#ifdef _WIN32
    m = VirtualAlloc((void *)p, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    m = mmap((void *)p, 0x10000, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
#endif
    if (m == (unsigned char *)p) break;
    m = 0;
  }
  if (!m) return 1;
  int base = (int)(uintptr_t)m;
  memory0_pages = (base >> 16) + 1;
  for (int i = 0; i < 8; ++i) m[0xfff8 + i] = (unsigned char)(i + 1);
  for (int i = 0; i < 32; ++i) m[i] = 0xff;
  if (zero32(base, base + 0xfffb) != 0x08070605) return 2;
  if (zero64(base + 16, base + 0xfff7) != 0x08070605) return 3;
  if (high(0, base + 0xfff7)) return 4;
  if (splat32(base+32,base+0xfffb)!=0x08070605) return 9;
  for(int i=0;i<16;++i) if(m[32+i]!=5+i%4) return 10;
  for (int i = 0; i < 16; ++i) {
    if (m[i] != (i < 4 ? i + 5 : 0)) return 5;
    if (m[16 + i] != (i < 8 ? i + 1 : 0)) return 6;
  }
  // The first destination word overlaps the second input word.
  if (zero64(base + 20, base + 15) != 0x08070605) return 7;
  for (int i = 0; i < 16; ++i)
    if (m[20 + i] != (i < 8 ? i + 1 : 0)) return 8;
#endif
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run("0"), 0) << P.Error << Result->Source;
    for (auto Bad : {"1", "2", "3", "4"})
      EXPECT_EQ(P.run(Bad), 99) << Bad << Result->Source;
  }
}

TEST(WasmRecovery, BlockValuesTravelWithTheirBranches) {
  // Values a block leaves, by br_table's default, by br_if, by an if's two
  // arms, and two at once by a block of a type index, each with a value of
  // the enclosing block beneath it.
  const Bytes Types = section(
      1, vec({Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
              Bytes{FuncType} + vec({{I32}, {I32}, {I32}}) + vec({{I32}}),
              Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}}),
              Bytes{FuncType} + vec({}) + vec({{I32}, {I32}})}));
  const Bytes Module =
      header() + Types + section(3, vec({{0x00}, {0x01}, {0x02}, {0x02}})) +
      section(7, vec({name("only") + Bytes{0x00, 0x00},
                      name("nest") + Bytes{0x00, 0x01},
                      name("pair") + Bytes{0x00, 0x02},
                      name("brif") + Bytes{0x00, 0x03}})) +
      section(
          10,
          vec({// block (result i32) 41 x br_table 0 end + 1
               body({}, {0x02, I32, Const32, 41, Get, 0, 0x0E, 0x00, 0x00, End,
                         Const32, 1, 0x6A, End}),
               // 1000 + (a ? (b ? (b < c ? b : c) : 5) : c)
               body({}, {Const32, 0xE8, 0x07, Get,  0,    0x04, I32,     Get,
                         1,       0x04, I32,  Get,  1,    Get,  2,       Get,
                         1,       Get,  2,    0x48, 0x1B, 0x05, Const32, 5,
                         End,     0x05, Get,  2,    End,  0x6A, End}),
               // block (type 3) a b (br_if 0 if a == 0) drop 9 end; a - b or
               // a - 9
               body({}, {0x02, 0x03, Get, 0, Get, 1, Get, 0, 0x45, 0x0D, 0x00,
                         0x1A, Const32, 9, End, 0x6B, End}),
               // block (result i32) a + 7 (br_if 0 if b > 0) * 3 end
               body({}, {0x02, I32, Get, 0, Const32, 7, 0x6A, Get, 1, Const32,
                         0, 0x4A, 0x0D, 0x00, Const32, 3, 0x6C, End, End})}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    EXPECT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  // The values WebAssembly's reference interpreter gives.
  const std::string Driver = R"(
int main(void) {
  if (only(0) != 42 || only(5) != 42) return 1;
  if (nest(0, 3, 8) != 1008 || nest(1, 0, 8) != 1005 ||
      nest(1, 3, 8) != 1003 || nest(1, 9, -4) != 996) return 2;
  if (pair(0, 5) != -5 || pair(10, 5) != 1) return 3;
  if (brif(2, 1) != 9 || brif(2, 0) != 27) return 4;
  return 0;
}
)";
  Program P(Compiler);
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run(""), 0) << P.Error << Result->Source;
  }
}

TEST(WasmRecovery, LargeFunctionsKeepEveryLocalAndStackValue) {
  // `last(x)` keeps x in the last of 5,000 locals across a loop's block;
  // `deep()` leaves 1,100 ones on the stack across one and sums them;
  // `busy(x)` makes 70,000 constants, each a temporary of its own, before
  // it returns x: no temporary may be a local.
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
                      Bytes{FuncType} + vec({}) + vec({{I32}})}));
  Bytes Deep;
  for (unsigned K = 0; K < 1100; ++K)
    Deep = Deep + Bytes{Const32, 1};
  Deep = Deep + Bytes{0x03, 0x40, End};
  for (unsigned K = 0; K + 1 < 1100; ++K)
    Deep.push_back(0x6A);
  Deep.push_back(End);
  Bytes Busy;
  for (unsigned K = 0; K < 70000; ++K)
    Busy = Busy + Bytes{Const32, 5, 0x1A};
  Busy = Busy + Bytes{Get, 0, End};
  const Bytes Module = header() + Types +
                       section(3, vec({{0x00}, {0x01}, {0x00}})) +
                       section(7, vec({name("last") + Bytes{0x00, 0x00},
                                       name("deep") + Bytes{0x00, 0x01},
                                       name("busy") + Bytes{0x00, 0x02}})) +
                       section(10, vec({body({unsignedLEB(5000) + Bytes{I32}},
                                             {Get, 0, Set, 0x88, 0x27, 0x03,
                                              0x40, End, Get, 0x88, 0x27, End}),
                                        body({}, Deep), body({}, Busy)}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  for (const auto &F : Result->Functions)
    EXPECT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
int main(void) {
  if (last(7) != 7 || last(-3) != -3) return 1;
  if (deep() != 1100) return 2;
  if (busy(12345) != 12345) return 3;
  return 0;
}
)";
  Program P(Compiler);
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source.substr(0, 4000);
    EXPECT_EQ(P.run(""), 0) << P.Error;
  }
}

TEST(WasmRecovery, TheCTrapsWhereTheModuleTraps) {
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  auto Result = neverd::recoverWasmSource(arithmetic());
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  // Each argument runs one operation the module traps on; "none" runs
  // operations at the edges that do not trap. A trap, an illegal
  // instruction or a breakpoint, ends the program with status 99.
  const std::string Driver = R"(
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
static void trapped(int signal) {
  (void)signal;
  _Exit(99);
}
int main(int argc, char **argv) {
  signal(SIGILL, trapped);
#ifdef SIGTRAP
  signal(SIGTRAP, trapped);
#endif
  volatile int32_t zero = 0, minus = -1, low = (int32_t)0x80000000;
  volatile double nan = NAN, high = 2147483648.0, under = -2147483649.0;
  const char *what = argc > 1 ? argv[1] : "";
  if (!strcmp(what, "div0")) return divs(1, zero);
  if (!strcmp(what, "rem0")) return rems(1, zero);
  if (!strcmp(what, "overflow")) return divs(low, minus);
  if (!strcmp(what, "nan")) return trunc_s(nan);
  if (!strcmp(what, "high")) return trunc_s(high);
  if (!strcmp(what, "under")) return trunc_s(under);
  return divs(low, 1) + rems(low, minus) + trunc_s(high - 1.0) -
         (int32_t)0x80000000 - 2147483647;
}
)";
  Program P(Compiler);
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(Result->Source + Driver, Level))
        << P.Error << Result->Source;
    EXPECT_EQ(P.run("none"), 0) << P.Error;
    for (llvm::StringRef Trap :
         {"div0", "rem0", "overflow", "nan", "high", "under"}) {
      SCOPED_TRACE(Trap.str());
      EXPECT_EQ(P.run(Trap), 99) << P.Error;
    }
  }
}

/// A module whose `dispatch(i, x)` calls slot i of its table with x: slots
/// 1 and 2 hold `inc` and `dbl` of the call's type, slot 3 `pair` of
/// another, slots 0 and 4 nothing.
Bytes indirect(bool Protected = false) {
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
                      Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}})}));
  const Bytes Elements = section(9, vec({Bytes{0x00, Const32, 0x01, End} +
                                         vec({{0x00}, {0x01}, {0x02}})}));
  return header() + Types + section(3, vec({{0x00}, {0x00}, {0x01}, {0x01}})) +
         section(4, vec({{0x70, 0x00, 0x05}})) +
         section(7, vec({name("inc") + Bytes{0x00, 0x00},
                         name("dbl") + Bytes{0x00, 0x01},
                         name("pair") + Bytes{0x00, 0x02},
                         name("dispatch") + Bytes{0x00, 0x03}})) +
         Elements +
         section(10,
                 vec({body({}, {Get, 0, Const32, 1, 0x6A, End}),
                      body({}, {Get, 0, Const32, 2, 0x6C, End}),
                      body({}, {Get, 0, Get, 1, 0x6A, End}),
                      body({}, Protected
                                   ? Bytes{0x06, I32, Get, 1, Get, 0, 0x11, 0,
                                           0, 0x19, Const32, 42, End, End}
                                   : Bytes{Get, 1, Get, 0, 0x11, 0, 0, End})}));
}

TEST(WasmRecovery, AnIndirectCallChecksItsSlotAndCallsWithItsType) {
  auto Result = neverd::recoverWasmSource(indirect());
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  for (const auto &F : Result->Functions)
    EXPECT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  // The call has the type the instruction names, and the carrier's
  // pointer authentication stays out of the C.
  EXPECT_NE(C.find("(int32_t (*)(int32_t))"), std::string::npos) << C;
  EXPECT_EQ(C.find("__neverd_aarch64"), std::string::npos) << C;
  EXPECT_NE(C.find("&inc"), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <signal.h>
#include <stdlib.h>
#include <string.h>
static void trapped(int signal) {
  (void)signal;
  _Exit(99);
}
int main(int argc, char **argv) {
  signal(SIGILL, trapped);
#ifdef SIGTRAP
  signal(SIGTRAP, trapped);
#endif
  const char *what = argc > 1 ? argv[1] : "";
  if (!strcmp(what, "null")) return dispatch(0, 5);
  if (!strcmp(what, "type")) return dispatch(3, 5);
  if (!strcmp(what, "last")) return dispatch(4, 5);
  if (!strcmp(what, "past")) return dispatch(5, 5);
  if (!strcmp(what, "negative")) return dispatch(-1, 5);
  return dispatch(1, 5) != 6 || dispatch(2, 5) != 10;
}
)";
  Program P(Compiler);
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(C + Driver, Level)) << P.Error << C;
    EXPECT_EQ(P.run("none"), 0) << P.Error << C;
    for (llvm::StringRef Trap : {"null", "type", "last", "past", "negative"}) {
      SCOPED_TRACE(Trap.str());
      EXPECT_EQ(P.run(Trap), 99) << P.Error;
    }
  }
}

TEST(WasmRecovery, ProtectedIndirectCallChecksBeforeExceptionDispatch) {
  auto Result = neverd::recoverWasmSource(indirect(true));
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const auto &C = Result->Source;
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const auto Call = C.find("(int32_t (*)(int32_t))");
  EXPECT_NE(Call, std::string::npos) << C;
  EXPECT_NE(C.find("__nd_wasm_take_exception()", Call), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <signal.h>
#include <stdlib.h>
static int raised, checks;
int64_t __nd_wasm_take_exception(void) { ++checks; return raised; }
static void trapped(int sig) { (void)sig; _Exit(checks ? 98 : 99); }
int main(int argc, char **argv) {
  signal(SIGILL, trapped);
#ifdef SIGTRAP
  signal(SIGTRAP, trapped);
#endif
  if (argc > 1 && *argv[1]) return dispatch(atoi(argv[1]), 5);
  if (dispatch(1, 5) != 6) return 1;
  raised = 1;
  return dispatch(2, 5) != 42 || checks != 2;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(C + Driver, Level)) << P.Error << C;
    EXPECT_EQ(P.run(""), 0) << C;
    for (auto Index : {"0", "3", "5"})
      EXPECT_EQ(P.run(Index), 99) << C;
  }
}

TEST(WasmRecovery, AnImportedTableIsAnotherModulesStorage) {
  // The same call through table `env.t`, which the host fills.
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
                      Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}})}));
  const Bytes Module =
      header() + Types +
      section(2,
              vec({name("env") + name("t") + Bytes{0x01, 0x70, 0x00, 0x02}})) +
      section(3, vec({{0x01}})) +
      section(7, vec({name("dispatch") + Bytes{0x00, 0x00}})) +
      section(10, vec({body({}, {Get, 1, Get, 0, 0x11, 0x00, 0x00, End})}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  ASSERT_EQ(Result->Functions.size(), 1u);
  EXPECT_TRUE(Result->Functions[0].Refusal.empty())
      << Result->Functions[0].Refusal;
  // Its slots, their types and its size are all the host's.
  EXPECT_NE(C.find("__asm__(\"t_size\")"), std::string::npos) << C;
  EXPECT_NE(C.find("__asm__(\"t_types\")"), std::string::npos) << C;
  EXPECT_NE(C.find("__asm__(\"t\")"), std::string::npos) << C;
}

TEST(WasmRecovery, ASelectedCallerUsesTheModulesOwnLibraryNames) {
  const Bytes Input =
      header() +
      section(1, vec({{FuncType, 1, I32, 0}, {FuncType, 0, 1, I32}})) +
      section(3, vec({{0}, {1}, {0}, {1}})) +
      section(7, vec({name("free") + Bytes{0, 0},
                      name("pthread_self") + Bytes{0, 1},
                      name("wasm_free") + Bytes{0, 2},
                      name("caller") + Bytes{0, 3}})) +
      section(10, vec({body({}, {End}), body({}, {Const32, 4, End}),
                       body({}, {End}),
                       body({}, {Const32, 7, 0x10, 0, 0x10, 1, End})}));
  neverd::WasmRecoveryOptions Options;
  Options.Named = {"caller"};
  auto R = neverd::recoverWasmSource(Input, Options);
  ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
  ASSERT_EQ(R->Functions.size(), 4u);
  EXPECT_FALSE(R->Functions[0].Selected);
  EXPECT_EQ(R->Functions[0].Name, "free");
  EXPECT_EQ(R->Functions[2].Name, "wasm_free");
  EXPECT_TRUE(R->Functions[3].Refusal.empty());
  const auto &C = R->Source;
  EXPECT_EQ(C.find("<stdlib.h>"), std::string::npos) << C;
  EXPECT_EQ(C.find("<pthread.h>"), std::string::npos) << C;
  EXPECT_NE(C.find("wasm_free_2("), std::string::npos) << C;
  EXPECT_NE(C.find("wasm_pthread_self("), std::string::npos) << C;
  Options.Named = {"free"};
  auto Named = neverd::recoverWasmSource(Input, Options);
  ASSERT_TRUE(bool(Named)) << llvm::toString(Named.takeError());
  EXPECT_TRUE(Named->Functions[0].Selected);
  EXPECT_FALSE(Named->Functions[2].Selected);
  const auto Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
static int seen;
void wasm_free_2(int32_t x) { seen=x; }
int32_t wasm_pthread_self(void) { return 4; }
int main(void) { return caller()!=4 || seen!=7; }
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(C + Driver, Level)) << P.Error << C;
    EXPECT_EQ(P.run(""), 0) << P.Error << C;
  }
}

TEST(WasmRecovery, AnImportIsTheHostsFunctionOfItsType) {
  // `env.puts` of type (i32) -> i32, which `hello` calls with an address.
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}}) + vec({{I32}}),
                      Bytes{FuncType} + vec({}) + vec({{I32}})}));
  const Bytes Module =
      header() + Types +
      section(2, vec({name("env") + name("puts") + Bytes{0x00, 0x00}})) +
      section(3, vec({{0x01}})) +
      section(7, vec({name("hello") + Bytes{0x00, 0x01}})) +
      section(10, vec({body({}, {Const32, 0x80, 0x08, 0x10, 0x00, End})}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  // Not the C library's puts, which takes a pointer: the host's, apart.
  EXPECT_NE(C.find("int32_t env_puts(int32_t)"), std::string::npos) << C;
  EXPECT_NE(C.find("env_puts("), std::string::npos) << C;
  EXPECT_EQ(C.find("<stdio.h>"), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  Program P(Compiler);
  EXPECT_TRUE(P.build(C, "-O0", /*Link=*/false)) << P.Error << C;
}

/// A module with an imported global `g`, a global `h` that `g` sets, a
/// global `k` of 5, data at 0x100 and 0x200, and a function that reads them
/// and the byte at 0x150 between the data; its memory imported when
/// \p ImportedMemory, else its own.
Bytes globalsAndData(bool ImportedMemory) {
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}}) + vec({{I32}})}));
  std::vector<Bytes> Imported = {name("env") + name("g") +
                                 Bytes{0x03, I32, 0x00}};
  if (ImportedMemory)
    Imported.push_back(name("env") + name("memory") + Bytes{0x02, 0x00, 0x01});
  Bytes Imports = unsignedLEB(Imported.size());
  for (const Bytes &I : Imported)
    Imports = Imports + I;
  const Bytes Globals = section(6, vec({Bytes{I32, 0x01, 0x23, 0x00, End},
                                        Bytes{I32, 0x01, Const32, 0x05, End}}));
  // g + h + k + load8_u(a0 + 0x100) + load8_u(0x200) + load8_u(0x150)
  const Bytes Code = {0x23, 0x00, 0x23, 0x01, 0x6A, 0x23, 0x02,    0x6A,
                      Get,  0x00, 0x2D, 0x00, 0x80, 0x02, 0x6A,    Const32,
                      0x00, 0x2D, 0x00, 0x80, 0x04, 0x6A, Const32, 0x00,
                      0x2D, 0x00, 0xD0, 0x02, 0x6A, End};
  const Bytes Data = section(
      11, vec({Bytes{0x00, Const32, 0x80, 0x02, End} + vec({{'h'}, {'i'}}),
               Bytes{0x00, Const32, 0x80, 0x04, End} + vec({{'x'}})}));
  return header() + Types + section(2, Imports) + section(3, vec({{0x00}})) +
         (ImportedMemory ? Bytes{} : section(5, vec({{0x00, 0x01}}))) +
         Globals +
         section(7, vec({name("peek") + Bytes{0x00, 0x00},
                         name("h") + Bytes{0x03, 0x01},
                         name("k") + Bytes{0x03, 0x02}})) +
         section(10, vec({body({}, Code)})) + Data;
}

TEST(WasmRecovery, DataAndGlobalsHoldOnlyWhatTheModuleStates) {
  auto Result = neverd::recoverWasmSource(globalsAndData(false));
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  // The import is another module's storage, with no value of this one's.
  EXPECT_NE(C.find("__asm__(\"g\")"), std::string::npos) << C;
  EXPECT_EQ(C.find("uint32_t g;"), std::string::npos) << C;
  EXPECT_EQ(C.find("uint32_t g ="), std::string::npos) << C;
  // h's first value is g's, which the module does not know: no value.
  EXPECT_EQ(C.find("uint32_t h"), std::string::npos) << C;
  EXPECT_NE(C.find("uint32_t k = 5;"), std::string::npos) << C;
  // The data's bytes; the module's own memory starts zero, so the byte
  // between the segments is a zero object.
  EXPECT_NE(C.find("= 0x78;"), std::string::npos) << C;
  EXPECT_NE(C.find("uint8_t byte_150;"), std::string::npos) << C;
  EXPECT_EQ(C.find("*(uint8_t *)0x150"), std::string::npos) << C;
}

TEST(WasmRecovery, AnImportedMemoryHoldsOnlyTheSegmentsBytes) {
  auto Result = neverd::recoverWasmSource(globalsAndData(true));
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  // The segments' bytes; the byte between them is the host's, read where
  // it is, with no value.
  EXPECT_NE(C.find("= 0x78;"), std::string::npos) << C;
  EXPECT_NE(C.find("*(uint8_t *)0x150"), std::string::npos) << C;
  EXPECT_EQ(C.find("byte_150"), std::string::npos) << C;
}

TEST(WasmRecovery, AtomicAccessesObserveOldBitsAndTrapBeforeWriting) {
  const Bytes Types = section(1, vec({{FuncType, 2, I32, I32, 1, I32},
                                      {FuncType, 3, I32, I32, I32, 1, I32},
                                      {FuncType, 2, I32, I64, 1, I64}}));
  const Bytes Pair{Get, 0, Get, 1};
  const Bytes Input =
      header() + Types +
      section(3, vec({{0}, {1}, {0}, {0}, {2}, {0}, {0}, {2}})) +
      section(5, vec({{3, 2, 2}})) +
      section(
          7,
          vec({name("addbyte") + Bytes{0, 0}, name("casbyte") + Bytes{0, 1},
               name("halfword") + Bytes{0, 2}, name("subword") + Bytes{0, 3},
               name("swapword") + Bytes{0, 4}, name("bitsor") + Bytes{0, 5},
               name("bitsand") + Bytes{0, 6}, name("bitsxor") + Bytes{0, 7}})) +
      section(10, vec({body({}, Pair + Bytes{0xFE, 0x20, 0, 1, End}),
                       body({}, Pair + Bytes{Get, 2, 0xFE, 0x4A, 0, 1, End}),
                       body({}, Pair + Bytes{0xFE, 0x1A, 1, 2, Get, 0, 0xFE,
                                             0x13, 1, 2, End}),
                       body({}, Pair + Bytes{0xFE, 0x25, 2, 4, End}),
                       body({}, Pair + Bytes{0xFE, 0x47, 2, 8, End}),
                       body({}, Pair + Bytes{0xFE, 0x33, 2, 4, End}),
                       body({}, Pair + Bytes{0xFE, 0x2E, 0, 1, End}),
                       body({}, Pair + Bytes{0xFE, 0x3F, 1, 2, End})}));
  auto Result = neverd::recoverWasmSource(Input);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  ASSERT_EQ(Result->Functions.size(), 8u);
  for (const auto &F : Result->Functions)
    ASSERT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  const auto &C = Result->Source;
  for (auto Op : {"__atomic_load_n", "__atomic_store_n", "__atomic_fetch_add",
                  "__atomic_exchange_n", "__atomic_compare_exchange_n"})
    EXPECT_NE(C.find(Op), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
#include <signal.h>
#include <stdlib.h>
#if defined(__linux__)
#include <sys/mman.h>
#elif defined(_WIN32)
#include <windows.h>
#endif
static void trapped(int sig) { (void)sig; _Exit(99); }
int main(int argc, char **argv) {
  signal(SIGILL, trapped);
#ifdef SIGTRAP
  signal(SIGTRAP, trapped);
#endif
  switch (atoi(argv[1])) {
  case 1: return subword(0x10001, 1);
  case 2: return halfword(0x1fffe, 0);
  case 3: return addbyte(-1, 1);
  case 4: return bitsor(0x10001, 1);
  }
#if defined(__linux__) || defined(_WIN32)
  unsigned char *m = 0;
  for (uintptr_t p = 0x10000; p < 0x1000000; p += 0x10000) {
#ifdef _WIN32
    m = VirtualAlloc((void *)p, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    m = mmap((void *)p, 0x10000, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
#endif
    if (m == (unsigned char *)p) break;
    m = 0;
  }
  if (!m) return 1;
  int base = (int)(uintptr_t)m;
  memory0_pages = (base >> 16) + 1;
  m[1]=254;
  if (addbyte(base, 0x105)!=254 || m[1]!=3) return 2;
  if (casbyte(base, 2, 0x1aa)!=3 || m[1]!=3) return 3;
  if (casbyte(base, 0x103, 0x1aa)!=3 || m[1]!=170) return 4;
  if (halfword(base, 0x1feed)!=0xfeed || m[2]!=0xed || m[3]!=0xfe) return 5;
  if (subword(base, 1)!=0 || subword(base, -3)!=-1 || m[4]!=2) return 6;
  if (swapword(base, -1)!=0 || swapword(base, 0x1000000a5LL)!=0xffffffffLL ||
      m[8]!=0xa5 || m[9]!=0 || m[12]!=0) return 7;
  if (bitsor(base,0x105)!=2 || m[4]!=7 || m[5]!=1) return 8;
  if (bitsand(base,0x1f1)!=170 || m[1]!=160 || m[0]!=0) return 9;
  if (bitsxor(base,0x100ff)!=0xfeed || m[2]!=0x12 || m[3]!=0xfe || m[4]!=7) return 10;
#endif
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(C + Driver, Level)) << P.Error << C;
    EXPECT_EQ(P.run("0"), 0) << P.Error << C;
    for (auto Arg : {"1", "2", "3", "4"})
      EXPECT_EQ(P.run(Arg), 99) << Arg << C;
  }
}

TEST(WasmRecovery, MemoryGrowsWithinItsMaximum) {
  // A memory of one page, at most four; `size` and `grow` of it.
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({}) + vec({{I32}}),
                      Bytes{FuncType} + vec({{I32}}) + vec({{I32}})}));
  const Bytes Module = header() + Types + section(3, vec({{0x00}, {0x01}})) +
                       section(5, vec({{0x01, 0x01, 0x04}})) +
                       section(7, vec({name("size") + Bytes{0x00, 0x00},
                                       name("grow") + Bytes{0x00, 0x01}})) +
                       section(10, vec({body({}, {0x3F, 0x00, End}),
                                        body({}, {Get, 0, 0x40, 0x00, End})}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  for (const auto &F : Result->Functions)
    EXPECT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  EXPECT_NE(C.find("memory0_pages = 1;"), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Driver = R"(
int main(void) {
  if (size() != 1 || grow(2) != 1 || size() != 3) return 1;
  if (grow(2) != -1 || size() != 3) return 2;
  if (grow(1) != 3 || size() != 4 || grow(0) != 4) return 3;
  return 0;
}
)";
  Program P(Compiler);
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(C + Driver, Level)) << P.Error << C;
    EXPECT_EQ(P.run(""), 0) << P.Error << C;
  }
}

TEST(WasmRecovery, BulkMemoryIsTheCLibrarysMoveAndSet) {
  // `copy(d, s, n)` is memory.copy and `fill(d, v, n)` memory.fill.
  const Bytes Types =
      section(1, vec({Bytes{FuncType} + vec({{I32}, {I32}, {I32}}) + vec({})}));
  const Bytes Module =
      header() + Types + section(3, vec({{0x00}, {0x00}})) +
      section(5, vec({{0x00, 0x02}})) +
      section(7, vec({name("copy") + Bytes{0x00, 0x00},
                      name("fill") + Bytes{0x00, 0x01}})) +
      section(
          10,
          vec({body({}, {Get, 0, Get, 1, Get, 2, 0xFC, 0x0A, 0x00, 0x00, End}),
               body({}, {Get, 0, Get, 1, Get, 2, 0xFC, 0x0B, 0x00, End})}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  const std::string &C = Result->Source;
  for (const auto &F : Result->Functions)
    EXPECT_TRUE(F.Refusal.empty()) << F.Name << ": " << F.Refusal;
  EXPECT_NE(C.find("memmove("), std::string::npos) << C;
  EXPECT_NE(C.find("memset("), std::string::npos) << C;
  EXPECT_NE(C.find("<string.h>"), std::string::npos) << C;
  const std::string Compiler = clang();
  if (Compiler.empty())
    GTEST_SKIP() << "clang is required";
  const std::string Checks = R"(
#include <signal.h>
#include <stdlib.h>
static void trap(int sig) { (void)sig; _Exit(99); }
int main(int argc, char **argv) {
  signal(SIGILL, trap);
#ifdef SIGTRAP
  signal(SIGTRAP, trap);
#endif
  switch (atoi(argv[1])) {
  case 1: fill(-1, 1, 2); break;
  case 2: copy(0, 0x1ffff, 2); break;
  case 3: copy(0x20001, 0, 0); break;
  case 4: copy(0, 0x20001, 0); break;
  case 5: fill(1, 1, -1); break;
  default: fill(0x20000, 0, 0); copy(0, 0x20000, 0); break;
  }
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    ASSERT_TRUE(P.build(C + Checks, Level)) << P.Error << C;
    EXPECT_EQ(P.run("0"), 0) << C;
    for (auto Bad : {"1", "2", "3", "4", "5"})
      EXPECT_EQ(P.run(Bad), 99) << Bad << C;
  }
#ifdef __linux__
  // Linear memory where the C reads it: the second page at 0x10000.
  const std::string Driver = R"(
#include <sys/mman.h>
int main(void) {
  unsigned char *m = mmap((void *)0x10000, 0x10000, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                          -1, 0);
  if (m != (unsigned char *)0x10000)
    return 2;
  for (int i = 0; i < 256; ++i)
    m[i] = (unsigned char)i;
  copy(0x10010, 0x10000, 64);
  for (int i = 0; i < 64; ++i)
    if (m[0x10 + i] != i)
      return 3;
  fill(0x10200, 0x1AB, 8);
  for (int i = 0; i < 8; ++i)
    if (m[0x200 + i] != 0xAB || m[0x208] != 0)
      return 4;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    Program P(Compiler);
    SCOPED_TRACE(Level.str());
    ASSERT_TRUE(P.build(C + Driver, Level)) << P.Error << C;
    EXPECT_EQ(P.run(""), 0) << P.Error << C;
  }
#else
  Program P(Compiler);
  EXPECT_TRUE(P.build(C, "-O0", /*Link=*/false)) << P.Error << C;
#endif
}

TEST(WasmRecovery, AFunctionItCannotLowerIsNamedNotGuessed) {
  // memory.size, and a load from a 64-bit memory, refuse their functions
  // alone.
  const Bytes Types = section(1, vec({Bytes{FuncType} + vec({}) + vec({})}));
  const Bytes Module =
      header() + Types + section(3, vec({{0x00}, {0x00}, {0x00}})) +
      section(5, vec({{0x04, 0x01}})) +
      section(7, vec({name("plain") + Bytes{0x00, 0x00},
                      name("size") + Bytes{0x00, 0x01},
                      name("wide") + Bytes{0x00, 0x02}})) +
      section(10, vec({body({}, {End}), body({}, {0x3F, 0x00, 0x1A, End}),
                       body({}, {0x42, 0x00, 0x28, 0x02, 0x00, 0x1A, End})}));
  auto Result = neverd::recoverWasmSource(Module);
  ASSERT_TRUE(bool(Result)) << llvm::toString(Result.takeError());
  ASSERT_EQ(Result->Functions.size(), 3u);
  EXPECT_TRUE(Result->Functions[0].Refusal.empty());
  EXPECT_EQ(Result->Functions[1].Name, "size");
  EXPECT_NE(Result->Functions[1].Refusal.find("memory.size"), std::string::npos)
      << Result->Functions[1].Refusal;
  // Each names where its code lies: its first instruction.
  EXPECT_EQ(Module.at(Result->Functions[1].CodeOffset), 0x3F);
  EXPECT_EQ(Module.at(Result->Functions[2].CodeOffset), 0x42);
  EXPECT_EQ(Result->Functions[2].Name, "wide");
  EXPECT_NE(Result->Functions[2].Refusal.find("64-bit memory"),
            std::string::npos)
      << Result->Functions[2].Refusal;
  EXPECT_NE(Result->Source.find("void plain(void)"), std::string::npos)
      << Result->Source;
  EXPECT_EQ(Result->Source.find("size("), std::string::npos) << Result->Source;
  EXPECT_EQ(Result->Source.find("wide("), std::string::npos) << Result->Source;
}

} // namespace
