//===- HighCIntegerWidthTests.cpp - Executable integer width checks -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

ExprPtr parameter(unsigned Id, TypeRef Type) {
  MedVar Var;
  Var.Kind = MedVar::Param;
  Var.Id = static_cast<int>(Id);
  Var.Size = Type->Size;
  Var.TheArch = Arch::X64;
  return HighExpr::makeVar(Var, Type);
}

ExprPtr selectValue(ExprPtr Condition, ExprPtr Taken, ExprPtr Other,
                    TypeRef Type) {
  auto E =
      HighExpr::makeBinop(NdOp::SELECT, std::move(Condition), std::move(Taken));
  E->Operands.push_back(std::move(Other));
  E->Type = std::move(Type);
  return E;
}

void returnValue(HighFunc &Func, ExprPtr Value) {
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = std::move(Value);
  Func.Body.push_back(std::move(Return));
}

std::string emitFunctions(const std::vector<HighFunc> &Functions,
                          const BinaryImage *Image = nullptr) {
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Image = Image;
  EXPECT_TRUE(HighCEmitter().emit(Functions, OS, Options));
  OS.flush();
  return Source;
}

std::string executionHarness(const std::string &Checks) {
  return R"(
#include <inttypes.h>
#include <stdio.h>
static unsigned failures;
static void check_value(const char *name, uint64_t got, uint64_t expected) {
    if (got != expected) {
        fprintf(stderr, "%s: got 0x%016" PRIx64 ", expected 0x%016" PRIx64 "\n",
                name, got, expected);
        ++failures;
    }
}
int main(void) {
)" + Checks +
         "    return failures != 0;\n}\n";
}

std::string argument(const TypeRef &Type, const char *Bits) {
  return "(" + typeToC(Type) + ")UINT64_C(" + Bits + ")";
}

void appendCheck(std::string &Checks, const std::string &Name,
                 const std::string &Arguments, const char *Expected) {
  Checks += "    check_value(\"" + Name + "(" + Arguments + ")\", " +
            "(uint64_t)" + Name + "(" + Arguments + "), UINT64_C(" + Expected +
            "));\n";
}

void compileAndExecute(const std::string &Source, bool CheckShiftUB,
                       bool CheckArithmeticUB = false,
                       llvm::StringRef Optimization = "-O1",
                       llvm::ArrayRef<llvm::StringRef> ExtraArgs = {},
                       llvm::StringRef CompilerOverride = {}) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler =
      CompilerOverride.empty() ? NEVERD_TEST_CLANG : CompilerOverride.str();
#else
  auto FoundCompiler = llvm::sys::findProgramByName(
      CompilerOverride.empty() ? llvm::StringRef("clang") : CompilerOverride);
  ASSERT_TRUE(static_cast<bool>(FoundCompiler)) << "clang is required";
  const std::string Compiler = *FoundCompiler;
#endif
  llvm::SmallString<128> SourcePath, ExecutablePath, ErrorPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-integer-width", "c",
                                                  SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-integer-width", "exe",
                                                  ExecutablePath));
  llvm::FileRemover RemoveExecutable(ExecutablePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-integer-width", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(SourcePath, EC);
    ASSERT_FALSE(EC) << EC.message();
    OS << Source;
  }
  llvm::SmallVector<llvm::StringRef, 16> Arguments{
      Compiler, "-std=c11", Optimization, "-fno-inline", "-Werror=return-type"};
  if (CheckShiftUB) {
    // Trap mode requires no platform sanitizer runtime. An unsupported
    // compiler is a real test failure rather than an unreported skip.
    Arguments.push_back("-fsanitize=shift");
    Arguments.push_back("-fsanitize-trap=shift");
  }
  if (CheckArithmeticUB) {
    Arguments.push_back("-fsanitize=signed-integer-overflow");
    Arguments.push_back("-fsanitize-trap=signed-integer-overflow");
  }
  Arguments.append(ExtraArgs.begin(), ExtraArgs.end());
  Arguments.append({SourcePath, "-o", ExecutablePath});
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  std::string Error;
  const int CompileStatus = llvm::sys::ExecuteAndWait(
      Compiler, Arguments, std::nullopt, Redirects, 30, 0, &Error);
  auto CompileErrors = llvm::MemoryBuffer::getFile(ErrorPath);
  ASSERT_EQ(CompileStatus, 0)
      << Error << (CompileErrors ? (*CompileErrors)->getBuffer().str() : "")
      << "\n"
      << Source;
  llvm::SmallVector<llvm::StringRef, 1> RunArguments{ExecutablePath};
  const int RunStatus = llvm::sys::ExecuteAndWait(
      ExecutablePath, RunArguments, std::nullopt, Redirects, 30, 0, &Error);
  auto RunErrors = llvm::MemoryBuffer::getFile(ErrorPath);
  EXPECT_EQ(RunStatus, 0) << Error
                          << (RunErrors ? (*RunErrors)->getBuffer().str() : "")
                          << "\n"
                          << Source;
}

std::string rotateExecutionSource() {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (unsigned Bytes : {1u, 2u, 4u, 8u}) {
    const unsigned Bits = Bytes * 8;
    const auto Type = NdType::makeInt(Bytes, false);
    for (unsigned Amount : {1u, Bits - 1}) {
      HighFunc Function;
      Function.Name =
          "rotate_" + std::to_string(Bits) + "_" + std::to_string(Amount);
      Function.ReturnType = Type;
      Function.Params = {{"value", Type}};
      auto Value = parameter(0, Type);
      auto Left = HighExpr::makeBinop(NdOp::INT_LEFT, Value,
                                      HighExpr::makeConst(Amount, 4));
      auto Right = HighExpr::makeBinop(NdOp::INT_RIGHT, Value,
                                       HighExpr::makeConst(Bits - Amount, 4));
      Left->Type = Right->Type = Type;
      auto Rotated = HighExpr::makeBinop(NdOp::INT_OR, Left, Right);
      Rotated->Type = Type;
      returnValue(Function, Rotated);
      for (uint64_t Input : {UINT64_C(0), UINT64_C(1), UINT64_MAX,
                             UINT64_C(0x8173c52a49bd06ef)}) {
        const auto Expected =
            llvm::APInt(Bits, Input).rotl(Amount).getZExtValue();
        Checks += "    check_value(\"rotate\", " + Function.Name +
                  "(UINT64_C(" + std::to_string(Input) + ")), UINT64_C(" +
                  std::to_string(Expected) + "));\n";
      }
      Functions.push_back(std::move(Function));
    }
    for (unsigned Amount : {0u, 1u, Bits - 1, Bits, Bits + 1, UINT32_MAX}) {
      const uint64_t Input = UINT64_C(0x8173c52a49bd06ef);
      const auto Expected =
          llvm::APInt(Bits, Input).rotl(Amount % Bits).getZExtValue();
      Checks += "    value_reads = count_reads = 0;\n"
                "    check_value(\"builtin rotate\", __builtin_rotateleft" +
                std::to_string(Bits) + "(next_value(), next_count(" +
                std::to_string(Amount) + "u)), UINT64_C(" +
                std::to_string(Expected) +
                "));\n"
                "    if (value_reads != 1 || count_reads != 1) return 9;\n";
    }
  }
  return emitFunctions(Functions) + R"(
static unsigned value_reads, count_reads;
static uint64_t next_value(void) {
    ++value_reads;
    return UINT64_C(0x8173c52a49bd06ef);
}
static unsigned next_count(unsigned value) {
    ++count_reads;
    return value;
}
)" + executionHarness(Checks);
}

TEST(HighCIntegerWidths, ADeadFetchStillAddsExactlyOnce) {
  const auto Word = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(Word);
  auto Body = [&](bool Read, uint64_t Amount) {
    HighFunc F;
    F.Name = "increment";
    F.Params = {{"p", Pointer}};
    F.ReturnType = Word;
    MedVar Old;
    Old.Kind = MedVar::Temp;
    Old.TheArch = Arch::X64;
    Old.Id = 12;
    Old.Size = 8;
    HighStmt Add;
    Add.Kind = StmtKind::Assign;
    Add.Addr = 0x1100;
    Add.Dst = HighExpr::makeVar(Old, Word);
    Add.Val = HighExpr::makeBinop(NdOp::ATOMIC_ADD, parameter(0, Pointer),
                                  HighExpr::makeConst(Amount, 8));
    Add.Val->Type = Word;
    Add.Val->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
    F.Body.push_back(Add);
    returnValue(F, Read ? HighExpr::makeVar(Old, Word)
                        : HighExpr::makeConst(0, 8));
    return F;
  };
  auto F = Body(false, 1);
  ASSERT_TRUE(eliminateHighDeadPhiCopies(F));
  ASSERT_EQ(F.Body.front().Kind, StmtKind::ExprStmt);
  EXPECT_EQ(F.Body.front().Addr, 0x1100u);
  EXPECT_FALSE(F.Body.front().Dst);
  ASSERT_TRUE(F.Body.front().Val);
  EXPECT_EQ(F.Body.front().Val->Op, NdOp::ATOMIC_ADD);
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
  const auto Source = emitFunctions({F});
  EXPECT_NE(Source.find("lock addq"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("lock xadd"), std::string::npos) << Source;
  EXPECT_NE(Source.find("\"memory\", \"cc\""), std::string::npos) << Source;
  auto Live = Body(true, 1);
  EXPECT_FALSE(eliminateHighDeadPhiCopies(Live));
  EXPECT_NE(emitFunctions({Live}).find("lock xaddq"), std::string::npos);
  auto Named = Body(false, 1);
  Named.Body.front().KeepsName = true;
  EXPECT_FALSE(eliminateHighDeadPhiCopies(Named));
  auto Conditional = Body(false, 1);
  HighStmt If;
  If.Kind = StmtKind::If;
  If.Cond = parameter(0, Pointer);
  If.Body.push_back(Conditional.Body.back());
  If.Body.front().RetVal = Conditional.Body.front().Dst;
  Conditional.Body.insert(Conditional.Body.begin() + 1, std::move(If));
  EXPECT_FALSE(eliminateHighDeadPhiCopies(Conditional));
  auto Segment = Body(false, 1);
  Segment.Body.front().Val->MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  ASSERT_TRUE(eliminateHighDeadPhiCopies(Segment));
  EXPECT_NE(emitFunctions({Segment}).find("lock xaddq %0, %%gs:(%1)"),
            std::string::npos);
  auto Large = Body(false, uint64_t{1} << 32);
  eliminateHighDeadPhiCopies(Large);
  EXPECT_NE(emitFunctions({Large}).find("lock xaddq"), std::string::npos);
}

TEST(HighCIntegerWidths, LocalELFBitViewsDoNotDependOnTheUnitPrelude) {
  std::vector<HighFunc> Funcs;
  auto View = [&](const char *Name, const TypeRef &From, const TypeRef &To) {
    auto &F = Funcs.emplace_back();
    F.Entry = 0x1100 + Funcs.size() * 0x20;
    F.Name = Name;
    F.Params = {{"x", From}};
    F.ReturnType = To;
    returnValue(F, HighExpr::makeBitCast(parameter(0, From), To));
  };
  for (uint16_t Bytes : {4, 8}) {
    const auto Bits = NdType::makeInt(Bytes, false);
    const auto Real = NdType::makeFloat(Bytes);
    View(Bytes == 4 ? "real32" : "real64", Bits, Real);
    View(Bytes == 4 ? "word32" : "word64", Real, Bits);
  }
  CEmitterOptions Options;
  for (Arch Target : {Arch::ARM, Arch::X64}) {
    SCOPED_TRACE(static_cast<unsigned>(Target));
    Options.TheArch = Target;
    Options.Format = BinaryFormat::ELF;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
    OS.flush();
    const auto First = Source.find("/* neverd.entry:");
    ASSERT_NE(First, std::string::npos) << Source;
    const auto Definitions = Source.substr(First);
    ASSERT_EQ(Definitions.find("__builtin_bit_cast"), std::string::npos)
        << Source;
    const auto Program = "#include <stdint.h>\n" + Definitions + R"c(
int main(void) {
  uint32_t b32[] = {0, 1, 0x80000000U, 0x7f800000U, 0x7fc08123U, 0xbf800000U};
  uint64_t b64[] = {0, 1, 0x8000000000000000ULL, 0x7ff0000000000000ULL,
                    0x7ff8dead76543210ULL, 0xbff0000000000000ULL};
  for (unsigned i=0;i<sizeof b32/sizeof *b32;++i)
    if (word32(real32(b32[i]))!=b32[i])return 1;
  for (unsigned i=0;i<sizeof b64/sizeof *b64;++i)
    if (word64(real64(b64[i]))!=b64[i])return 2;
  return 0;
}
)c";
    auto GCC = llvm::sys::findProgramByName("gcc");
    for (llvm::StringRef Level : {"-O0", "-O2"}) {
      compileAndExecute(Program, false, false, Level);
      if (GCC)
        compileAndExecute(Program, false, false, Level, {}, *GCC);
    }
  }
}

TEST(HighCIntegerWidths, BitsOfADoubleKeepTheirSourceLocations) {
  const auto Word = NdType::makeInt(8, false);
  const auto Real = NdType::makeFloat(8);
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "unpack_word";
  F.Params = {{"bits", Word}};
  F.ReturnType = Real;
  returnValue(F, HighExpr::makeBitCast(parameter(0, Word), Real));
  HighStmt &Return = F.Body.front();
  Return.Addr = F.Entry;
  HighSourceMap Origins = {
      observeHighStatement(F.Entry, {Return.Addr, 0}, Return)};
  CSourceMap Map;
  Map.HighSources = &Origins;
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.SourceMap = &Map;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  EXPECT_EQ(Source, emitFunctions({F}));
  EXPECT_NE(Source.find("#define __builtin_bit_cast"), std::string::npos)
      << Source;
  ASSERT_EQ(Map.Definitions.size(), 1u);
  ASSERT_EQ(Map.Anchors.size(), 1u);
  const auto Span = Map.Anchors.front().Span;
  ASSERT_LT(Span.Begin, Span.End);
  ASSERT_LE(Span.End, Source.size());
  EXPECT_TRUE(
      llvm::StringRef(Source).slice(Span.Begin, Span.End).contains("return "));
  EXPECT_NE(llvm::StringRef(Source)
                .slice(Map.Definitions.front().Begin, Span.Begin)
                .find("unpack_word("),
            llvm::StringRef::npos);

  const std::string Program = Source + R"c(
int main(void) {
  const uint64_t values[] = {0, 1, UINT64_C(0x8000000000000000),
                             UINT64_C(0x7ff8357912345678)};
  unsigned next = 0;
  for (unsigned i = 0; i < sizeof values / sizeof *values; ++i) {
    uint64_t actual = __builtin_bit_cast(uint64_t, unpack_word(values[next++]));
    if (actual != values[i] || next != i + 1) return 1;
  }
  return 0;
}
)c";
  auto GCC = llvm::sys::findProgramByName("gcc");
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    compileAndExecute(Program, false, false, Level);
    if (GCC)
      compileAndExecute(Program, false, false, Level, {}, *GCC);
  }

  F.ReturnType = Word;
  Return.RetVal = parameter(0, Word);
  EXPECT_EQ(emitFunctions({F}).find("#define __builtin_bit_cast"),
            std::string::npos);
}

TEST(HighCIntegerWidths, FixedWidthRotatesKeepBitsAndEvaluationCount) {
  const auto Source = rotateExecutionSource();
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, true, true, Optimization);
}

TEST(HighCIntegerWidths, FixedWidthRotatesCompileWithGNU) {
#if defined(__linux__)
  const auto Compiler = llvm::sys::findProgramByName("gcc");
  ASSERT_TRUE(bool(Compiler))
      << "GNU C is required for the compatibility check";
  const auto Source = rotateExecutionSource();
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, false, false, Optimization,
                      {"-fsanitize=shift,signed-integer-overflow",
                       "-fsanitize-undefined-trap-on-error"},
                      *Compiler);
#else
  GTEST_SKIP() << "GNU native execution runs on Linux; MIPS GCC cross-calls "
                  "are qualified separately";
#endif
}

TEST(HighCIntegerWidths, UnsignedMachineWidthArithmeticUsesDeclaredType) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  auto AddOne = [&](const std::string &Name, TypeRef Declared,
                    TypeRef OperandType, TypeRef ResultType, const char *Input,
                    const char *Expected) {
    HighFunc Func;
    Func.Name = Name;
    Func.ReturnType = ResultType;
    Func.Params = {{"arg0", Declared}};
    auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, parameter(0, OperandType),
                                   HighExpr::makeConst(1, 4));
    Sum->Type = ResultType;
    returnValue(Func, Sum);
    appendCheck(Checks, Name, argument(Declared, Input), Expected);
    Functions.push_back(std::move(Func));
  };

  const auto U16 = NdType::makeInt(2, false);
  const auto U32 = NdType::makeInt(4, false);
  const auto S32 = NdType::makeInt(4, true);
  const auto U64 = NdType::makeInt(8, false);
  AddOne("natural_u32_add", U32, U32, U32, "0xffffffff", "0");
  AddOne("natural_u64_add", U64, U64, U64, "0xffffffffffffffff", "0");
  AddOne("natural_u32_to_s32", U32, S32, S32, "0xffffff9c",
         "0xffffffffffffff9d");
  // C promotes uint16_t to int, so the result still needs an explicit
  // machine-width truncation. Signed operands also need unsigned arithmetic
  // to avoid signed-overflow UB, even if HighIR inferred an unsigned result.
  AddOne("narrow_u16_add", U16, U16, U16, "0xffff", "0");
  AddOne("signed_s32_add", S32, S32, S32, "0x7fffffff", "0xffffffff80000000");
  AddOne("signed_decl_unsigned_ir_add", S32, U32, U32, "0xffffffff", "0");

  const std::string Source = emitFunctions(Functions);
  auto Body = [&](const std::string &Name) {
    const size_t Begin = Source.find(Name + "(");
    EXPECT_NE(Begin, std::string::npos) << Source;
    if (Begin == std::string::npos)
      return std::string{};
    const size_t End = Source.find("\n}", Begin);
    EXPECT_NE(End, std::string::npos) << Source;
    return Source.substr(Begin, End == std::string::npos ? End : End - Begin);
  };
  EXPECT_NE(Body("natural_u32_add").find("return arg0 + 1;"), std::string::npos)
      << Source;
  EXPECT_NE(Body("natural_u64_add").find("return arg0 + 1;"), std::string::npos)
      << Source;
  // The int32_t return converts the unsigned sum itself.
  EXPECT_NE(Body("natural_u32_to_s32").find("return arg0 + 1;"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Body("narrow_u16_add").find("return arg0 + 1;"), std::string::npos)
      << Source;
  EXPECT_EQ(Body("signed_s32_add").find("return arg0 + 1;"), std::string::npos)
      << Source;
  EXPECT_EQ(Body("signed_decl_unsigned_ir_add").find("return arg0 + 1;"),
            std::string::npos)
      << Source;
  compileAndExecute(Source + executionHarness(Checks), false,
                    /*CheckArithmeticUB=*/true);
}

TEST(HighCIntegerWidths, SignedWordArithmeticNeedsOnlyIntegerTypes) {
  // A function copied out of a translation unit should not need a
  // compiler-specific bit-cast prelude to wrap ordinary integer words.
  std::vector<HighFunc> Functions;
  for (uint16_t Bytes : {1, 2, 4, 8, 16}) {
    auto Word = NdType::makeInt(Bytes, true);
    HighFunc F;
    F.Name = "negative" + std::to_string(8 * Bytes);
    F.Params = {{"a", Word}, {"b", Word}};
    F.ReturnType = NdType::makeInt(4, true);
    auto Value = HighExpr::makeBinop(NdOp::INT_ADD, parameter(0, Word),
                                     parameter(1, Word));
    Value->Type = Word;
    auto Less = HighExpr::makeBinop(NdOp::INT_SLESS, Value,
                                    HighExpr::makeConst(0, Bytes));
    Less->Type = NdType::makeInt(1, false);
    returnValue(F, Less);
    Functions.push_back(std::move(F));
  }
  const auto Source = emitFunctions(Functions);
  EXPECT_EQ(Source.find("__builtin_bit_cast"), std::string::npos) << Source;
  const auto Program = Source + R"c(
int main(void) {
  if (!negative8(INT8_MAX, 1) || negative8(INT8_MIN, -1)) return 1;
  if (!negative16(INT16_MAX, 1) || negative16(INT16_MIN, -1)) return 2;
  if (!negative32(INT32_MAX, 1) || negative32(INT32_MIN, -1)) return 3;
  if (!negative64(INT64_MAX, 1) || negative64(INT64_MIN, -1)) return 4;
  __int128_t max = (__int128_t)(((__uint128_t)1 << 127) - 1);
  if (!negative128(max, 1) || negative128(-max - 1, -1)) return 5;
  return negative128(-1, 1) != 0;
}
)c";
  auto GCC = llvm::sys::findProgramByName("gcc");
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    compileAndExecute(Program, false, true, Level);
    if (GCC)
      compileAndExecute(Program, false, false, Level, {}, *GCC);
  }
}

TEST(HighCIntegerWidths, ArithmeticWrapsBeforeWideningWithoutSignedOverflow) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const unsigned Bits = Width * 8;
    const uint64_t Max = UINT64_MAX >> (64 - Bits);
    const uint64_t Values[] = {0, 1, Max >> 1, (Max >> 1) + 1, Max - 1, Max};
    for (bool Signed : {false, true})
      for (NdOp Op : {NdOp::INT_ADD, NdOp::INT_SUB, NdOp::INT_MULT}) {
        const auto Type = NdType::makeInt(Width, Signed);
        HighFunc Func;
        Func.Name = "wrap" + std::to_string(Bits) + (Signed ? "_s" : "_u") +
                    std::to_string(static_cast<int>(Op));
        Func.ReturnType = NdType::makeInt(8, false);
        Func.Params = {{"arg0", Type}, {"arg1", Type}};
        auto Value =
            HighExpr::makeBinop(Op, parameter(0, Type), parameter(1, Type));
        Value->Type = Type;
        // Widening after the expression must observe its already wrapped
        // result, including signed reinterpretation at the narrow width.
        auto Widened = std::make_shared<HighExpr>();
        Widened->Kind = ExprKind::Cast;
        Widened->Type = Widened->CastTo = Func.ReturnType;
        Widened->Operands = {Value};
        returnValue(Func, Widened);
        for (uint64_t Left : Values)
          for (uint64_t Right : Values) {
            const llvm::APInt A(Bits, Left), B(Bits, Right);
            const llvm::APInt Result = Op == NdOp::INT_ADD   ? A + B
                                       : Op == NdOp::INT_SUB ? A - B
                                                             : A * B;
            const auto Expected = std::to_string(
                (Signed ? Result.sextOrTrunc(64) : Result.zextOrTrunc(64))
                    .getZExtValue());
            appendCheck(Checks, Func.Name,
                        argument(Type, std::to_string(Left).c_str()) + ", " +
                            argument(Type, std::to_string(Right).c_str()),
                        Expected.c_str());
          }
        Functions.push_back(std::move(Func));
      }
  }
  const auto WideMax = llvm::APInt::getAllOnes(128);
  const llvm::APInt WideValues[] = {llvm::APInt(128, 0), llvm::APInt(128, 1),
                                    WideMax.lshr(1),     WideMax.lshr(1) + 1,
                                    WideMax - 1,         WideMax};
  auto WideLiteral = [](const llvm::APInt &Value) {
    return "(((__uint128_t)UINT64_C(" +
           std::to_string(Value.lshr(64).getZExtValue()) +
           ") << 64) | UINT64_C(" +
           std::to_string(Value.trunc(64).getZExtValue()) + "))";
  };
  for (bool Signed : {false, true})
    for (NdOp Op : {NdOp::INT_ADD, NdOp::INT_SUB, NdOp::INT_MULT}) {
      const auto Type = NdType::makeInt(16, Signed);
      HighFunc Func;
      Func.Name = std::string("wrap128_") + (Signed ? "s" : "u") +
                  std::to_string(static_cast<int>(Op));
      Func.ReturnType = Type;
      Func.Params = {{"arg0", Type}, {"arg1", Type}};
      auto Value =
          HighExpr::makeBinop(Op, parameter(0, Type), parameter(1, Type));
      Value->Type = Type;
      returnValue(Func, Value);
      for (const auto &Left : WideValues)
        for (const auto &Right : WideValues) {
          const llvm::APInt Result = Op == NdOp::INT_ADD   ? Left + Right
                                     : Op == NdOp::INT_SUB ? Left - Right
                                                           : Left * Right;
          auto WideArgument = [&](const llvm::APInt &Bits) {
            return Signed ? "__builtin_bit_cast(__int128_t, " +
                                WideLiteral(Bits) + ")"
                          : WideLiteral(Bits);
          };
          Checks += "    { __uint128_t actual = (__uint128_t)" + Func.Name +
                    "(" + WideArgument(Left) + ", " + WideArgument(Right) +
                    "); check_value(\"" + Func.Name +
                    " low\", (uint64_t)actual, UINT64_C(" +
                    std::to_string(Result.trunc(64).getZExtValue()) +
                    ")); check_value(\"" + Func.Name +
                    " high\", (uint64_t)(actual >> 64), UINT64_C(" +
                    std::to_string(Result.lshr(64).getZExtValue()) + ")); }\n";
        }
      Functions.push_back(std::move(Func));
    }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), false,
                    true);
}

TEST(HighCIntegerWidths, MemoryUpdatesWrapAtTheirStoredWidth) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const unsigned Bits = Width * 8;
    const llvm::APInt Max = llvm::APInt::getAllOnes(Bits);
    const llvm::APInt Values[] = {llvm::APInt(Bits, 0), llvm::APInt(Bits, 1),
                                  Max.lshr(1), Max.lshr(1) + 1, Max};
    for (bool Signed : {false, true})
      for (bool ThroughLocal : {false, true})
        for (NdOp Op : {NdOp::INT_ADD, NdOp::INT_SUB}) {
          const auto Type = NdType::makeInt(Width, Signed);
          const auto Pointer = NdType::makePtr(NdType::makeVoid());
          HighFunc Func;
          Func.Name = "update" + std::to_string(Bits) + (Signed ? "_s" : "_u") +
                      (ThroughLocal ? "_local" : "_direct") +
                      (Op == NdOp::INT_ADD ? "_add" : "_sub");
          Func.ReturnType = NdType::makeVoid();
          Func.Params = {{"arg0", Pointer}};
          auto Address = parameter(0, Pointer);
          auto Base = HighExpr::makeLoad(Address, Type);
          if (ThroughLocal) {
            MedVar Local;
            Local.Kind = MedVar::Temp;
            Local.Id = 17;
            Local.Size = Width;
            Local.TheArch = Arch::X64;
            HighStmt Load;
            Load.Kind = StmtKind::Assign;
            Load.Dst = HighExpr::makeVar(Local, Type);
            Load.Val = Base;
            Func.Body.push_back(std::move(Load));
            Base = HighExpr::makeVar(Local, Type);
          }
          auto Updated =
              HighExpr::makeBinop(Op, Base, HighExpr::makeConst(3, Width));
          Updated->Type = Type;
          HighStmt Store;
          Store.Kind = StmtKind::Store;
          Store.StoreAddr = Address;
          Store.StoreVal = Updated;
          Func.Body.push_back(std::move(Store));
          for (const auto &Value : Values) {
            const auto Expected = Op == NdOp::INT_ADD ? Value + 3 : Value - 3;
            Checks +=
                "    { " + typeToC(Type) + " value = " +
                argument(Type, std::to_string(Value.getZExtValue()).c_str()) +
                "; " + Func.Name + "(&value); check_value(\"" + Func.Name +
                "\", (uint64_t)(" + typeToC(NdType::makeInt(Width, false)) +
                ")value, UINT64_C(" + std::to_string(Expected.getZExtValue()) +
                ")); }\n";
          }
          Functions.push_back(std::move(Func));
        }
  }
  const auto Source = emitFunctions(Functions) + executionHarness(Checks);
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, false, true, Optimization);
}

TEST(HighCIntegerWidths, AnEnumSwitchCanTestOtherRegisterValues) {
  auto Mode = NdType::makeNamedRecord("Mode", 4, true);
  Mode->FieldDisplayNames = {"Idle", "Ready"};
  Mode->FieldDisplayOffsets = {0, 1};
  const auto Word = NdType::makeInt(4);
  auto Arm = [](unsigned Result) {
    HighFunc F;
    returnValue(F, HighExpr::makeConst(Result, 4));
    return F.Body;
  };
  auto Make = [&](const char *Name, va_t Entry, bool Extra) {
    HighFunc F;
    F.Name = Name;
    F.Entry = Entry;
    F.ReturnType = Word;
    F.Params = {{"mode", Mode}};
    HighStmt S;
    S.Kind = StmtKind::Switch;
    S.SwitchExpr = parameter(0, Word);
    S.Cases.push_back({0, Arm(3)});
    S.Cases.push_back({1, Arm(5)});
    if (Extra)
      S.Cases.push_back({9, Arm(7)});
    S.DefaultBody = Arm(11);
    F.Body.push_back(std::move(S));
    return F;
  };
  HighFunc Guarded = Make("guarded", 0x3000, true);
  Guarded.Body = Arm(11);
  for (unsigned Value : {9u, 1u}) {
    HighStmt Test;
    Test.Kind = StmtKind::If;
    Test.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, parameter(0, Word),
                                    HighExpr::makeConst(Value, 4));
    Test.Body = std::move(Guarded.Body);
    Guarded.Body = {std::move(Test)};
  }
  returnValue(Guarded, HighExpr::makeConst(5, 4));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
    CRecordDefinitions D;
    D.Text = "enum Mode { Idle, Ready };\n";
    D.Enumerations = {"Mode"};
    return D;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit(
      {Make("extended", 0x1000, true), Make("closed", 0x2000, false), Guarded},
      OS, Options));
  EXPECT_NE(Source.find("switch (mode)"), std::string::npos) << Source;
  EXPECT_EQ(llvm::StringRef(Source).count("case Ready:"), 3u) << Source;
  EXPECT_EQ(llvm::StringRef(Source).count("case 9:"), 2u) << Source;
  const auto Program = Source + R"c(
int main(void) {
  return extended(Idle) != 3 || extended(Ready) != 5 ||
         extended((Mode)9) != 7 || extended((Mode)12) != 11 ||
         closed(Idle) != 3 || closed(Ready) != 5 || closed((Mode)9) != 11 ||
         guarded(Ready) != 5 || guarded((Mode)9) != 5 || guarded(Idle) != 11;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level, "-Werror"});
}

TEST(HighCIntegerWidths, NamedFieldArithmeticUsesModularOperations) {
  std::vector<HighFunc> Functions;
  std::string Declarations = "#include <stdint.h>\n";
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const unsigned Bits = Width * 8;
    const llvm::APInt Max = llvm::APInt::getAllOnes(Bits);
    const llvm::APInt Values[] = {llvm::APInt(Bits, 0), llvm::APInt(Bits, 1),
                                  Max.lshr(1), Max.lshr(1) + 1, Max};
    for (bool Signed : {false, true}) {
      const auto Type = NdType::makeInt(Width, Signed);
      const auto RecordName =
          "ArithmeticPair" + std::to_string(Bits) + (Signed ? "S" : "U");
      auto Record = NdType::makeNamedRecord(RecordName, Width * 2);
      Record->FieldDisplayNames = {"left", "right"};
      Record->FieldDisplayOffsets = {0, Width};
      Record->FieldDisplayTypes = {Type, Type};
      const auto Pointer = NdType::makePtr(Record);
      Declarations += "typedef struct " + RecordName + " { " + typeToC(Type) +
                      " left, right; } " + RecordName + ";\n";
      for (NdOp Op : {NdOp::INT_ADD, NdOp::INT_SUB, NdOp::INT_MULT}) {
        HighFunc Func;
        Func.Name = "field" + std::to_string(Bits) + (Signed ? "_s" : "_u") +
                    std::to_string(static_cast<int>(Op));
        Func.ReturnType = Type;
        Func.Params = {{"arg0", Pointer}};
        auto RightAddress =
            HighExpr::makeBinop(NdOp::INT_ADD, parameter(0, Pointer),
                                HighExpr::makeConst(Width, 8));
        RightAddress->Type = NdType::makeInt(8, false);
        auto Value = HighExpr::makeBinop(
            Op, HighExpr::makeLoad(parameter(0, Pointer), Type),
            HighExpr::makeLoad(RightAddress, Type));
        Value->Type = Type;
        returnValue(Func, Value);
        for (const auto &Left : Values)
          for (const auto &Right : Values) {
            const auto Expected = Op == NdOp::INT_ADD   ? Left + Right
                                  : Op == NdOp::INT_SUB ? Left - Right
                                                        : Left * Right;
            Checks +=
                "    { " + RecordName + " pair = {" +
                argument(Type, std::to_string(Left.getZExtValue()).c_str()) +
                ", " +
                argument(Type, std::to_string(Right.getZExtValue()).c_str()) +
                "}; check_value(\"" + Func.Name + "\", (uint64_t)(" +
                typeToC(NdType::makeInt(Width, false)) + ")" + Func.Name +
                "(&pair), UINT64_C(" + std::to_string(Expected.getZExtValue()) +
                ")); }\n";
          }
        Functions.push_back(std::move(Func));
      }
    }
  }
  const auto Source =
      Declarations + emitFunctions(Functions) + executionHarness(Checks);
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, false, true, Optimization);
}

TEST(HighCIntegerWidths, MemoryUpdateRetainsNarrowedOperandViews) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  const auto U8 = NdType::makeInt(1, false);
  const auto U64 = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  for (bool ThroughLocal : {false, true}) {
    HighFunc Func;
    Func.Name = ThroughLocal ? "update_narrow_local" : "update_narrow_direct";
    Func.ReturnType = NdType::makeVoid();
    Func.Params = {{"arg0", Pointer}};
    auto Address = parameter(0, Pointer);
    auto Narrow = std::make_shared<HighExpr>();
    Narrow->Kind = ExprKind::Cast;
    Narrow->Type = Narrow->CastTo = U8;
    Narrow->Operands = {HighExpr::makeLoad(Address, U64)};
    auto Base = HighExpr::makeUnary(NdOp::INT_ZEXT, Narrow);
    Base->Type = U64;
    if (ThroughLocal) {
      MedVar Local;
      Local.Kind = MedVar::Temp;
      Local.Id = 23;
      Local.Size = 8;
      Local.TheArch = Arch::X64;
      HighStmt Load;
      Load.Kind = StmtKind::Assign;
      Load.Dst = HighExpr::makeVar(Local, U64);
      Load.Val = Base;
      Func.Body.push_back(std::move(Load));
      Base = HighExpr::makeVar(Local, U64);
    }
    auto Updated =
        HighExpr::makeBinop(NdOp::INT_ADD, Base, HighExpr::makeConst(3, 8));
    Updated->Type = U64;
    HighStmt Store;
    Store.Kind = StmtKind::Store;
    Store.StoreAddr = Address;
    Store.StoreVal = Updated;
    Func.Body.push_back(std::move(Store));
    for (uint64_t Input : {UINT64_C(0x180), UINT64_C(0xffff)})
      Checks += "    { uint64_t value = UINT64_C(" + std::to_string(Input) +
                "); " + Func.Name + "(&value); check_value(\"" + Func.Name +
                "\", value, UINT64_C(" + std::to_string((Input & 0xff) + 3) +
                ")); }\n";
    Functions.push_back(std::move(Func));
  }
  const auto Source = emitFunctions(Functions) + executionHarness(Checks);
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, false, true, Optimization);
}

TEST(HighCIntegerWidths, NamedFieldUpdatesPreserveAdjacentFields) {
  std::vector<HighFunc> Functions;
  std::string Declarations = "#include <stdint.h>\n";
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const unsigned Bits = Width * 8;
    const llvm::APInt Max = llvm::APInt::getAllOnes(Bits);
    const llvm::APInt Values[] = {llvm::APInt(Bits, 0), llvm::APInt(Bits, 1),
                                  Max.lshr(1), Max.lshr(1) + 1, Max};
    for (bool Signed : {false, true}) {
      const auto Type = NdType::makeInt(Width, Signed);
      const auto Unsigned = typeToC(NdType::makeInt(Width, false));
      const auto RecordName =
          "UpdateFields" + std::to_string(Bits) + (Signed ? "S" : "U");
      auto Record = NdType::makeNamedRecord(RecordName, Width * 3);
      Record->FieldDisplayNames = {"before", "value", "after"};
      Record->FieldDisplayOffsets = {0, Width,
                                     static_cast<uint16_t>(Width * 2)};
      Record->FieldDisplayTypes = {Type, Type, Type};
      const auto Pointer = NdType::makePtr(Record);
      Declarations += "typedef struct " + RecordName + " { " + typeToC(Type) +
                      " before, value, after; } " + RecordName + ";\n";
      for (NdOp Op : {NdOp::INT_ADD, NdOp::INT_SUB}) {
        HighFunc Func;
        Func.Name = "update_fields" + std::to_string(Bits) +
                    (Signed ? "_s" : "_u") +
                    (Op == NdOp::INT_ADD ? "_add" : "_sub");
        Func.ReturnType = NdType::makeVoid();
        Func.Params = {{"arg0", Pointer}};
        auto Address = HighExpr::makeBinop(NdOp::INT_ADD, parameter(0, Pointer),
                                           HighExpr::makeConst(Width, 8));
        Address->Type = NdType::makeInt(8, false);
        auto Value = HighExpr::makeBinop(Op, HighExpr::makeLoad(Address, Type),
                                         HighExpr::makeConst(3, Width));
        Value->Type = Type;
        HighStmt Store;
        Store.Kind = StmtKind::Store;
        Store.StoreAddr = Address;
        Store.StoreVal = Value;
        Func.Body.push_back(std::move(Store));
        for (const auto &Input : Values) {
          const auto Expected = Op == NdOp::INT_ADD ? Input + 3 : Input - 3;
          Checks +=
              "    { " + RecordName + " fields = {" + argument(Type, "0x5a") +
              ", " +
              argument(Type, std::to_string(Input.getZExtValue()).c_str()) +
              ", " + argument(Type, "0xa5") + "}; " + Func.Name +
              "(&fields); check_value(\"" + Func.Name + "\", (uint64_t)(" +
              Unsigned + ")fields.value, UINT64_C(" +
              std::to_string(Expected.getZExtValue()) + ")); " +
              "check_value(\"before\", (uint64_t)(" + Unsigned +
              ")fields.before, UINT64_C(0x5a)); " +
              "check_value(\"after\", (uint64_t)(" + Unsigned +
              ")fields.after, UINT64_C(0xa5)); }\n";
        }
        Functions.push_back(std::move(Func));
      }
    }
  }
  const auto Source =
      Declarations + emitFunctions(Functions) + executionHarness(Checks);
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, false, true, Optimization);
}

TEST(HighCIntegerWidths, SignedOverflowPredicatesCompileAndMatchBoundaries) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8, 16}) {
    const unsigned Bits = Width * 8;
    const std::vector<llvm::APInt> Values{
        llvm::APInt(Bits, 0),
        llvm::APInt(Bits, 1),
        llvm::APInt::getSignedMaxValue(Bits),
        llvm::APInt::getSignedMaxValue(Bits) - 1,
        llvm::APInt::getSignedMinValue(Bits),
        llvm::APInt::getSignedMinValue(Bits) + 1,
        llvm::APInt::getAllOnes(Bits)};
    for (bool SignedCarrier : {true, false}) {
      const auto Type = NdType::makeInt(Width, SignedCarrier);
      const auto BitArgument = [&](const llvm::APInt &BitsValue) {
        if (Width <= 8)
          return argument(Type,
                          std::to_string(BitsValue.getZExtValue()).c_str());
        const auto Bits = "(((__uint128_t)UINT64_C(" +
                          std::to_string(BitsValue.lshr(64).getZExtValue()) +
                          ") << 64) | UINT64_C(" +
                          std::to_string(BitsValue.trunc(64).getZExtValue()) +
                          "))";
        return SignedCarrier
                   ? "__builtin_bit_cast(" + typeToC(Type) + ", " + Bits + ")"
                   : Bits;
      };
      for (const auto Op : {NdOp::INT_SOVF, NdOp::INT_SBOR}) {
        HighFunc Func;
        Func.Name = "signed_overflow_" + std::to_string(Bits) +
                    (SignedCarrier ? "_s" : "_u") +
                    (Op == NdOp::INT_SOVF ? "_add" : "_sub");
        Func.ReturnType = NdType::makeInt(1, false);
        Func.Params = {{"arg0", Type}, {"arg1", Type}};
        auto Value =
            HighExpr::makeBinop(Op, parameter(0, Type), parameter(1, Type));
        Value->Type = Func.ReturnType;
        returnValue(Func, Value);
        for (const auto &Left : Values)
          for (const auto &Right : Values) {
            bool Overflow = false;
            [[maybe_unused]] const auto Result =
                Op == NdOp::INT_SOVF ? Left.sadd_ov(Right, Overflow)
                                     : Left.ssub_ov(Right, Overflow);
            appendCheck(Checks, Func.Name,
                        BitArgument(Left) + ", " + BitArgument(Right),
                        Overflow ? "1" : "0");
          }
        Functions.push_back(std::move(Func));
      }
    }
  }
  const auto Source = emitFunctions(Functions);
  EXPECT_EQ(Source.find("_overflow_p"), std::string::npos);
  compileAndExecute(Source + executionHarness(Checks), false);
}

TEST(HighCIntegerWidths, WordShapedConstantsKeepTheirFullWidthValue) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (bool Signed : {false, true})
    for (uint64_t Bits : {UINT64_C(0x7fffffff), UINT64_C(0x80000000),
                          UINT64_C(0xfffffffe), UINT64_C(0xffffffff),
                          UINT64_C(0x100000000), UINT64_MAX - 1, UINT64_MAX}) {
      const auto Type = NdType::makeInt(8, Signed);
      HighFunc F;
      F.Name = std::string("constant_") + (Signed ? "s_" : "u_") +
               std::to_string(Bits);
      F.ReturnType = Type;
      auto Constant = HighExpr::makeConst(Bits, 8);
      Constant->Type = Type;
      returnValue(F, Constant);
      appendCheck(Checks, F.Name, "", std::to_string(Bits).c_str());
      Functions.push_back(F);
      F.Name += "_mask";
      F.Params = {{"arg0", Type}};
      F.Body.clear();
      auto Masked =
          HighExpr::makeBinop(NdOp::INT_AND, parameter(0, Type), Constant);
      Masked->Type = Type;
      returnValue(F, Masked);
      for (uint64_t Input : {UINT64_C(0), UINT64_C(0xffffffff),
                             UINT64_C(0x8000000100000001), UINT64_MAX})
        appendCheck(Checks, F.Name,
                    argument(Type, std::to_string(Input).c_str()),
                    std::to_string(Input & Bits).c_str());
      Functions.push_back(F);
    }
  for (uint16_t Width : {1, 2, 4})
    for (bool Signed : {false, true}) {
      HighFunc F;
      F.Name =
          "narrow_constant_" + std::to_string(Width) + (Signed ? "s" : "u");
      F.ReturnType = NdType::makeInt(8, Signed);
      const uint64_t Bits = (UINT64_C(1) << (Width * 8)) - 1;
      auto Constant = HighExpr::makeConst(Bits, Width);
      Constant->Type = NdType::makeInt(Width, Signed);
      returnValue(F, Constant);
      appendCheck(Checks, F.Name, "",
                  std::to_string(Signed ? UINT64_MAX : Bits).c_str());
      Functions.push_back(F);
    }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), false);
}

TEST(HighCIntegerWidths, NegationWrapsAndNestedNegativeConstantsCompile) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  auto Literal = [](const llvm::APInt &Value) {
    const auto Wide = Value.zextOrTrunc(128);
    return "(((__uint128_t)UINT64_C(" +
           std::to_string(Wide.lshr(64).getZExtValue()) +
           ") << 64) | UINT64_C(" +
           std::to_string(Wide.trunc(64).getZExtValue()) + "))";
  };
  for (uint16_t Width : {1, 2, 4, 8, 16}) {
    const unsigned Bits = Width * 8;
    const auto Max = llvm::APInt::getAllOnes(Bits);
    const llvm::APInt Values[] = {llvm::APInt(Bits, 0), llvm::APInt(Bits, 1),
                                  Max.lshr(1), Max.lshr(1) + 1, Max};
    for (bool Signed : {false, true}) {
      const auto Type = NdType::makeInt(Width, Signed);
      HighFunc Func;
      Func.Name = "neg" + std::to_string(Bits) + (Signed ? "s" : "u");
      Func.ReturnType = Type;
      Func.Params = {{"arg0", Type}};
      auto Value = HighExpr::makeUnary(NdOp::INT_NEG2, parameter(0, Type));
      Value->Type = Type;
      returnValue(Func, Value);
      for (const auto &Input : Values) {
        const auto Expected = (-Input).zextOrTrunc(128);
        const auto Argument = "__builtin_bit_cast(" + typeToC(Type) + ", (" +
                              typeToC(NdType::makeInt(Width, false)) + ")" +
                              Literal(Input) + ")";
        Checks += "    if ((__uint128_t)(" +
                  typeToC(NdType::makeInt(Width, false)) + ")" + Func.Name +
                  "(" + Argument + ") != " + Literal(Expected) +
                  ") ++failures;\n";
      }
      Functions.push_back(std::move(Func));
    }
  }
  HighFunc Constant;
  Constant.Name = "neg_constant";
  Constant.ReturnType = NdType::makeInt(8);
  returnValue(
      Constant,
      HighExpr::makeUnary(NdOp::INT_NEG2, HighExpr::makeConst(UINT64_MAX, 8)));
  Functions.push_back(std::move(Constant));
  Checks += "    if (neg_constant() != 1) ++failures;\n";
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), false,
                    true);
}

TEST(HighCIntegerWidths, ExtensionsFollowOpcodeAndSourceWidthAtRuntime) {
  struct Sample {
    uint16_t Width;
    const char *Input;
    const char *SignExtended;
  };
  // Expected bit patterns are independent constants, not the casts being
  // tested. Include both sides of every sign boundary and all-one values.
  const Sample Samples[] = {{1, "0x00", "0x0000000000000000"},
                            {1, "0x7f", "0x000000000000007f"},
                            {1, "0x80", "0xffffffffffffff80"},
                            {1, "0xff", "0xffffffffffffffff"},
                            {2, "0x0000", "0x0000000000000000"},
                            {2, "0x7fff", "0x0000000000007fff"},
                            {2, "0x8000", "0xffffffffffff8000"},
                            {2, "0xffff", "0xffffffffffffffff"},
                            {4, "0x00000000", "0x0000000000000000"},
                            {4, "0x7fffffff", "0x000000007fffffff"},
                            {4, "0x80000001", "0xffffffff80000001"},
                            {4, "0xffffffff", "0xffffffffffffffff"}};
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4}) {
    for (bool DeclaredSigned : {false, true}) {
      for (bool ExprSigned : {false, true}) {
        for (bool SignExtend : {false, true}) {
          const auto DeclaredType = NdType::makeInt(Width, DeclaredSigned);
          const auto ExprType = NdType::makeInt(Width, ExprSigned);
          HighFunc Func;
          Func.Name = std::string(SignExtend ? "sext" : "zext") +
                      std::to_string(Width * 8) +
                      (DeclaredSigned ? "_decl_s" : "_decl_u") +
                      (ExprSigned ? "_expr_s" : "_expr_u");
          Func.ReturnType = NdType::makeInt(8, SignExtend);
          Func.Params = {{"arg0", DeclaredType}};
          auto Extended =
              HighExpr::makeUnary(SignExtend ? NdOp::INT_SEXT : NdOp::INT_ZEXT,
                                  parameter(0, ExprType));
          Extended->Type = Func.ReturnType;
          returnValue(Func, Extended);
          for (const auto &Sample : Samples)
            if (Sample.Width == Width)
              appendCheck(Checks, Func.Name,
                          argument(DeclaredType, Sample.Input),
                          SignExtend ? Sample.SignExtended : Sample.Input);
          Functions.push_back(std::move(Func));
        }
      }
    }
  }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), false);
}

TEST(HighCIntegerWidths, IntegerUseOfPointerShiftKeepsUnsignedProduct) {
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  const auto Word = NdType::makeInt(8, false);
  std::vector<HighFunc> Functions;
  for (bool Arithmetic : {false, true}) {
    auto &Func = Functions.emplace_back();
    Func.Name = Arithmetic ? "asr_index" : "lsr_index";
    Func.ReturnType = Word;
    Func.Params = {{"arg0", Pointer}, {"arg1", Word}};
    auto Bits =
        HighExpr::makeBinop(Arithmetic ? NdOp::INT_ASHR : NdOp::INT_RIGHT,
                            parameter(0, Pointer), parameter(1, Word));
    // An inferred record pointer can survive in the intermediate type of
    // an array-index calculation, even past the division by element size.
    Bits->Type = Pointer;
    auto Product = HighExpr::makeBinop(
        NdOp::INT_MULT, Bits,
        HighExpr::makeConst(0x5555555555555555ULL, 8,
                            ConstantAddressProvenance::Scalar));
    Product->Type = Pointer;
    returnValue(Func, Product);
    auto &Slice = Functions.emplace_back();
    Slice.Name = Arithmetic ? "asr_low" : "lsr_low";
    Slice.ReturnType = NdType::makeInt(4, false);
    Slice.Params = {{"arg0", Pointer}, {"arg1", Word}};
    auto Low =
        HighExpr::makeBinop(NdOp::SUBBYTES, Bits, HighExpr::makeConst(0, 4));
    Low->Type = Slice.ReturnType;
    returnValue(Slice, Low);
    // A page-index calculation sign-extends a tagged record address,
    // then adds a byte displacement or subtracts the mapping origin.
    // Do not re-create an element-scaled pointer between the operations.
    auto &Offset = Functions.emplace_back();
    Offset.Name = Arithmetic ? "asr_offset" : "lsr_offset";
    Offset.ReturnType = Word;
    auto Record = NdType::makePtr(NdType::makeNamedRecord("opaque_page"));
    Offset.Params = {{"arg0", Record}, {"arg1", Word}};
    auto Shift =
        HighExpr::makeBinop(Arithmetic ? NdOp::INT_ASHR : NdOp::INT_RIGHT,
                            parameter(0, Record), parameter(1, Word));
    Shift->Type = Record;
    auto Delta = HighExpr::makeConst(256, 8);
    auto Result = Arithmetic ? HighExpr::makeBinop(NdOp::INT_SUB, Shift, Delta)
                             : HighExpr::makeBinop(NdOp::INT_ADD, Delta, Shift);
    Result->Type = Word;
    returnValue(Offset, Result);

    // A packed address field is also an integer when compared to a mask
    // result. Cover both operand orders and both equality operators.
    auto &Compare = Functions.emplace_back();
    Compare.Name = Arithmetic ? "asr_ne" : "lsr_eq";
    Compare.ReturnType = NdType::makeInt(4, false);
    Compare.Params = {{"arg0", Pointer}, {"arg1", Word}, {"arg2", Word}};
    auto Field = parameter(2, Word);
    returnValue(Compare,
                Arithmetic
                    ? HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Field, Bits)
                    : HighExpr::makeBinop(NdOp::INT_EQUAL, Bits, Field));
  }
  const std::string Source = emitFunctions(Functions) + R"(
int main(void) {
  const uint64_t values[] = {0, 1, 31, (uint64_t)1 << 63, UINT64_MAX - 32};
  const uint64_t mul = UINT64_C(0x5555555555555555);
  for (unsigned i = 0; i < 5; ++i) {
    uint64_t v = values[i];
    for (unsigned n = 0; n <= 64; ++n) {
      uint64_t logical = n < 64 ? v >> n : 0;
      uint64_t signed_bits = logical;
      if (n && (v >> 63)) signed_bits |= UINT64_MAX << (64 - n);
      if (lsr_index((void *)(uintptr_t)v, n) != logical * mul) return 1;
      if (asr_index((void *)(uintptr_t)v, n) != signed_bits * mul) return 2;
      if (lsr_low((void *)(uintptr_t)v, n) != (uint32_t)logical) return 3;
      if (asr_low((void *)(uintptr_t)v, n) != (uint32_t)signed_bits) return 4;
      if (lsr_offset((void *)(uintptr_t)v, n) != logical + 256) return 5;
      if (asr_offset((void *)(uintptr_t)v, n) != signed_bits - 256) return 6;
      if (!lsr_eq((void *)(uintptr_t)v, n, logical)) return 7;
      if (lsr_eq((void *)(uintptr_t)v, n, logical ^ 1)) return 8;
      if (asr_ne((void *)(uintptr_t)v, n, signed_bits)) return 9;
      if (!asr_ne((void *)(uintptr_t)v, n, signed_bits ^ 1)) return 10;
    }
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(
        Source, true, true, Optimization,
        {"-Werror=pointer-to-int-cast", "-Werror=pointer-integer-compare"});
}

TEST(HighCIntegerWidths, ConcatAndLeftShiftExecuteWithoutSignedShiftUB) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  struct JoinedSample {
    uint16_t HalfWidth;
    const char *High;
    const char *Low;
    const char *Expected;
  };
  const JoinedSample JoinedSamples[] = {
      {2, "0x1122", "0x8001", "0x11228001"},
      {2, "0x8000", "0xffff", "0x8000ffff"},
      {2, "0xffff", "0xffff", "0xffffffff"},
      {4, "0x11223344", "0x80000001", "0x1122334480000001"},
      {4, "0x80000000", "0xffffffff", "0x80000000ffffffff"},
      {4, "0xffffffff", "0xffffffff", "0xffffffffffffffff"}};
  for (uint16_t HalfWidth : {2, 4}) {
    for (bool HighSigned : {false, true}) {
      for (bool LowSigned : {false, true}) {
        auto HighType = NdType::makeInt(HalfWidth, HighSigned);
        auto LowType = NdType::makeInt(HalfWidth, LowSigned);
        HighFunc Func;
        Func.Name = "join" + std::to_string(HalfWidth * 8) +
                    (HighSigned ? "_s" : "_u") + (LowSigned ? "s" : "u");
        Func.ReturnType = NdType::makeInt(8, false);
        Func.Params = {{"arg0", HighType}, {"arg1", LowType}};
        auto Joined = HighExpr::makeBinop(NdOp::CONCAT, parameter(0, HighType),
                                          parameter(1, LowType));
        // A signed HighIR result must not make the internal left shift signed.
        Joined->Type = NdType::makeInt(HalfWidth * 2, true);
        auto Unsigned = std::make_shared<HighExpr>();
        Unsigned->Kind = ExprKind::Cast;
        Unsigned->Type = Unsigned->CastTo =
            NdType::makeInt(HalfWidth * 2, false);
        Unsigned->Operands.push_back(Joined);
        returnValue(Func, Unsigned);
        for (const auto &Sample : JoinedSamples)
          if (Sample.HalfWidth == HalfWidth)
            appendCheck(Checks, Func.Name,
                        argument(HighType, Sample.High) + ", " +
                            argument(LowType, Sample.Low),
                        Sample.Expected);
        Functions.push_back(std::move(Func));
      }
    }
  }

  struct ShiftSample {
    uint16_t Width;
    const char *Input;
    const char *Amount;
    const char *Expected;
  };
  const ShiftSample ShiftSamples[] = {
      {1, "0x80", "0", "0x80"},
      {1, "0x80", "1", "0x00"},
      {1, "0xff", "1", "0xfe"},
      {1, "0x01", "7", "0x80"},
      {2, "0x8000", "0", "0x8000"},
      {2, "0x8000", "1", "0x0000"},
      {2, "0xffff", "1", "0xfffe"},
      {2, "0x0001", "15", "0x8000"},
      {4, "0x80000001", "0", "0x80000001"},
      {4, "0x80000001", "1", "0x00000002"},
      {4, "0xffffffff", "1", "0xfffffffe"},
      {4, "0x00000001", "31", "0x80000000"},
      {8, "0x8000000000000001", "0", "0x8000000000000001"},
      {8, "0x8000000000000001", "1", "0x0000000000000002"},
      {8, "0xffffffffffffffff", "1", "0xfffffffffffffffe"},
      {8, "0x0000000000000001", "63", "0x8000000000000000"}};
  for (uint16_t Width : {1, 2, 4, 8}) {
    for (bool Signed : {false, true}) {
      auto Type = NdType::makeInt(Width, Signed);
      auto ShiftType = NdType::makeInt(4, false);
      HighFunc Func;
      Func.Name = "left" + std::to_string(Width * 8) + (Signed ? "_s" : "_u");
      Func.ReturnType = NdType::makeInt(8, false);
      Func.Params = {{"arg0", Type}, {"arg1", ShiftType}};
      auto Shifted = HighExpr::makeBinop(NdOp::INT_LEFT, parameter(0, Type),
                                         parameter(1, ShiftType));
      auto Unsigned = std::make_shared<HighExpr>();
      Unsigned->Kind = ExprKind::Cast;
      Unsigned->Type = Unsigned->CastTo = NdType::makeInt(Width, false);
      Unsigned->Operands.push_back(Shifted);
      returnValue(Func, Unsigned);
      for (const auto &Sample : ShiftSamples)
        if (Sample.Width == Width)
          appendCheck(Checks, Func.Name,
                      argument(Type, Sample.Input) + ", " + Sample.Amount,
                      Sample.Expected);
      Functions.push_back(std::move(Func));
    }
  }
  for (uint16_t Width : {1, 2}) {
    // Observe the shift inside a comparison, before a return/store cast can
    // hide C's promoted 510/131070 result instead of the narrow 254/65534.
    const auto Type = NdType::makeInt(Width, false);
    HighFunc Func;
    Func.Name =
        "left" + std::to_string(Width * 8) + "_truncates_before_compare";
    Func.ReturnType = NdType::makeInt(4);
    Func.Params = {{"arg0", Type}};
    auto Shifted = HighExpr::makeBinop(NdOp::INT_LEFT, parameter(0, Type),
                                       HighExpr::makeConst(1, 4));
    auto Equal = HighExpr::makeBinop(
        NdOp::INT_EQUAL, Shifted,
        HighExpr::makeConst(Width == 1 ? 0xfe : 0xfffe, Width));
    Equal->Type = Func.ReturnType;
    returnValue(Func, Equal);
    appendCheck(Checks, Func.Name,
                argument(Type, Width == 1 ? "0xff" : "0xffff"), "1");
    Functions.push_back(std::move(Func));
  }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), true);
}

TEST(HighCIntegerWidths, CarryUsesUnsignedOperandWidthAtRuntime) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const uint64_t Max = UINT64_MAX >> (64 - Width * 8);
    const uint64_t Sign = (Max >> 1) + 1;
    struct Sample {
      uint64_t Left;
      uint64_t Right;
      bool Carry;
    };
    const Sample Samples[] = {{0, 0, false},        {Max, 0, false},
                              {Max, 1, true},       {1, Max, true},
                              {Sign - 1, 1, false}, {Sign, Sign, true},
                              {Max, Max, true},     {Sign, 1, false}};
    for (bool LeftSigned : {false, true}) {
      for (bool RightSigned : {false, true}) {
        auto LeftType = NdType::makeInt(Width, LeftSigned);
        auto RightType = NdType::makeInt(Width, RightSigned);
        HighFunc Func;
        Func.Name = "carry" + std::to_string(Width * 8) +
                    (LeftSigned ? "_s" : "_u") + (RightSigned ? "s" : "u");
        Func.ReturnType = NdType::makeInt(1, false);
        Func.Params = {{"arg0", LeftType}, {"arg1", RightType}};
        auto Carry = HighExpr::makeBinop(
            NdOp::INT_CARRY, parameter(0, LeftType), parameter(1, RightType));
        Carry->Type = Func.ReturnType;
        returnValue(Func, Carry);
        for (const auto &Sample : Samples) {
          const auto Left = std::to_string(Sample.Left);
          const auto Right = std::to_string(Sample.Right);
          appendCheck(Checks, Func.Name,
                      argument(LeftType, Left.c_str()) + ", " +
                          argument(RightType, Right.c_str()),
                      Sample.Carry ? "1" : "0");
        }
        Functions.push_back(std::move(Func));
      }
    }
  }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), false);
}

TEST(HighCIntegerWidths, SignedComparisonsFollowOpcodeAtRuntime) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const unsigned Bits = Width * 8;
    const uint64_t Max = UINT64_MAX >> (64 - Bits);
    const uint64_t Values[] = {0, 1, Max >> 1, (Max >> 1) + 1, Max};
    for (bool LeftSigned : {false, true}) {
      for (bool RightSigned : {false, true}) {
        for (NdOp Op : {NdOp::INT_SLESS, NdOp::INT_SLESSEQUAL}) {
          auto LeftType = NdType::makeInt(Width, LeftSigned);
          auto RightType = NdType::makeInt(Width, RightSigned);
          HighFunc Func;
          Func.Name = "signed_cmp" + std::to_string(Bits) +
                      (LeftSigned ? "_s" : "_u") + (RightSigned ? "s" : "u") +
                      (Op == NdOp::INT_SLESS ? "_lt" : "_le");
          Func.ReturnType = NdType::makeInt(1, false);
          Func.Params = {{"arg0", LeftType}, {"arg1", RightType}};
          auto Comparison = HighExpr::makeBinop(Op, parameter(0, LeftType),
                                                parameter(1, RightType));
          Comparison->Type = Func.ReturnType;
          returnValue(Func, Comparison);
          for (uint64_t Left : Values) {
            for (uint64_t Right : Values) {
              const llvm::APInt A(Bits, Left), B(Bits, Right);
              const bool Expected = Op == NdOp::INT_SLESS ? A.slt(B) : A.sle(B);
              appendCheck(
                  Checks, Func.Name,
                  argument(LeftType, std::to_string(Left).c_str()) + ", " +
                      argument(RightType, std::to_string(Right).c_str()),
                  Expected ? "1" : "0");
            }
          }
          Functions.push_back(std::move(Func));
        }
      }
    }
  }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), false);
}

TEST(HighCIntegerWidths, RepeatedSignedDivisionChecksShareBoundsNotOperands) {
  HighFunc F;
  F.Name = "check_both";
  F.ReturnType = NdType::makeVoid();
  F.Params = {{"first", NdType::makeInt(8, true)},
              {"second", NdType::makeInt(8, false)},
              {"divisor", NdType::makeInt(4, true)}};
  for (unsigned I : {0, 1}) {
    HighStmt Guard;
    Guard.Kind = StmtKind::Call;
    auto E = std::make_shared<HighExpr>();
    E->Kind = ExprKind::Call;
    E->IntrinsicId = Intrinsic::X86RequireDivPrecondition;
    E->Operands = {
        parameter(I, F.Params[I].Type), parameter(2, F.Params[2].Type),
        HighExpr::makeConst(static_cast<uint64_t>(X86DivKind::Signed), 1)};
    if (I == 1) {
      auto Value = HighExpr::makeBinop(NdOp::INT_ADD, E->Operands[0],
                                       HighExpr::makeConst(1, 8));
      Value->Type = F.Params[I].Type;
      E->Operands[0] = std::move(Value);
    }
    Guard.CallExpr = std::move(E);
    F.Body.push_back(std::move(Guard));
  }
  const std::string Source = emitFunctions({F});
  const size_t Guard = Source.find("static inline void neverd_check_idiv32(");
  ASSERT_NE(Guard, std::string::npos) << Source;
  const size_t Body = Source.find("void check_both(", Guard);
  ASSERT_NE(Body, std::string::npos) << Source;
  EXPECT_EQ(Source.find("neverd_quotient_limit", Body), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("neverd_check_idiv32(neverd_dividend, neverd_divisor);",
                        Body),
            std::string::npos)
      << Source;
  const std::string Program =
      "static int faults;\n#define __builtin_trap() (++faults)\n" + Source +
      R"c(
static void both(int64_t a, uint64_t b, int32_t d) {
    check_both(a, b - 1, d);
}
int main(void) {
    both(INT32_MAX, INT32_MIN, 1);
    both(INT64_C(4294967295), -UINT64_C(4294967297), 2);
    both(INT32_MIN, INT32_MAX, -2);
    if (faults != 0) return 1;
    both(INT32_MIN, INT32_MAX, -1);
    if (faults != 1) return 2;
    both(INT64_C(4294967296), -UINT64_C(4294967298), 2);
    if (faults != 3) return 3;
    both(INT64_MIN, 0, 0);
    if (faults != 5) return 4;
    both(INT64_MIN, UINT64_C(4611686018427387904), INT32_MIN);
    return faults != 6;
}
)c";
  for (const char *Level : {"-O0", "-O2"})
    compileAndExecute(Program, true, true, Level);
  std::string Windows;
  llvm::raw_string_ostream OS(Windows);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  EXPECT_EQ(Windows.find("neverd_check_idiv32"), std::string::npos) << Windows;
  EXPECT_NE(Windows.find("neverd_divide_error(neverd_divisor);"),
            std::string::npos)
      << Windows;
  F.Body.pop_back();
  const auto Single = emitFunctions({F});
  EXPECT_EQ(Single.find("neverd_check_idiv32"), std::string::npos) << Single;
  EXPECT_NE(Single.find("neverd_quotient_limit"), std::string::npos) << Single;
}

TEST(HighCIntegerWidths, DivisionAndRemainderFollowOpcodeAtRuntime) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const unsigned Bits = Width * 8;
    const uint64_t Max = UINT64_MAX >> (64 - Bits);
    const uint64_t Values[] = {0, 1, Max >> 1, (Max >> 1) + 1, Max};
    for (bool LeftSigned : {false, true}) {
      for (bool RightSigned : {false, true}) {
        for (NdOp Op :
             {NdOp::INT_SDIV, NdOp::INT_SREM, NdOp::INT_DIV, NdOp::INT_REM}) {
          const bool SignedOp = Op == NdOp::INT_SDIV || Op == NdOp::INT_SREM;
          const bool Remainder = Op == NdOp::INT_SREM || Op == NdOp::INT_REM;
          auto LeftType = NdType::makeInt(Width, LeftSigned);
          auto RightType = NdType::makeInt(Width, RightSigned);
          HighFunc Func;
          Func.Name = "divrem" + std::to_string(Bits) +
                      (LeftSigned ? "_s" : "_u") + (RightSigned ? "s" : "u") +
                      (SignedOp ? "_signed" : "_unsigned") +
                      (Remainder ? "_rem" : "_div");
          Func.ReturnType = NdType::makeInt(Width, false);
          Func.Params = {{"arg0", LeftType}, {"arg1", RightType}};
          auto Comparison = HighExpr::makeBinop(Op, parameter(0, LeftType),
                                                parameter(1, RightType));
          Comparison->Type = Func.ReturnType;
          returnValue(Func, Comparison);
          for (uint64_t Left : Values) {
            for (uint64_t Right : Values) {
              const llvm::APInt A(Bits, Left), B(Bits, Right);
              if (B.isZero() || (A.isMinSignedValue() && B.isAllOnes()))
                continue;
              const auto Expected = std::to_string(
                  (SignedOp ? (Remainder ? A.srem(B) : A.sdiv(B))
                            : (Remainder ? A.urem(B) : A.udiv(B)))
                      .getZExtValue());
              appendCheck(
                  Checks, Func.Name,
                  argument(LeftType, std::to_string(Left).c_str()) + ", " +
                      argument(RightType, std::to_string(Right).c_str()),
                  Expected.c_str());
            }
          }
          Functions.push_back(std::move(Func));
        }
      }
    }
  }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), false);
}

TEST(HighCIntegerWidths, RightShiftsFollowOpcodeAndBoundCountsAtRuntime) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    const unsigned Bits = Width * 8;
    const uint64_t Max = UINT64_MAX >> (64 - Bits);
    const uint64_t Values[] = {0, Max >> 1, (Max >> 1) + 1, Max};
    const unsigned Counts[] = {0, 1, Bits - 1, Bits, Bits + 1, 256};
    for (bool Signed : {false, true}) {
      for (bool Arithmetic : {false, true}) {
        for (bool Constant : {false, true}) {
          for (unsigned Count : Counts) {
            auto Type = NdType::makeInt(Width, Signed);
            auto CountType = NdType::makeInt(4, false);
            HighFunc Func;
            Func.Name = std::string(Arithmetic ? "ashr" : "lshr") +
                        std::to_string(Bits) + (Signed ? "_s" : "_u") +
                        (Constant ? "_const" : "_var") + std::to_string(Count);
            Func.ReturnType = NdType::makeInt(Width, false);
            Func.Params = {{"arg0", Type}, {"arg1", CountType}};
            returnValue(Func, HighExpr::makeBinop(
                                  Arithmetic ? NdOp::INT_ASHR : NdOp::INT_RIGHT,
                                  parameter(0, Type),
                                  Constant ? HighExpr::makeConst(Count, 4)
                                           : parameter(1, CountType)));
            for (uint64_t Value : Values) {
              const llvm::APInt Input(Bits, Value);
              const auto Expected =
                  Arithmetic ? Input.ashr(Count < Bits ? Count : Bits - 1)
                             : (Count < Bits ? Input.lshr(Count)
                                             : llvm::APInt(Bits, 0));
              const auto InputText = std::to_string(Value);
              const auto ExpectedText = std::to_string(Expected.getZExtValue());
              appendCheck(Checks, Func.Name,
                          argument(Type, InputText.c_str()) + ", " +
                              std::to_string(Count),
                          ExpectedText.c_str());
            }
            Functions.push_back(std::move(Func));
          }
        }
      }
    }
  }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), true);
}

TEST(HighCIntegerWidths, ArithmeticRightShiftRestoresTypeBeforeComparison) {
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (uint16_t Width : {1, 2, 4, 8}) {
    for (bool Constant : {false, true}) {
      auto Type = NdType::makeInt(Width, false);
      auto CountType = NdType::makeInt(4, false);
      HighFunc Func;
      Func.Name = "ashr_compare" + std::to_string(Width * 8) +
                  (Constant ? "_const" : "_var");
      Func.ReturnType = NdType::makeInt(1, false);
      Func.Params = {{"arg0", Type}, {"arg1", CountType}};
      const uint64_t Sign = UINT64_C(1) << (Width * 8 - 1);
      auto Shifted = HighExpr::makeBinop(NdOp::INT_ASHR, parameter(0, Type),
                                         Constant ? HighExpr::makeConst(1, 4)
                                                  : parameter(1, CountType));
      auto Equal =
          HighExpr::makeBinop(NdOp::INT_EQUAL, Shifted,
                              HighExpr::makeConst(Sign | (Sign >> 1), Width));
      Equal->Type = Func.ReturnType;
      returnValue(Func, Equal);
      const auto Input = std::to_string(Sign);
      appendCheck(Checks, Func.Name, argument(Type, Input.c_str()) + ", 1",
                  "1");
      Functions.push_back(std::move(Func));
    }
  }
  compileAndExecute(emitFunctions(Functions) + executionHarness(Checks), true);
}

TEST(HighCIntegerWidths, AlignmentGuardMasksThePrintedPointerAsAnInteger) {
  HighFunc F;
  F.Name = "checked_pointer";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(4, false);
  // Type recovery declared the stored result as a pointer. The guard
  // still reads the integer view of that register.
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  F.Params = {{"arg0", Pointer}};
  MedVar Local;
  Local.Kind = MedVar::Temp;
  Local.Id = 12;
  Local.Size = 8;
  HighStmt Save;
  Save.Kind = StmtKind::Assign;
  Save.Dst = HighExpr::makeVar(Local, Pointer);
  Save.Val = parameter(0, Pointer);
  Save.KeepsName = true;
  F.Body.push_back(std::move(Save));
  HighStmt Guard;
  Guard.Kind = StmtKind::Call;
  Guard.CallExpr =
      HighExpr::makeCall("require_aligned", 0,
                         {HighExpr::makeVar(Local, NdType::makeInt(8, false)),
                          HighExpr::makeConst(8, 8)});
  Guard.CallExpr->IntrinsicId = Intrinsic::RequireAligned;
  F.Body.push_back(std::move(Guard));
  returnValue(F, HighExpr::makeConst(17, 4));
  const auto Source = emitFunctions({F});
  EXPECT_EQ(Source.find("<immintrin.h>"), std::string::npos) << Source;
  EXPECT_NE(Source.find("__builtin_trap()"), std::string::npos) << Source;
  compileAndExecute(Source + executionHarness(R"(
    _Alignas(8) unsigned char storage[8];
    check_value("aligned", checked_pointer(storage), 17);
)"),
                    false);
}

TEST(HighCIntegerWidths, GuardInsideImageBackingKeepsItsAddressResidue) {
  // Naming a captured import can leave only its alignment precondition.
  // Its address is still part of the backing even without a typed load
  // at the guarded address, whose residue decides the check.
  constexpr va_t Base = 0x140002000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Segment Data;
  Data.Name = ".got";
  Data.VA = Base;
  Data.Data.resize(24);
  Data.Data[15] = 0x80;
  Data.Size = Data.Data.size();
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Symbol Entries;
  Entries.Name = "entries";
  Entries.Addr = Base;
  Entries.Size = Data.Size;
  Image.Symbols.push_back(std::move(Entries));
  Image.Segments.push_back(std::move(Data));
  Import I;
  I.Name = "memcpy";
  I.IATAddr = Base + 16;
  Image.Imports.push_back(std::move(I));

  HighFunc F;
  F.Name = "checked_address";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8, false);
  HighStmt Guard;
  Guard.Kind = StmtKind::Call;
  Guard.CallExpr = HighExpr::makeCall(
      "require_aligned", 0,
      {HighExpr::makeConst(Base + 16, 8,
                           ConstantAddressProvenance::DataAddress),
       HighExpr::makeConst(32, 8)});
  Guard.CallExpr->IntrinsicId = Intrinsic::RequireAligned;
  F.Body.push_back(std::move(Guard));
  returnValue(F, HighExpr::makeConst(Base + 8, 8,
                                     ConstantAddressProvenance::DataAddress));
  const auto Source = emitFunctions({F}, &Image);
  EXPECT_NE(Source.find("_Alignas(32) unsigned char entries[24]"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("entries[16]"), std::string::npos) << Source;
}

TEST(HighCIntegerWidths, ImageNamedDefinitionRequiresItsIntegerOperands) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  const auto Word = NdType::makeInt(4, false);
  HighFunc Callee;
  Callee.Name = "accept_word";
  Callee.Entry = 0x5010;
  Callee.ReturnType = Word;
  Callee.Params = {{"arg0", Word}};
  returnValue(Callee, parameter(0, Word));
  Image.Symbols.push_back({Callee.Name, Callee.Entry, 4, true});

  HighFunc Caller;
  Caller.Name = "invoke";
  Caller.Entry = 0x5000;
  Caller.ReturnType = Word;
  auto Call = HighExpr::makeCall("sub_5010", Callee.Entry, {});
  Call->Type = Word;
  returnValue(Caller, Call);
  for (const char *Name : {"sub_5010", ""}) {
    SCOPED_TRACE(Name);
    Call->CallTarget = Name;
    const auto Missing = emitFunctions({Caller, Callee}, &Image);
    EXPECT_EQ(Missing.find("return accept_word();"), std::string::npos)
        << Missing;
    EXPECT_NE(Missing.find("__builtin_trap()"), std::string::npos) << Missing;
    compileAndExecute(Missing + "\nint main(void) { return 0; }\n",
                      /*CheckShiftUB=*/false);
    Call->Operands.push_back(HighExpr::makeConst(9, 4));
    const auto Given = emitFunctions({Caller, Callee}, &Image);
    EXPECT_EQ(Given.find("__builtin_trap()"), std::string::npos) << Given;
    EXPECT_NE(Given.find("accept_word(9)"), std::string::npos) << Given;
    compileAndExecute(Given + "\nint main(void) { return invoke() != 9; }\n",
                      /*CheckShiftUB=*/false);
    Call->Operands.clear();
  }
  // A different entry with the same symbol spelling does not name the
  // definition that this unit prints.
  Call->CallAddr = 0x5020;
  Call->CallTarget = "sub_5020";
  Image.Symbols.push_back({Callee.Name, Call->CallAddr, 4, true});
  const auto Other = emitFunctions({Caller, Callee}, &Image);
  EXPECT_EQ(Other.find("__builtin_trap()"), std::string::npos) << Other;
  EXPECT_EQ(Other.find("return accept_word();"), std::string::npos) << Other;
}

TEST(HighCIntegerWidths, OverlappingX87ImageStoresUpdateOne80BitValue) {
  constexpr va_t Base = 0x140002000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x140000000;
  Segment Data;
  Data.Name = ".data";
  Data.VA = Base;
  Data.Data = {3, 0, 0, 0, 0, 0, 0, 0, 0x34, 0x12};
  Data.Size = Data.Data.size();
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.Segments.push_back(std::move(Data));

  HighFunc Write;
  Write.Name = "write_x87_image";
  Write.ReturnType = NdType::makeVoid();
  auto Store = [&](va_t Addr, uint64_t Value, uint16_t Size) {
    HighStmt Stmt;
    Stmt.Kind = StmtKind::Store;
    Stmt.StoreAddr = HighExpr::makeConst(Addr, 8);
    Stmt.StoreVal = HighExpr::makeConst(Value, Size);
    Write.Body.push_back(std::move(Stmt));
  };
  Store(Base, UINT64_C(0x8000000000000001), 8);
  Store(Base + 8, 0x7ffe, 2);

  HighFunc Read;
  Read.Name = "read_x87_image";
  Read.ReturnType = NdType::makeInt(10, false);
  returnValue(
      Read, HighExpr::makeLoad(HighExpr::makeConst(Base, 8), Read.ReturnType));

  const std::string Source = emitFunctions({Write, Read}, &Image);
  EXPECT_NE(Source.find("unsigned char g_140002000_bytes[10]"),
            std::string::npos)
      << Source;
  const std::string Checks = R"(
    check_value("initial significand", (uint64_t)read_x87_image(), 3);
    check_value("initial exponent", (uint64_t)(read_x87_image() >> 64), 0x1234);
    write_x87_image();
    check_value("written significand", (uint64_t)read_x87_image(),
                UINT64_C(0x8000000000000001));
    check_value("written exponent", (uint64_t)(read_x87_image() >> 64),
                0x7ffe);
)";
  compileAndExecute(Source + executionHarness(Checks), false);
}

TEST(HighCIntegerWidths, SegmentedOffsetsDoNotAliasOverlappingImageBacking) {
  constexpr va_t Base = 0x140002000;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = 0x140000000;
  Segment Data;
  Data.Name = ".data";
  Data.VA = Base;
  Data.Data = {3, 0, 0, 0, 0, 0, 0, 0, 0x34, 0x12};
  Data.Size = Data.Data.size();
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.Segments.push_back(std::move(Data));

  HighFunc DefaultStore;
  DefaultStore.Name = "write_image_backing";
  DefaultStore.ReturnType = NdType::makeVoid();
  for (const auto [Offset, Size] :
       {std::pair<uint64_t, uint16_t>{0, 8}, {8, 2}}) {
    HighStmt Store;
    Store.Kind = StmtKind::Store;
    Store.StoreAddr = HighExpr::makeConst(Base + Offset, 8);
    Store.StoreVal = HighExpr::makeConst(1, Size);
    DefaultStore.Body.push_back(std::move(Store));
  }
  HighFunc DefaultRead;
  DefaultRead.Name = "read_image_backing";
  DefaultRead.ReturnType = NdType::makeInt(10, false);
  returnValue(DefaultRead, HighExpr::makeLoad(HighExpr::makeConst(Base, 8),
                                              DefaultRead.ReturnType));

  const auto U64 = NdType::makeInt(8, false);
  HighFunc SegmentedRead;
  SegmentedRead.Name = "read_gs_coincident";
  SegmentedRead.ReturnType = U64;
  returnValue(SegmentedRead, HighExpr::makeLoad(HighExpr::makeConst(Base, 8),
                                                U64, NdMemoryOrdering::None,
                                                NdMemoryAddressSpace::X86GS));

  HighFunc CompoundRead;
  CompoundRead.Name = "read_gs_compound";
  CompoundRead.ReturnType = U64;
  CompoundRead.Params = {{"arg0", U64}};
  returnValue(CompoundRead,
              HighExpr::makeLoad(
                  HighExpr::makeBinop(NdOp::INT_ADD, parameter(0, U64),
                                      HighExpr::makeConst(Base, 8)),
                  U64, NdMemoryOrdering::None, NdMemoryAddressSpace::X86GS));

  // The same constant is a flat address inside the load, but a numeric
  // scale in the enclosing segmented offset.
  HighFunc NestedRead;
  NestedRead.Name = "read_gs_scaled_from_image";
  NestedRead.ReturnType = U64;
  auto Address = HighExpr::makeConst(Base, 8);
  returnValue(
      NestedRead,
      HighExpr::makeLoad(
          HighExpr::makeBinop(NdOp::INT_MULT, HighExpr::makeLoad(Address, U64),
                              Address),
          U64, NdMemoryOrdering::None, NdMemoryAddressSpace::X86GS));

  HighFunc SegmentedStore;
  SegmentedStore.Name = "write_gs_coincident";
  SegmentedStore.ReturnType = NdType::makeVoid();
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.StoreAddr = HighExpr::makeConst(Base, 8);
  Store.StoreVal = HighExpr::makeConst(7, 8);
  Store.MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  SegmentedStore.Body.push_back(std::move(Store));

  HighFunc AssignedStore;
  AssignedStore.Name = "assign_gs_coincident";
  AssignedStore.ReturnType = NdType::makeVoid();
  HighStmt Assign;
  Assign.Kind = StmtKind::Assign;
  Assign.Dst =
      HighExpr::makeLoad(HighExpr::makeConst(Base, 8), U64,
                         NdMemoryOrdering::None, NdMemoryAddressSpace::X86GS);
  Assign.Val = HighExpr::makeConst(9, 8);
  AssignedStore.Body.push_back(std::move(Assign));

  HighFunc ExpressionStore;
  ExpressionStore.Name = "expression_gs_coincident";
  ExpressionStore.ReturnType = U64;
  auto StoreExpr = std::make_shared<HighExpr>();
  StoreExpr->Kind = ExprKind::Store;
  StoreExpr->Type = U64;
  StoreExpr->MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  StoreExpr->Operands = {HighExpr::makeConst(Base, 8),
                         HighExpr::makeConst(11, 8)};
  returnValue(ExpressionStore, StoreExpr);

  HighFunc AtomicStore;
  AtomicStore.Name = "atomic_gs_coincident";
  AtomicStore.ReturnType = U64;
  auto Atomic =
      HighExpr::makeBinop(NdOp::ATOMIC_ADD, HighExpr::makeConst(Base, 8),
                          HighExpr::makeConst(1, 8));
  Atomic->Type = U64;
  Atomic->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  Atomic->MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
  returnValue(AtomicStore, Atomic);

  const std::string Source = emitFunctions(
      {DefaultStore, DefaultRead, SegmentedRead, CompoundRead, NestedRead,
       SegmentedStore, AssignedStore, ExpressionStore, AtomicStore},
      &Image);
  EXPECT_NE(Source.find("unsigned char g_140002000_bytes[10]"),
            std::string::npos)
      << Source;
  auto Body = [&](const std::string &Name) {
    const size_t Signature = Source.rfind(Name + "(");
    EXPECT_NE(Signature, std::string::npos) << Source;
    if (Signature == std::string::npos)
      return std::string();
    const size_t Open = Source.find('{', Signature);
    const size_t Close = Source.find("\n}", Open);
    EXPECT_NE(Open, std::string::npos) << Source;
    EXPECT_NE(Close, std::string::npos) << Source;
    if (Open == std::string::npos || Close == std::string::npos)
      return std::string();
    return Source.substr(Open, Close - Open);
  };
  const auto NestedBody = Body(NestedRead.Name);
  EXPECT_NE(NestedBody.find("g_140002000_bytes"), std::string::npos)
      << NestedBody;
  EXPECT_NE(NestedBody.find("0x140002000"), std::string::npos) << NestedBody;
  for (const std::string &Name :
       {"read_gs_coincident", "read_gs_compound", "write_gs_coincident",
        "assign_gs_coincident", "expression_gs_coincident",
        "atomic_gs_coincident"}) {
    const std::string SegmentBody = Body(Name);
    EXPECT_NE(SegmentBody.find("0x140002000"), std::string::npos)
        << Name << "\n"
        << Source;
    EXPECT_EQ(SegmentBody.find("g_140002000_bytes"), std::string::npos)
        << Name << "\n"
        << Source;
  }
  EXPECT_NE(Body("read_gs_coincident").find("%%gs:(%1)"), std::string::npos)
      << Source;
  EXPECT_NE(Body("read_gs_compound").find(" + 0x140002000"), std::string::npos)
      << Source;
  // x86 keeps the decoded LOCK XADD on its segment (X86AtomicRmw.h): an
  // arbitrary address cannot carry __atomic_fetch_add's alignment promise.
  EXPECT_NE(Body("atomic_gs_coincident")
                .find("__asm__ __volatile__(\"lock xaddq %0, %%gs:(%1)\""),
            std::string::npos)
      << Source;
  EXPECT_EQ(Body("atomic_gs_coincident").find("__atomic_fetch_add"),
            std::string::npos)
      << Source;
}

/// Compile \p Source for \p Triple without linking it, so the host need not
/// run the target; returns the compiler's diagnostics when it fails.
static std::optional<std::string> compileForTarget(const std::string &Source,
                                                   llvm::StringRef Triple) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  auto FoundCompiler = llvm::sys::findProgramByName("clang");
  if (!FoundCompiler)
    return std::string("clang is required");
  const std::string Compiler = *FoundCompiler;
#endif
  llvm::SmallString<128> SourcePath, ErrorPath;
  if (llvm::sys::fs::createTemporaryFile("neverd-target", "c", SourcePath) ||
      llvm::sys::fs::createTemporaryFile("neverd-target", "err", ErrorPath))
    return std::string("cannot create temporary files");
  llvm::FileRemover RemoveSource(SourcePath);
  llvm::FileRemover RemoveError(ErrorPath);
  // Target-independent declarations let this syntax check use Clang's
  // freestanding headers without requiring a target C library sysroot.
  llvm::SmallString<128> IncludeDirectory;
  if (llvm::sys::fs::createUniqueDirectory("neverd-target-headers",
                                           IncludeDirectory))
    return std::string("cannot create target headers");
  llvm::FileRemover RemoveDirectory(IncludeDirectory);
  llvm::SmallString<128> StringHeader(IncludeDirectory);
  llvm::sys::path::append(StringHeader, "string.h");
  llvm::FileRemover RemoveHeader(StringHeader);
  {
    std::error_code EC;
    llvm::raw_fd_ostream OS(StringHeader, EC);
    if (EC)
      return EC.message();
    OS << "#include <stddef.h>\n"
          "void *memcpy(void *, const void *, size_t);\n"
          "void *memset(void *, int, size_t);\n";
  }
  {
    std::error_code EC;
    llvm::raw_fd_ostream OS(SourcePath, EC);
    if (EC)
      return EC.message();
    OS << Source;
  }
  const std::string Target = ("--target=" + Triple).str();
  llvm::SmallVector<llvm::StringRef, 8> Arguments{
      Compiler,        "-std=gnu17", Target,           "-ffreestanding",
      "-fsyntax-only", "-I",         IncludeDirectory, SourcePath};
  std::optional<llvm::StringRef> Redirects[] = {std::nullopt, ErrorPath.str(),
                                                ErrorPath.str()};
  if (llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt, Redirects) ==
      0)
    return std::nullopt;
  auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
  return Errors ? (*Errors)->getBuffer().str() : std::string("failed");
}

TEST(HighCIntegerWidths, SegmentOffsetsPreserveIntegerExtensions) {
#if defined(__x86_64__) && defined(__linux__)
  std::vector<HighFunc> Functions;
  std::string Checks = R"(
    uintptr_t saved_gs;
    static volatile uint32_t word = 0x1234abcd;
    if (syscall(SYS_arch_prctl, ARCH_GET_GS, &saved_gs)) return 2;
)";
  const auto U64 = NdType::makeInt(8, false);
  auto Extend = [&](ExprPtr Value, bool Sign) {
    auto E = HighExpr::makeUnary(Sign ? NdOp::INT_SEXT : NdOp::INT_ZEXT,
                                 std::move(Value));
    E->Type = U64;
    return E;
  };
  auto Append = [&](HighFunc F, ExprPtr Offset, const std::string &Arguments,
                    const char *Expected) {
    F.ReturnType = NdType::makeInt(4, false);
    returnValue(F, HighExpr::makeLoad(std::move(Offset), F.ReturnType,
                                      NdMemoryOrdering::None,
                                      NdMemoryAddressSpace::X86GS));
    Checks += "    if (syscall(SYS_arch_prctl, ARCH_SET_GS, (uintptr_t)&word - "
              "UINT64_C(" +
              std::string(Expected) + "))) return 3;\n";
    appendCheck(Checks, F.Name, Arguments, "0x1234abcd");
    Functions.push_back(std::move(F));
  };
  for (uint16_t Bytes : {2, 4})
    for (bool Signed : {false, true})
      for (bool SignExtend : {false, true})
        for (bool Literal : {false, true}) {
          const auto Type = NdType::makeInt(Bytes, Signed);
          HighFunc F;
          F.Name = "segment_" + std::to_string(Bytes) + "_" +
                   std::to_string(Signed) + "_" + std::to_string(SignExtend) +
                   "_" + std::to_string(Literal);
          if (!Literal)
            F.Params = {{"arg0", Type}};
          auto Input =
              Literal
                  ? HighExpr::makeConst(Bytes == 2 ? 0xf234 : 0xf2345678, Bytes,
                                        ConstantAddressProvenance::Scalar)
                  : parameter(0, Type);
          Input->Type = Type;
          const auto Bits = Bytes == 2 ? "0xf234" : "0xf2345678";
          const auto Expected = !SignExtend  ? Bits
                                : Bytes == 2 ? "0xfffffffffffff234"
                                             : "0xfffffffff2345678";
          Append(std::move(F), Extend(Input, SignExtend),
                 Literal ? "" : argument(Type, Bits), Expected);
        }
  // Address-size wrapping precedes widening. The final two cases read low
  // GPR aliases after sign extension or a narrowing integer conversion.
  for (uint16_t Bytes : {2, 4}) {
    HighFunc F;
    F.Name = "wrapped_segment_" + std::to_string(Bytes);
    auto Sum = HighExpr::makeBinop(
        NdOp::INT_ADD,
        HighExpr::makeConst(Bytes == 2 ? 0xfff0 : 0xfffffff0, Bytes,
                            ConstantAddressProvenance::Scalar),
        HighExpr::makeConst(0x30, Bytes, ConstantAddressProvenance::Scalar));
    Sum->Type = NdType::makeInt(Bytes, false);
    Append(std::move(F), Extend(Sum, false), "", "0x20");
  }
  auto Small =
      HighExpr::makeConst(0xf234, 2, ConstantAddressProvenance::Scalar);
  auto Slice = HighExpr::makeBinop(NdOp::SUBBYTES, Extend(Small, true),
                                   HighExpr::makeConst(0, 4));
  Slice->Type = NdType::makeInt(4, false);
  HighFunc Extracted;
  Extracted.Name = "extracted_segment";
  Append(std::move(Extracted), Extend(Slice, false), "", "0xfffff234");
  auto Narrow = std::make_shared<HighExpr>();
  Narrow->Kind = ExprKind::Cast;
  Narrow->Type = NdType::makeInt(2, true);
  Narrow->Operands = {HighExpr::makeConst(0x12345678f234, 8,
                                          ConstantAddressProvenance::Scalar)};
  HighFunc Cast;
  Cast.Name = "narrowed_segment";
  Append(std::move(Cast), Extend(Narrow, true), "", "0xfffffffffffff234");
  Checks +=
      "    if (syscall(SYS_arch_prctl, ARCH_SET_GS, saved_gs)) return 4;\n";
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  BinaryImage Windows;
  Windows.Arch = Arch::X64;
  Windows.Bits = Bitness::Bits64;
  Windows.Format = BinaryFormat::COFF;
  // Exercise both the generic memory helper and the Windows read spelling.
  // A host observer has the real intrinsic's 32-bit offset contract.
  const std::string Observer = R"(
#define _GNU_SOURCE 1
#include <stdint.h>
static uint32_t __readgsdword(uint32_t offset) {
  uint32_t value;
  __asm__ volatile("movl %%gs:(%1), %0" : "=r"(value)
                   : "r"((uintptr_t)offset) : "memory");
  return value;
}
)";
  for (bool Msvc : {false, true}) {
    SCOPED_TRACE(Msvc);
    Source.clear();
    Options.Image = Msvc ? &Windows : nullptr;
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    OS.flush();
    Source += "\n#include <asm/prctl.h>\n#include <sys/syscall.h>\n"
              "#include <unistd.h>\n";
    // A PIE static object has headroom for both positive and negative offsets,
    // independently of the subprocess stack's ASLR position.
    for (const auto *Opt : {"-O0", "-O2"})
      compileAndExecute(Observer + Source + executionHarness(Checks), false,
                        true, Opt, {"-fPIE", "-pie"});
  }
  ASSERT_EQ(Functions.size(), 20u);
  RecordProperty("native_gs_loads", 80);
  RecordProperty("native_executables", 4);
#else
  GTEST_SKIP() << "native GS-base execution requires Linux x86-64";
#endif
}

TEST(HighCIntegerWidths, WindowsSegmentLoadsKeepPointerAndFloatingBits) {
#if defined(__x86_64__) && defined(__linux__)
  BinaryImage Windows;
  Windows.Arch = Arch::X64;
  Windows.Bits = Bitness::Bits64;
  Windows.Format = BinaryFormat::COFF;
  std::vector<HighFunc> Functions;
  const auto U64 = NdType::makeInt(8, false);
  const std::array<TypeRef, 3> Types = {NdType::makePtr(NdType::makeVoid()),
                                        NdType::makeFloat(4),
                                        NdType::makeFloat(8)};
  for (unsigned I = 0; I < Types.size(); ++I) {
    HighFunc F;
    F.Name = "read_segment_type_" + std::to_string(I);
    F.Params = {{"arg0", U64}};
    F.ReturnType = Types[I];
    returnValue(F, HighExpr::makeLoad(parameter(0, U64), F.ReturnType,
                                      NdMemoryOrdering::None,
                                      NdMemoryAddressSpace::X86GS));
    Functions.push_back(std::move(F));
  }
  const std::string Source = emitFunctions(Functions, &Windows);
  const std::string Harness = R"(
#include <asm/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>
int main(void) {
  static const uint64_t bits[] = {0x1234567889abcdef, 0x40500000,
                                 0x400a000000000000};
  uintptr_t saved_gs;
  int failed = 0;
  if (syscall(SYS_arch_prctl, ARCH_GET_GS, &saved_gs)) return 2;
  if (syscall(SYS_arch_prctl, ARCH_SET_GS,
              (uintptr_t)bits - UINT64_C(0x100000000))) return 3;
  failed |= (uintptr_t)read_segment_type_0(UINT64_C(0x100000000)) != bits[0];
  failed |= read_segment_type_1(UINT64_C(0x100000008)) != 3.25f;
  failed |= read_segment_type_2(UINT64_C(0x100000010)) != 3.25;
  if (syscall(SYS_arch_prctl, ARCH_SET_GS, saved_gs)) return 4;
  return failed;
}
)";
  for (const auto *Opt : {"-O0", "-O2"})
    compileAndExecute("#define _GNU_SOURCE 1\n" + Source + Harness, false, true,
                      Opt, {"-fPIE", "-pie"});
#else
  GTEST_SKIP() << "native GS-base execution requires Linux x86-64";
#endif
}

TEST(HighCIntegerWidths, A32BitTargetSpellsA128BitIntegerAsBitInt) {
  // Four ARM32 registers moved as one 16-byte value: C has no __int128 on a
  // target with 32-bit pointers, but _BitInt(128) holds the same bits.
  auto Param = [] {
    MedVar V;
    V.Kind = MedVar::Param;
    V.Id = 0;
    V.Size = 4;
    V.TheArch = Arch::ARM;
    return HighExpr::makeVar(V, NdType::makeInt(4, false));
  };
  MedVar Wide;
  Wide.Kind = MedVar::Temp;
  Wide.Id = 1;
  Wide.Size = 16;
  Wide.TheArch = Arch::ARM;
  auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Param());
  Extended->Type = NdType::makeInt(16, false);
  auto Shifted = HighExpr::makeBinop(
      NdOp::INT_LEFT, HighExpr::makeVar(Wide, NdType::makeInt(16, false)),
      HighExpr::makeConst(96, 4));
  Shifted->Type = NdType::makeInt(16, false);
  auto Top =
      HighExpr::makeBinop(NdOp::SUBBYTES, Shifted, HighExpr::makeConst(12, 4));
  Top->Type = NdType::makeInt(4, false);
  HighFunc Func;
  Func.Name = "top_word";
  Func.ReturnType = NdType::makeInt(4, false);
  Func.Params = {{"arg0", NdType::makeInt(4, false)}};
  HighStmt Define;
  Define.Kind = StmtKind::Assign;
  Define.Dst = HighExpr::makeVar(Wide, NdType::makeInt(16, false));
  Define.Val = Extended;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = Top;
  Func.Body = {std::move(Define), std::move(Return)};
  for (const Arch Target :
       {Arch::X86, Arch::ARM, Arch::MIPS32, Arch::MIPS32EL, Arch::X64,
        Arch::AArch64, Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32,
        Arch::MIPS64N32EL}) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = Target;
    ASSERT_TRUE(HighCEmitter().emit({Func}, OS, Options));
    OS.flush();
    const bool Mapped =
        Source.find("#define __int128 _BitInt(128)") != std::string::npos;
    const bool Narrow = Target == Arch::X86 || Target == Arch::ARM ||
                        Target == Arch::MIPS32 || Target == Arch::MIPS32EL;
    EXPECT_EQ(Mapped, Narrow) << getArchName(Target) << Source;
    if (Narrow || isMIPSN32(Target)) {
      const auto Errors =
          compileForTarget(Source, getTriple(Target, BinaryFormat::ELF));
      EXPECT_FALSE(Errors) << *Errors << Source;
    }
  }
}

TEST(HighCIntegerWidths, AnOrderedStoreToAnImageObjectStaysAtomic) {
  // An AArch64 STLR to a global the image names: the release store is the
  // memory helper's, as a load-acquire of the object is; an assignment to
  // the object would order nothing. A plain store stays an assignment.
  constexpr va_t Base = 0x2000;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Segment Data;
  Data.Name = ".data";
  Data.VA = Base;
  Data.Data.assign(4, 0);
  Data.Size = Data.Data.size();
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.Segments.push_back(std::move(Data));
  Image.addSymbol("ready", Base, 4, false);
  const TypeRef Word = NdType::makeInt(4, true);
  MedVar Argument;
  Argument.Kind = MedVar::Param;
  Argument.Id = 0;
  Argument.Size = 4;
  Argument.TheArch = Arch::AArch64;
  const auto Store = [&](const char *Name, NdMemoryOrdering Ordering) {
    HighStmt Write;
    Write.Kind = StmtKind::Store;
    Write.StoreAddr =
        HighExpr::makeConst(Base, 8, ConstantAddressProvenance::DataAddress);
    Write.StoreVal = HighExpr::makeVar(Argument, Word);
    Write.MemoryOrdering = Ordering;
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    HighFunc Func;
    Func.Name = Name;
    Func.ReturnType = NdType::makeVoid();
    Func.Params = {{"arg0", Word}};
    Func.Body = {Write, Return};
    return Func;
  };
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Image;
  ASSERT_TRUE(HighCEmitter().emit({Store("publish", NdMemoryOrdering::Release),
                                   Store("assign", NdMemoryOrdering::None)},
                                  OS, Options));
  OS.flush();
  const auto Body = [&](llvm::StringRef Name) {
    return llvm::StringRef(Source)
        .split(("void " + Name + "(").str())
        .second.split("\n}")
        .first;
  };
  EXPECT_NE(Body("publish").find("neverd_mem_store_release_i32("),
            llvm::StringRef::npos)
      << Source;
  EXPECT_EQ(Body("publish").find("ready = "), llvm::StringRef::npos) << Source;
  EXPECT_NE(Body("assign").find("ready = "), llvm::StringRef::npos) << Source;
  const auto Errors = compileForTarget(Source, "aarch64-linux-gnu");
  EXPECT_FALSE(Errors) << *Errors << Source;
}

TEST(HighCIntegerWidths, ArmBarriersDoNotRequireNeon) {
  HighFunc Func;
  Func.Name = "order_access";
  Func.ReturnType = NdType::makeVoid();
  for (auto Id : {Intrinsic::ArmDmb, Intrinsic::ArmDsb, Intrinsic::ArmIsb}) {
    HighStmt Statement;
    Statement.Kind = StmtKind::Call;
    Statement.CallExpr = HighExpr::makeCall(
        intrinsicCName(Id), 0,
        {HighExpr::makeConst(Id == Intrinsic::ArmDmb ? 0xB : 0xF, 4)});
    Statement.CallExpr->IntrinsicId = Id;
    Statement.CallExpr->Type = Func.ReturnType;
    Func.Body.push_back(Statement);
  }
  CEmitterOptions Options;
  Options.TheArch = Arch::ARM;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Func}, OS, Options));
  EXPECT_NE(
      Source.find("#if defined(__ARM_NEON)\n#include <arm_neon.h>\n#endif"),
      std::string::npos)
      << Source;
  for (const char *Call : {"__dmb(0xB)", "__dsb(0xF)", "__isb(0xF)"})
    EXPECT_NE(Source.find(Call), std::string::npos) << Source;
  for (const char *Op : {"dmb", "dsb", "isb"})
    EXPECT_NE(
        Source.find(std::string(Op) + " %0\" :: \"i\"(option) : \"memory\""),
        std::string::npos)
        << Source;
  EXPECT_NE(Source.find("__neverd_arm_load_x(\"ldrex\", ptr)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("__neverd_arm_store_x(\"strex\", value, ptr)"),
            std::string::npos)
      << Source;
  const auto Errors = compileForTarget(Source, "thumbv7m-none-eabi");
  EXPECT_FALSE(Errors) << *Errors << Source;
}

static void checkSigned128Initializer(Arch Target) {
  // Both native __int128 and its _BitInt spelling must initialize the
  // negative constant without the GNU C bit_cast statement expression.
  constexpr va_t Base = 0x2000;
  BinaryImage Image;
  Image.Arch = Target;
  Image.Bits = Target == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
  Image.Format = BinaryFormat::ELF;
  Segment Data;
  Data.Name = ".rodata";
  Data.VA = Base;
  Data.Data.assign(16, 0x80);
  Data.Size = Data.Data.size();
  Data.Flags = SegmentFlags::Readable;
  Image.Segments.push_back(std::move(Data));
  const TypeRef Wide = NdType::makeInt(16, true);
  auto Load = HighExpr::makeLoad(
      HighExpr::makeConst(Base, Image.getPointerSize(),
                          ConstantAddressProvenance::DataAddress),
      Wide);
  auto Low =
      HighExpr::makeBinop(NdOp::SUBBYTES, Load, HighExpr::makeConst(0, 4));
  Low->Type = NdType::makeInt(4, false);
  HighFunc Func;
  Func.Name = "low_word";
  Func.ReturnType = NdType::makeInt(4, false);
  returnValue(Func, Low);
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Target;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Image;
  ASSERT_TRUE(HighCEmitter().emit({Func}, OS, Options));
  OS.flush();
  EXPECT_EQ(Source.find("__builtin_bit_cast(__int128"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("0x8080808080808080ull << 64 | 0x8080808080808080ull"),
            std::string::npos)
      << Source;
  const auto Errors =
      compileForTarget(Source, getTriple(Target, BinaryFormat::ELF));
  EXPECT_FALSE(Errors) << *Errors << Source;
}

TEST(HighCIntegerWidths, A32BitTargetInitializesASigned128BitObject) {
  checkSigned128Initializer(Arch::X86);
}

TEST(HighCIntegerWidths, A64BitTargetInitializesASigned128BitObject) {
  checkSigned128Initializer(Arch::X64);
}

TEST(HighCIntegerWidths, DiscardedX87ConstantStillStoresTenBytes) {
  auto Value = HighExpr::makeCall(
      "neverd_x87_load_constant", 0,
      {HighExpr::makeConst(6, 1), HighExpr::makeConst(0x37f, 2)});
  Value->IntrinsicId = Intrinsic::X87LoadConstant;
  Value->Type = NdType::makeInt(10, false);
  HighFunc Func;
  Func.Name = "discard";
  Func.ReturnType = NdType::makeVoid();
  HighStmt Statement;
  Statement.Kind = StmtKind::ExprStmt;
  Statement.Val = Value;
  Func.Body = {Statement};
  const auto Source = emitFunctions({Func});
  EXPECT_NE(Source.find("unsigned char x87_constant[10]"), std::string::npos)
      << Source;
  EXPECT_NE(Source.find("fldcw"), std::string::npos) << Source;
  EXPECT_NE(Source.find("fldz"), std::string::npos) << Source;
  EXPECT_NE(Source.find("fstpt"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("_BitInt(80)"), std::string::npos) << Source;
  const auto Errors = compileForTarget(Source, "x86_64-linux-gnu");
  EXPECT_FALSE(Errors) << *Errors << Source;

  Func.Body.clear();
  Func.ReturnType = Value->Type;
  returnValue(Func, Value);
  const auto Live = emitFunctions({Func});
  EXPECT_NE(Live.find("unsigned _BitInt(80) x87_constant"), std::string::npos)
      << Live;
}

TEST(HighCIntegerWidths, WindowsX64SyscallUsesTheServiceConvention) {
  // return (uint64_t)syscall(0x55, 1, 2, 3, 4) under the NT convention: the
  // helper runs SYSCALL with the service number in RAX and the arguments in
  // R10, RDX, R8 and R9, and only a Windows x86-64 target may compile it.
  HighFunc Func;
  Func.Name = "nt_service";
  Func.ReturnType = NdType::makeInt(8, false);
  auto Call = HighExpr::makeCall(
      "neverd_x64_windows_syscall", 0,
      {HighExpr::makeConst(0x55, 8), HighExpr::makeConst(1, 8),
       HighExpr::makeConst(2, 8), HighExpr::makeConst(3, 8),
       HighExpr::makeConst(4, 8)});
  Call->IntrinsicId = Intrinsic::X64WindowsSyscall;
  Call->Type = NdType::makeInt(48, false);
  auto Status =
      HighExpr::makeBinop(NdOp::SUBBYTES, Call, HighExpr::makeConst(0, 8));
  Status->Type = NdType::makeInt(8, false);
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = Status;
  Func.Body.push_back(std::move(Return));

  const std::string Source = emitFunctions({Func});
  EXPECT_NE(Source.find("#if !defined(_WIN64) || !defined(__x86_64__)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("unsigned _BitInt(384) neverd_x64_windows_syscall("),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("register uint64_t r10 __asm__(\"r10\") = arg1;"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("neverd_x64_windows_syscall(0x55, 1, 2, 3, 4)"),
            std::string::npos)
      << Source;
  const auto Windows = compileForTarget(Source, "x86_64-pc-windows-msvc");
  EXPECT_FALSE(Windows) << *Windows << Source;
  const auto Linux = compileForTarget(Source, "x86_64-unknown-linux-gnu");
  ASSERT_TRUE(Linux) << Source;
  EXPECT_NE(Linux->find("requires Windows x86-64"), std::string::npos)
      << *Linux;
}

TEST(HighCIntegerWidths, LinuxX64ExitOmitsUnusedUnknownRegisterInputs) {
  const auto U64 = NdType::makeInt(8, false);
  auto UnknownRegister = [&](int Id) {
    MedVar Register;
    Register.Kind = MedVar::Reg;
    Register.Id = Id;
    Register.Size = 8;
    Register.TheArch = Arch::X64;
    return HighExpr::makeVar(Register, U64);
  };
  auto Pair = [&](int LowId, int HighId) {
    auto Value = HighExpr::makeBinop(NdOp::CONCAT, UnknownRegister(HighId),
                                     UnknownRegister(LowId));
    Value->Type = NdType::makeInt(16, false);
    return Value;
  };
  auto MakeCall = [&](uint64_t Number, const std::string &Name) {
    HighFunc Func;
    Func.Name = Name;
    Func.ReturnType = NdType::makeVoid();
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall("neverd_x64_syscall", 0,
                                       {HighExpr::makeConst(Number, 8),
                                        HighExpr::makeConst(0, 8), Pair(6, 2),
                                        Pair(10, 8), UnknownRegister(9)});
    Call.CallExpr->IntrinsicId = Intrinsic::X64Syscall;
    Call.CallExpr->Type = NdType::makeInt(16, false);
    Func.Body.push_back(std::move(Call));
    return Func;
  };

  // 0x5AB is a number no kernel assigns, whose arity the table does not
  // list: its call keeps every register input.
  const std::string Source = emitFunctions(
      {MakeCall(60, "call_exit"), MakeCall(231, "call_exit_group"),
       MakeCall(39, "call_getpid"), MakeCall(0x5AB, "call_unlisted")});
  EXPECT_NE(Source.find("neverd_x64_syscall(0x3C, 0, 0, 0, 0)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("neverd_x64_syscall(0xE7, 0, 0, 0, 0)"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("neverd_x64_syscall(0x27, 0, 0, 0, 0)"),
            std::string::npos)
      << Source;
  const size_t Unlisted = Source.find("call_unlisted(");
  ASSERT_NE(Unlisted, std::string::npos) << Source;
  EXPECT_NE(Source.find("__builtin_trap()", Unlisted), std::string::npos)
      << Source;
#if defined(__x86_64__) && defined(__linux__)
  compileAndExecute(Source + "int main(void) { call_exit(); return 99; }\n",
                    false);
  compileAndExecute(
      Source + "int main(void) { call_exit_group(); return 99; }\n", false);
#endif
}

TEST(HighCIntegerWidths, LargeSignedLiteralsCompileWithTheirDeclaredWidths) {
  struct Literal {
    const char *Name;
    unsigned Width;
    bool Signed;
    uint64_t Bits;
    const char *Expected;
  };
  const Literal Literals[] = {
      {"literal_s8", 1, true, UINT64_C(0xffffffffffffff91),
       "0xffffffffffffff91"},
      {"literal_s16", 2, true, UINT64_C(0xffffffffffff8123),
       "0xffffffffffff8123"},
      {"literal_s32", 4, true, UINT64_C(0x81234567), "0xffffffff81234567"},
      {"literal_extended_s32", 4, true, UINT64_C(0xffffffff81234567),
       "0xffffffff81234567"},
      {"literal_s64", 8, true, UINT64_C(0x8123456789abcdef),
       "0x8123456789abcdef"},
      {"literal_min64", 8, true, UINT64_C(0x8000000000000000),
       "0x8000000000000000"},
      {"literal_u8", 1, false, UINT64_C(0xffffffffffffff91), "0x91"},
      {"literal_u16", 2, false, UINT64_C(0xffffffffffff8123), "0x8123"},
      {"literal_u32", 4, false, UINT64_C(0xffffffff81234567), "0x81234567"},
      {"literal_u64", 8, false, UINT64_C(0x8123456789abcdef),
       "0x8123456789abcdef"},
  };
  std::vector<HighFunc> Functions;
  std::string Checks;
  for (const Literal &L : Literals) {
    HighFunc Function;
    Function.Name = L.Name;
    Function.ReturnType = NdType::makeInt(L.Width, L.Signed);
    auto Value = HighExpr::makeConst(L.Bits, L.Width);
    Value->Type = Function.ReturnType;
    returnValue(Function, Value);
    appendCheck(Checks, L.Name, "", L.Expected);
    Functions.push_back(std::move(Function));
  }
  const std::string Source =
      "#pragma clang diagnostic error \"-Wconstant-conversion\"\n" +
      emitFunctions(Functions) + executionHarness(Checks);
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, false, true, Optimization);
}

TEST(HighCIntegerWidths, MixedLogicalOperatorsGroupValuesAndBranchConditions) {
  const auto Word = NdType::makeInt(4, false);
  const auto Mixed = [&](NdOp Outer, NdOp Inner) {
    return HighExpr::makeBinop(
        Outer, parameter(0, Word),
        HighExpr::makeBinop(Inner, parameter(1, Word), parameter(2, Word)));
  };
  std::vector<HighFunc> Functions;
  for (bool Invert : {false, true}) {
    HighFunc Func;
    Func.Name = Invert ? "inverted_condition" : "direct_condition";
    Func.Params = {{"arg0", Word}, {"arg1", Word}, {"arg2", Word}};
    Func.ReturnType = Word;
    HighStmt Branch;
    Branch.Kind = Invert ? StmtKind::IfElse : StmtKind::If;
    Branch.Cond = Invert ? Mixed(NdOp::BOOL_AND, NdOp::BOOL_OR)
                         : Mixed(NdOp::BOOL_OR, NdOp::BOOL_AND);
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = Mixed(NdOp::BOOL_OR, NdOp::BOOL_AND);
    (Invert ? Branch.ElseBody : Branch.Body).push_back(std::move(Return));
    Func.Body.push_back(std::move(Branch));
    returnValue(Func, HighExpr::makeConst(2, Word->Size));
    Functions.push_back(std::move(Func));
  }
  source_call_execution_test::checkSyntax(emitFunctions(Functions),
                                          {"-Werror=logical-op-parentheses"});
}

TEST(HighCIntegerWidths, BooleanXorTestsBothMaskedOperandsForNonzero) {
  const auto Word = NdType::makeInt(4, false);
  HighFunc Func;
  Func.Name = "masked_xor";
  Func.Params = {{"arg0", Word}, {"arg1", Word}};
  Func.ReturnType = Word;
  auto Masked = [&](unsigned Id, uint32_t Mask) {
    return HighExpr::makeBinop(
        NdOp::INT_AND, parameter(Id, Word),
        HighExpr::makeConst(Mask, Word->Size,
                            ConstantAddressProvenance::Scalar));
  };
  returnValue(Func, HighExpr::makeBinop(NdOp::BOOL_XOR, Masked(0, 0x80),
                                        Masked(1, 0x20)));
  const std::string Source = emitFunctions({Func});
  // Let the C compiler evaluate the emitted return expression on all four
  // truth combinations, including inputs with only an unrelated low bit.
  const auto Expr =
      llvm::StringRef(Source).rsplit("return ").second.split(';').first;
  ASSERT_FALSE(Expr.empty()) << Source;
  source_call_execution_test::checkSyntax(
      Source + "\n#define MASKED_XOR(arg0, arg1) (" + Expr.str() + ")\n" +
          R"(
_Static_assert(MASKED_XOR(1, 1) == 0, "unselected bits");
_Static_assert(MASKED_XOR(0x80, 0) == 1, "left mask");
_Static_assert(MASKED_XOR(0, 0x20) == 1, "right mask");
_Static_assert(MASKED_XOR(0x80, 0x20) == 0, "both masks");
)",
      {"-Werror=parentheses"});
}

TEST(HighCIntegerWidths, SelectReadsTheConditionWidthAndConvertsTheResult) {
  const auto Byte = NdType::makeInt(1, false), I8 = NdType::makeInt(1, true);
  const auto Word = NdType::makeInt(4, false), I32 = NdType::makeInt(4, true);
  const auto Float = NdType::makeFloat(4);
  const auto Low = parameter(0, Byte);
  auto Constant = [&](uint32_t Bits) {
    return HighExpr::makeConst(Bits, Word->Size,
                               ConstantAddressProvenance::Scalar);
  };
  auto Check = [&](const char *Name, ExprPtr Value, TypeRef Return,
                   const char *Assertion) {
    SCOPED_TRACE(Name);
    HighFunc Func;
    Func.Name = Name;
    Func.Params = {{"arg0", Word}, {"arg1", Word}};
    Func.ReturnType = Return;
    returnValue(Func, std::move(Value));
    const std::string Source = emitFunctions({Func});
    const auto Expr =
        llvm::StringRef(Source).rsplit("return ").second.split(';').first;
    ASSERT_FALSE(Expr.empty()) << Source;
    source_call_execution_test::checkSyntax(
        Source + "\n#define RESULT(arg0, arg1) ((" + typeToC(Return) + ")(" +
            Expr.str() + "))\n_Static_assert(" + Assertion + ", \"" + Name +
            "\");\n",
        {"-Werror=constant-conversion", "-Werror=parentheses"});
  };
  auto Choice = [&](ExprPtr Condition) {
    return selectValue(std::move(Condition), Constant(11), Constant(22), Word);
  };
  Check("integer_choice", Choice(Low), Word,
        "RESULT(256u, 0) == 22 && RESULT(257u, 0) == 11");
  Check("halfword_choice", Choice(parameter(0, NdType::makeInt(2, false))),
        Word, "RESULT(0x10000u, 0) == 22 && RESULT(256u, 0) == 11");
  Check("full_width_choice", Choice(parameter(0, Word)), Word,
        "RESULT(256u, 0) == 11 && RESULT(0u, 0) == 22");
  const auto One = Constant(0x3f800000), Two = Constant(0x40000000);
  const char *FloatChoices =
      "RESULT(256u, 0) == 2.0f && RESULT(257u, 0) == 1.0f";
  Check("float_choice",
        selectValue(Low, HighExpr::makeBitCast(One, Float),
                    HighExpr::makeBitCast(Two, Float), Float),
        Float, FloatChoices);
  Check("float_bits_choice",
        HighExpr::makeBitCast(selectValue(Low, One, Two, Word), Float), Float,
        FloatChoices);
  auto Logic = [&](NdOp Op) {
    return HighExpr::makeBinop(Op, Low, parameter(1, Byte));
  };
  Check("xor_choice", Choice(Logic(NdOp::BOOL_XOR)), Word,
        "RESULT(256u, 1u) == 11 && RESULT(1u, 257u) == 22");
  Check("byte_conjunction", Logic(NdOp::BOOL_AND), Word,
        "RESULT(256u, 1u) == 0 && RESULT(257u, 2u) == 1");
  Check("byte_disjunction", Logic(NdOp::BOOL_OR), Word,
        "RESULT(256u, 256u) == 0 && RESULT(0u, 257u) == 1");
  Check("selected_signed_byte",
        selectValue(parameter(0, Word), Constant(0xff), parameter(1, I32), I32),
        I8, "RESULT(1u, 0) == -1 && RESULT(0u, 0x180u) == -128");
}

TEST(HighCIntegerWidths, NarrowSelectKeepsTheOperandSizeOfOverflowBuiltins) {
  const auto Word = NdType::makeInt(4, false);
  for (unsigned Width : {1u, 2u}) {
    const auto Type = NdType::makeInt(Width, false);
    const auto One = HighExpr::makeConst(1, Width);
    auto Choice =
        selectValue(parameter(0, Word), parameter(1, Type), One, Type);
    HighFunc Func;
    Func.Name = Width == 1 ? "selected_byte_overflow" : "selected_word_borrow";
    Func.Params = {{"arg0", Word}, {"arg1", Type}};
    Func.ReturnType = Word;
    returnValue(
        Func, HighExpr::makeBinop(Width == 1 ? NdOp::INT_SOVF : NdOp::INT_SBOR,
                                  Choice, One));
    source_call_execution_test::checkSyntax(emitFunctions({Func}));
  }
}

TEST(HighCIntegerWidths, SEHFilterSelectReadsOnlyItsConditionByte) {
  const auto Word = NdType::makeInt(4, false);
  HighFunc Func;
  Func.Name = "byte_filter";
  Func.Entry = 0x1000;
  Func.Params = {{"arg0", Word}};
  Func.ReturnType = Word;
  HighStmt Try, Return;
  Try.Kind = StmtKind::SEHTry;
  Try.EHIsReducible = true;
  Try.EHRange = {Func.Entry, Func.Entry + 0x10};
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeConst(0, Word->Size);
  Try.Body.push_back(Return);
  HighEHClause Clause;
  Clause.Kind = HighEHClauseKind::SEHExcept;
  Clause.FilterOrActionVA = 0x2000;
  Clause.HandlerVA = Func.Entry + 0x10;
  Clause.FilterValue = selectValue(parameter(0, NdType::makeInt(1, false)),
                                   HighExpr::makeConst(1, Word->Size),
                                   HighExpr::makeConst(0, Word->Size), Word);
  Try.EHClauses.push_back(Clause);
  Try.EHClauseBodies.push_back({Return});
  Func.Body.push_back(std::move(Try));
  const std::string Source = emitFunctions({Func});
  const auto Filter =
      llvm::StringRef(Source).rsplit("__except (").second.split(") {").first;
  ASSERT_FALSE(Filter.empty()) << Source;
  source_call_execution_test::checkSyntax(
      "#include <stdint.h>\n#define EXCEPTION_EXECUTE_HANDLER 1\n"
      "#define EXCEPTION_CONTINUE_SEARCH 0\n#define FILTER(arg0) (" +
      Filter.str() +
      ")\n_Static_assert(FILTER(256u) == 0 && FILTER(257u) == 1, \"filter "
      "byte\");\n");
}

TEST(HighCIntegerWidths, TruthTestsPreserveTheOperandAndNormalizeValues) {
  const auto Byte = NdType::makeInt(1, false);
  const auto Word = NdType::makeInt(4, false);
  const auto Quad = NdType::makeInt(8, false);
  const auto Wide = NdType::makeInt(16, false);
  const auto Float = NdType::makeFloat(4);
  auto Cast = [](ExprPtr Value, TypeRef Type) {
    auto E = std::make_shared<HighExpr>();
    E->Kind = ExprKind::Cast;
    E->Type = E->CastTo = Type;
    E->Operands = {std::move(Value)};
    return E;
  };
  auto Not = [](ExprPtr Value) {
    return HighExpr::makeUnary(NdOp::BOOL_NOT, std::move(Value));
  };
  auto Check = [&](const char *Name, TypeRef Param, ExprPtr Value,
                   bool InBranch, const char *Assertion) {
    SCOPED_TRACE(Name);
    HighFunc Func;
    Func.Name = Name;
    Func.Params = {{"arg0", Param}};
    Func.ReturnType = Word;
    if (InBranch) {
      HighStmt Branch, One;
      Branch.Kind = StmtKind::If;
      Branch.Cond = Value;
      One.Kind = StmtKind::Return;
      One.RetVal = HighExpr::makeConst(1, Word->Size);
      Branch.Body.push_back(std::move(One));
      Func.Body.push_back(std::move(Branch));
      returnValue(Func, HighExpr::makeConst(0, Word->Size));
    } else {
      returnValue(Func, Value);
    }
    const std::string Source = emitFunctions({Func});
    const llvm::StringRef Text(Source);
    llvm::StringRef Expr;
    if (InBranch) {
      // A short guard can share a line with its return. Use the last
      // parenthesis before that return to keep casts inside the test.
      const auto Head = Text.rsplit("if (").second.split("return ").first;
      Expr = Head.rsplit(')').first;
    } else {
      Expr = Text.rsplit("return ").second.split(';').first;
    }
    ASSERT_FALSE(Expr.empty()) << Source;
    source_call_execution_test::checkSyntax(
        Source + "\n#define RESULT(arg0) (" + Expr.str() +
        ")\n_Static_assert(" + Assertion + ", \"" + Name + "\");\n");
  };
  const auto Low = Cast(parameter(0, Word), Byte);
  const char *LowIsZero = "RESULT(256u) == 1 && RESULT(258u) == 0";
  Check("negate_low_byte", Word, Not(Low), false, LowIsZero);
  Check("negate_byte_parameter_view", Word, Not(parameter(0, Byte)), false,
        LowIsZero);
  Check("double_negation", Word, Not(Not(Low)), false,
        "RESULT(256u) == 0 && RESULT(258u) == 1");
  const auto Nonzero =
      HighExpr::makeBinop(NdOp::INT_NOTEQUAL, parameter(0, Word),
                          HighExpr::makeConst(0, Word->Size));
  Check("negate_false_comparison", Word,
        Not(HighExpr::makeBinop(NdOp::INT_EQUAL, Nonzero,
                                HighExpr::makeConst(0, Byte->Size))),
        false, "RESULT(0u) == 0 && RESULT(2u) == 1");
  Check("branch_on_low_quad", Wide, Cast(parameter(0, Wide), Quad), true,
        "!RESULT(((unsigned __int128)1 << 64)) && RESULT(9u)");
  const auto Bits = HighExpr::makeBitCast(parameter(0, Float), Word);
  Check("branch_on_float_bits", Float, Bits, true,
        "RESULT(-0.0f) && !RESULT(0.0f)");
  Check("negate_float_bits", Float, Not(Bits), false,
        "RESULT(-0.0f) == 0 && RESULT(0.0f) == 1");
  const auto FloatFlag = HighExpr::makeBitCast(Cast(Nonzero, Float), Word);
  Check("negate_bitwise_flag_mask", Word,
        Not(HighExpr::makeBinop(NdOp::INT_AND, FloatFlag, Cast(Nonzero, Word))),
        false, "RESULT(0u) == 1 && RESULT(2u) == 1");
  const auto Below = HighExpr::makeBinop(NdOp::INT_SLESS, parameter(0, Word),
                                         HighExpr::makeConst(0, Word->Size));
  auto ThroughFloat = [&](ExprPtr Flag) {
    return Cast(HighExpr::makeBitCast(Cast(Flag, Word), Float), Word);
  };
  Check("converted_nonnegative", Word,
        HighExpr::makeBinop(NdOp::BOOL_AND, parameter(0, Word),
                            ThroughFloat(Not(Below))),
        true, "!RESULT(2u)");
  Check("converted_negative", Word,
        HighExpr::makeBinop(NdOp::BOOL_AND, parameter(0, Word),
                            Not(ThroughFloat(Below))),
        true, "RESULT(0xffffffffu)");
}

TEST(HighCIntegerWidths, CompoundComparisonsPreserveTheTestedValues) {
  const auto Word = NdType::makeInt(4, false);
  const auto X = parameter(0, Word), Y = parameter(1, Word);
  const auto Zero = HighExpr::makeConst(0, Word->Size);
  auto LowByte = [&](ExprPtr Value) {
    auto Low = HighExpr::makeBinop(NdOp::SUBBYTES, Value, Zero);
    Low->Type = NdType::makeInt(1, false);
    return Low;
  };
  auto Not = [](ExprPtr Value) {
    return HighExpr::makeUnary(NdOp::BOOL_NOT, Value);
  };
  auto NotLessAndDifferent = [&](ExprPtr Left, ExprPtr Right) {
    return Not(HighExpr::makeBinop(
        NdOp::BOOL_AND, HighExpr::makeBinop(NdOp::INT_LESSEQUAL, X, Y),
        HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Left, Right)));
  };
  auto Check = [&](const char *Name, ExprPtr Value, const char *Assertions) {
    SCOPED_TRACE(Name);
    HighFunc Func;
    Func.Name = Name;
    Func.Params = {{"arg0", Word}, {"arg1", Word}};
    Func.ReturnType = Word;
    returnValue(Func, Value);
    const std::string Source = emitFunctions({Func});
    const auto Expr =
        llvm::StringRef(Source).rsplit("return ").second.split(';').first;
    ASSERT_FALSE(Expr.empty()) << Source;
    source_call_execution_test::checkSyntax(Source +
                                            "\n#define RESULT(arg0, arg1) (" +
                                            Expr.str() + ")\n" + Assertions);
  };

  const auto Masked = HighExpr::makeBinop(NdOp::INT_AND, X, Zero);
  Check("masked_pair", NotLessAndDifferent(Masked, Y),
        "_Static_assert(!RESULT(1u, 1u), \"masked equality\");");
  Check("subtracted_pair",
        NotLessAndDifferent(HighExpr::makeBinop(NdOp::INT_SUB, Zero, X), Y),
        "_Static_assert(!RESULT(1u, 1u), \"subtraction order\");");
  Check("low_byte_pair", NotLessAndDifferent(LowByte(X), LowByte(Y)),
        "_Static_assert(RESULT(1u, 257u), \"narrow equality\");");
  Check("matching_pair", NotLessAndDifferent(Y, X),
        "_Static_assert(RESULT(1u, 1u) && !RESULT(1u, 2u) && RESULT(2u, 1u),"
        " \"same values in reversed order\");");

  const auto SignedTest = HighExpr::makeBinop(
      NdOp::BOOL_OR, HighExpr::makeBinop(NdOp::INT_EQUAL, Masked, Zero),
      HighExpr::makeBinop(NdOp::INT_SLESS, X, Zero));
  Check("masked_zero_or_sign", SignedTest,
        "_Static_assert(RESULT(1u, 0u), \"zero test\");");
  Check("negated_zero_or_sign", Not(SignedTest),
        "_Static_assert(!RESULT(1u, 0u), \"inverted zero test\");");
  Check("masked_positive",
        Not(HighExpr::makeBinop(NdOp::INT_SLESSEQUAL, Masked, Zero)),
        "_Static_assert(!RESULT(1u, 0u), \"sign of masked value\");");
}

TEST(HighCIntegerWidths, TwoArmComparisonsKeepSignedOrderAndRepeatReads) {
  const auto Word = NdType::makeInt(4, false);
  const auto X = parameter(0, Word), Y = parameter(1, Word);
  auto BranchSource = [&](const ExprPtr &Left, const ExprPtr &OtherLeft) {
    HighFunc Func;
    Func.Name = "compare_arms";
    Func.Params = {{"arg0", Word}, {"arg1", Word}};
    Func.ReturnType = Word;
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = HighExpr::makeUnary(
        NdOp::BOOL_NOT,
        HighExpr::makeBinop(
            NdOp::BOOL_AND, HighExpr::makeBinop(NdOp::INT_SLESSEQUAL, Left, Y),
            HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Y, OtherLeft)));
    HighStmt One, Zero;
    One.Kind = Zero.Kind = StmtKind::Return;
    One.RetVal = HighExpr::makeConst(1, Word->Size);
    Zero.RetVal = HighExpr::makeConst(0, Word->Size);
    Branch.Body = {One};
    Branch.ElseBody = {Zero};
    Func.Body = {Branch};
    return emitFunctions({Func});
  };
  const std::string Source = BranchSource(X, X);
  const auto [Condition, Arms] =
      llvm::StringRef(Source).rsplit("if (").second.split(") {");
  ASSERT_FALSE(Arms.empty()) << Source;
  const auto Returns = Arms.split("return ").second.split(';');
  const auto OtherReturn =
      Returns.second.split("return ").second.split(';').first;
  ASSERT_FALSE(OtherReturn.empty()) << Source;
  source_call_execution_test::checkSyntax(
      Source + "\n#define RESULT(arg0, arg1) ((" + Condition.str() + ") ? " +
      Returns.first.str() + " : " + OtherReturn.str() + ")\n" +
      "_Static_assert(!RESULT(0x80000000u, 1u) && RESULT(1u, 0x80000000u) &&"
      " RESULT(1u, 1u), \"signed order and arm selection\");");

  auto Call = HighExpr::makeCall("sample", 0x1000, {});
  Call->Type = Word;
  const std::string Calls = BranchSource(Call, Call);
  EXPECT_EQ(
      llvm::StringRef(Calls).rsplit("if (").second.split(") {").first.count(
          "sample("),
      2u)
      << Calls;
  source_call_execution_test::checkSyntax(Calls);
  auto Read = HighExpr::makeLoad(X, Word, NdMemoryOrdering::Acquire);
  const std::string Loads = BranchSource(Read, Read);
  EXPECT_EQ(
      llvm::StringRef(Loads).rsplit("if (").second.split(") {").first.count(
          "neverd_mem_load_acquire_u32("),
      2u)
      << Loads;
  source_call_execution_test::checkSyntax(Loads);
}

TEST(HighCIntegerWidths, BooleanXorAndWideInplaceMasksKeepExactBits) {
  const auto Word = NdType::makeInt(8, false);
  const auto Wide = NdType::makeInt(16, false);
  HighFunc Boolean;
  Boolean.Name = "boolean_xor";
  Boolean.ReturnType = Word;
  Boolean.Params = {{"left", Word}, {"right", Word}};
  returnValue(Boolean, HighExpr::makeBinop(NdOp::BOOL_XOR, parameter(0, Word),
                                           parameter(1, Word)));
  HighFunc Mask;
  Mask.Name = "wide_mask";
  Mask.ReturnType = Wide;
  Mask.Params = {{"low", Word}, {"high", Word}};
  MedVar Local;
  Local.Kind = MedVar::Temp;
  Local.Id = 10;
  Local.Size = 16;
  HighStmt Define;
  Define.Kind = StmtKind::Assign;
  Define.Dst = HighExpr::makeVar(Local, Wide);
  Define.Val =
      HighExpr::makeBinop(NdOp::CONCAT, parameter(1, Word), parameter(0, Word));
  Define.Val->Type = Wide;
  Define.KeepsName = true;
  Mask.Body.push_back(Define);
  Define.Val = HighExpr::makeBinop(
      NdOp::INT_AND, HighExpr::makeVar(Local, Wide),
      HighExpr::makeConst(UINT64_MAX, 16, ConstantAddressProvenance::Scalar));
  Mask.Body.push_back(Define);
  returnValue(Mask, HighExpr::makeVar(Local, Wide));
  const std::string Source = emitFunctions({Boolean, Mask}) + R"(
int main(void) {
  const uint64_t values[] = {0, 1, 2, 4, 255, UINT64_MAX};
  for (unsigned i = 0; i < 6; ++i)
    for (unsigned j = 0; j < 6; ++j) {
      unsigned expected = (values[i] ? 1 : 0) + (values[j] ? 1 : 0);
      if (boolean_xor(values[i], values[j]) != (expected == 1)) return 1;
      if (wide_mask(values[i], values[j]) != values[i]) return 2;
    }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndExecute(Source, true, true, Optimization);
}
} // namespace
