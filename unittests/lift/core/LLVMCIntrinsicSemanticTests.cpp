//===- LLVMCIntrinsicSemanticTests.cpp - Intrinsic C semantics ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../HostCompiler.h"
#include "gtest/gtest.h"

#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/render/LLVMC/LLVMCIntrinsicRender.h"
#include "neverd/backend/llvm/X86/LLVMX86AddressSpaces.h"
#include "neverd/backend/llvm/X86/LLVMX86X87StateAsm.h"
#include "neverd/backend/llvm/X86/X86AtomicRmw.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsX86.h"
#include "llvm/IR/NoFolder.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/ModRef.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <iterator>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace neverd;

std::string emit(llvm::Module &M) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.EmitIncludes = false;
  EXPECT_TRUE(LLVMCEmitter().emit(M, OS, Options));
  return Text;
}

struct StosFixture {
  llvm::LLVMContext Context;
  llvm::Module M{"rep-stos", Context};
  llvm::IRBuilder<> B{Context};
  llvm::Function *Fn;
  llvm::CallInst *Call;

  StosFixture(unsigned Bytes, X86RepStos::Direction Dir,
              llvm::StringRef Name = "fill", bool Live = false,
              bool BadConstraints = false, bool BadTemplate = false) {
    M.setDataLayout("e-p:64:64");
    const char Suffix = Bytes == 1   ? 'b'
                        : Bytes == 2 ? 'w'
                        : Bytes == 4 ? 'l'
                                     : 'q';
    std::string Rep = std::string("rep stos") + Suffix;
    std::string Asm =
        Dir == X86RepStos::Forward ? Rep
        : Dir == X86RepStos::Backward
            ? "std\n\t" + Rep + "\n\tcld"
            : "test $5,$5\n\tje 1f\n\tstd\n\t1:\n\t" + Rep + "\n\tcld";
    if (BadTemplate)
      Asm += "\n\tnop";
    const bool Dynamic = Dir == X86RepStos::Dynamic;
    std::string Constraints = std::string("={di},={cx},0,1,{ax},") +
                              (Dynamic ? "r," : "") +
                              "~{memory},~{dirflag},~{flags}";
    if (BadConstraints)
      Constraints += ",~{flags}";
    auto *Ret =
        llvm::StructType::get(Context, {B.getInt64Ty(), B.getInt64Ty()});
    std::vector<llvm::Type *> Types{B.getInt64Ty(), B.getInt64Ty(),
                                    B.getIntNTy(Bytes * 8)};
    if (Dynamic)
      Types.push_back(B.getInt64Ty());
    Fn = llvm::Function::Create(
        llvm::FunctionType::get(Live ? B.getInt64Ty() : B.getVoidTy(), Types,
                                false),
        llvm::GlobalValue::ExternalLinkage, Name, M);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    auto *IA = llvm::InlineAsm::get(llvm::FunctionType::get(Ret, Types, false),
                                    Asm, Constraints, true);
    llvm::SmallVector<llvm::Value *, 4> Args;
    for (auto &Arg : Fn->args())
      Args.push_back(&Arg);
    Call = B.CreateCall(IA, Args);
    if (Live)
      B.CreateRet(B.CreateExtractValue(Call, 0));
    else
      B.CreateRetVoid();
  }
};

struct MovsFixture {
  llvm::LLVMContext Context;
  llvm::Module M{"rep-movs", Context};
  llvm::IRBuilder<> B{Context};
  llvm::Function *Fn;
  llvm::CallInst *Call;

  MovsFixture(unsigned Bytes, X86RepMovs::Direction Dir,
              llvm::StringRef Name = "copy", bool Live = false,
              bool BadConstraints = false, bool BadTemplate = false) {
    M.setDataLayout("e-p:64:64");
    const char Suffix = Bytes == 1   ? 'b'
                        : Bytes == 2 ? 'w'
                        : Bytes == 4 ? 'l'
                                     : 'q';
    std::string Rep = std::string("rep movs") + Suffix;
    std::string Asm =
        Dir == X86RepMovs::Forward ? Rep
        : Dir == X86RepMovs::Backward
            ? "std\n\t" + Rep + "\n\tcld"
            : "test $6,$6\n\tje 1f\n\tstd\n\t1:\n\t" + Rep + "\n\tcld";
    if (BadTemplate)
      Asm += "\n\tnop";
    const bool Dynamic = Dir == X86RepMovs::Dynamic;
    std::string Constraints = std::string("={si},={di},={cx},0,1,2,") +
                              (Dynamic ? "r," : "") +
                              "~{memory},~{dirflag},~{flags}";
    if (BadConstraints)
      Constraints += ",~{flags}";
    auto *Ret = llvm::StructType::get(
        Context, {B.getInt64Ty(), B.getInt64Ty(), B.getInt64Ty()});
    std::vector<llvm::Type *> Types{B.getInt64Ty(), B.getInt64Ty(),
                                    B.getInt64Ty()};
    if (Dynamic)
      Types.push_back(B.getInt64Ty());
    Fn = llvm::Function::Create(
        llvm::FunctionType::get(Live ? B.getInt64Ty() : B.getVoidTy(), Types,
                                false),
        llvm::GlobalValue::ExternalLinkage, Name, M);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    auto *IA = llvm::InlineAsm::get(llvm::FunctionType::get(Ret, Types, false),
                                    Asm, Constraints, true);
    llvm::SmallVector<llvm::Value *, 4> Args;
    for (auto &Arg : Fn->args())
      Args.push_back(&Arg);
    Call = B.CreateCall(IA, Args);
    if (Live)
      B.CreateRet(B.CreateExtractValue(Call, 0));
    else
      B.CreateRetVoid();
  }
};

// Compile the emitted C itself. It checks both diagnostics and behavior, so a
// renderer that prints a plausible mnemonic but drops the memory effect fails.
void compileAndCheck(const std::string &Source, bool LLVMOnly = false,
                     llvm::ArrayRef<llvm::StringRef> ExpectedIR = {},
                     llvm::StringRef Optimization = "-O1",
                     bool CheckUndefined = false,
                     llvm::StringRef ExtraInput = {},
                     llvm::ArrayRef<llvm::StringRef> ExtraFlags = {},
                     bool LinkMath = false) {
  auto Compiler = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(static_cast<bool>(Compiler)) << "clang is required";
  if (!LLVMOnly) {
    if (const auto Reason = neverd::test::cannotRunC(Source))
      GTEST_SKIP() << *Reason;
  }
  if (Source.find("_BitInt(") != std::string::npos &&
      !neverd::test::compilerHasWideBitInt(*Compiler))
    GTEST_SKIP() << "this Clang lacks the _BitInt width the C spells";
  llvm::SmallString<128> Input, Output, Errors;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-intrinsic", "c", Input));
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-intrinsic", "out", Output));
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-intrinsic", "err", Errors));
  llvm::FileRemover RemoveInput(Input), RemoveOutput(Output),
      RemoveErrors(Errors);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(Input, EC);
    ASSERT_FALSE(EC);
    OS << Source;
  }
  llvm::SmallVector<llvm::StringRef, 16> Args{
      *Compiler,
      "-std=c11",
      Optimization,
      "-Werror=int-conversion",
      "-Werror=incompatible-pointer-types",
      "-Werror=uninitialized",
      Input,
      "-o",
      Output};
  if (!ExtraInput.empty())
    Args.push_back(ExtraInput);
  Args.append(ExtraFlags.begin(), ExtraFlags.end());
  if (LLVMOnly)
    Args.append({"-target", "x86_64-pc-windows-msvc", "-S", "-emit-llvm"});
  else
    neverd::test::appendHostCLinkFlags(Args, LinkMath);
  if (CheckUndefined)
    Args.append({"-fsanitize=undefined", "-fsanitize-trap=undefined"});
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, Errors.str()};
  std::string Error;
  int Status = llvm::sys::ExecuteAndWait(*Compiler, Args, std::nullopt,
                                         Redirects, 30, 0, &Error);
  auto Log = llvm::MemoryBuffer::getFile(Errors);
  ASSERT_EQ(Status, 0) << Error << (Log ? (*Log)->getBuffer().str() : "")
                       << Source;
  if (LLVMOnly) {
    auto IR = llvm::MemoryBuffer::getFile(Output);
    ASSERT_TRUE(static_cast<bool>(IR));
    if (ExpectedIR.empty()) {
      EXPECT_TRUE((*IR)->getBuffer().contains("call ptr @llvm.localaddress()"))
          << (*IR)->getBuffer().str();
    } else {
      for (llvm::StringRef Token : ExpectedIR)
        EXPECT_TRUE((*IR)->getBuffer().contains(Token))
            << (*IR)->getBuffer().str();
      EXPECT_TRUE((*IR)->getBuffer().contains("br i1"))
          << (*IR)->getBuffer().str();
    }
  } else {
    EXPECT_EQ(llvm::sys::ExecuteAndWait(Output, {Output}, std::nullopt, {}, 30,
                                        0, &Error),
              0)
        << Error << Source;
  }
}

TEST(LLVMCIntrinsicSemantics, FloatingMinMaxKeepNaNsAndSignedZeros) {
  llvm::LLVMContext Context;
  llvm::Module Module("floating-min-max", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  const llvm::Intrinsic::ID Operations[] = {
      llvm::Intrinsic::minnum, llvm::Intrinsic::maxnum,
      llvm::Intrinsic::minimum, llvm::Intrinsic::maximum};
  const std::pair<const char *, llvm::Type *> Formats[] = {
      {"half", B.getHalfTy()},
      {"single", B.getFloatTy()},
      {"wide", B.getDoubleTy()}};
  for (const auto &[Prefix, Type] : Formats)
    for (unsigned I = 0; I < std::size(Operations); ++I) {
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(Type, {Type, Type}, false),
          llvm::GlobalValue::ExternalLinkage,
          std::string(Prefix) + std::to_string(I), Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
      B.CreateRet(B.CreateIntrinsic(Operations[I], {Type},
                                    {Fn->getArg(0), Fn->getArg(1)}));
    }
  ASSERT_FALSE(llvm::verifyModule(Module));
  std::string Source = "#include <math.h>\n" + emit(Module);
  EXPECT_EQ(Source.find("llvm_minnum"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("llvm_maximum"), std::string::npos) << Source;
  const auto Compiler = llvm::sys::findProgramByName("clang");
  if (!Compiler || !neverd::test::compilerAccepts(
                       *Compiler, "c",
                       "double f(double a, double b) {\n"
                       "  return __builtin_elementwise_minimum(a, b) +\n"
                       "      __builtin_elementwise_maximum(a, b) +\n"
                       "      __builtin_elementwise_minimumnum(a, b) +\n"
                       "      __builtin_elementwise_maximumnum(a, b);\n}\n",
                       {}))
    GTEST_SKIP() << "this Clang lacks the elementwise builtins the C spells";
  Source += R"c(
static int correct(double a, double b, double got, int kind) {
  const int maximum = kind & 1;
  if (isnan(a) || isnan(b)) {
    if (kind >= 2 || (isnan(a) && isnan(b))) return isnan(got);
    const double expected = isnan(a) ? b : a;
    return got == expected && !!signbit(got) == !!signbit(expected);
  }
  if (a == 0 && b == 0) {
    const int negative = maximum ? (signbit(a) && signbit(b))
                                 : (signbit(a) || signbit(b));
    return got == 0 && !!signbit(got) == negative;
  }
  return got == (maximum ? (a > b ? a : b) : (a < b ? a : b));
}
int main(void) {
  double (*wide[])(double, double) = {wide0, wide1, wide2, wide3};
  float (*single[])(float, float) = {single0, single1, single2, single3};
  _Float16 (*half[])(_Float16, _Float16) = {half0, half1, half2, half3};
  const double values[] = {0.0, -0.0, 1.0, -1.0, INFINITY, -INFINITY,
                           NAN, 0x1p-14, 0x1p-24, -0x1p-24,
                           0x1p-126, 0x1p-149, -0x1p-149};
  for (unsigned i = 0; i < sizeof(values)/sizeof(values[0]); ++i)
    for (unsigned j = 0; j < sizeof(values)/sizeof(values[0]); ++j)
      for (int k = 0; k < 4; ++k) {
        const double a = values[i], b = values[j];
        if (!correct(a, b, wide[k](a, b), k)) return 1;
        if (!correct((float)a, (float)b, single[k](a, b), k)) return 2;
        if (!correct((_Float16)a, (_Float16)b, half[k](a, b), k)) return 3;
      }
  return 0;
}
)c";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Level);
}

TEST(LLVMCIntrinsicSemantics, FusedMultiplyAddKeepsSingleRounding) {
  llvm::LLVMContext Context;
  llvm::Module Module("fused-multiply-add", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  for (bool Single : {false, true}) {
    auto *Type = Single ? B.getFloatTy() : B.getDoubleTy();
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(Type, {Type, Type, Type}, false),
        llvm::GlobalValue::ExternalLinkage, Single ? "fused32" : "fused64",
        Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    B.CreateRet(
        B.CreateIntrinsic(llvm::Intrinsic::fma, {Type},
                          {Fn->getArg(0), Fn->getArg(1), Fn->getArg(2)}));
  }
  ASSERT_FALSE(llvm::verifyModule(Module));
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options));
  EXPECT_NE(Source.find("__builtin_elementwise_fma("), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("llvm_fma"), std::string::npos) << Source;
  // The independent oracle uses math.h; the emitted builtin does not.
  Source += "\n#include <math.h>\n";
  Source += R"(
int main(void) {
  if (fused64(0x1.0000002p0, 0x1.ffffffcp-1, -1.0) != -0x1p-54)
    return 1;
  if (fused32(0x1.0008p0f, 0x1.fffp-1f, -1.0f) != -0x1p-26f)
    return 2;
  if (fused64(0x1.fffffffffffffp1023, 2.0, -0x1.fffffffffffffp1023)
      != 0x1.fffffffffffffp1023)
    return 3;
  if (fused32(0x1.fffffep127f, 2.0f, -0x1.fffffep127f) != 0x1.fffffep127f)
    return 4;
  if (!signbit(fused64(-0.0, 1.0, -0.0)) ||
      !signbit(fused32(-0.0f, 1.0f, -0.0f)))
    return 5;
  if (!isnan(fused64(INFINITY, 0.0, 1.0)) ||
      !isnan(fused32(INFINITY, 0.0f, 1.0f)))
    return 6;
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, false, {}, {},
                    /*LinkMath=*/true);
}

TEST(LLVMCIntrinsicSemantics,
     IntegerAbsPreservesSignedMinimumWithoutCOverflow) {
  llvm::LLVMContext Context;
  llvm::Module Module("integer-abs", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  const auto Producer = Module.getOrInsertFunction(
      "produce_integer", B.getInt64Ty(), B.getInt64Ty());
  std::string Driver;
  for (unsigned Bits : {1U, 7U, 8U, 16U, 32U, 64U})
    for (bool Poison : {false, true}) {
      const std::string Name =
          "abs_" + std::to_string(Bits) + "_" + std::to_string(Poison);
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(B.getInt64Ty(),
                                  {B.getInt64Ty(), B.getPtrTy()}, false),
          llvm::GlobalValue::ExternalLinkage, Name, Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
      auto *Input = B.CreateTruncOrBitCast(
          B.CreateCall(Producer, {Fn->getArg(0)}), B.getIntNTy(Bits));
      auto *Abs = llvm::Intrinsic::getOrInsertDeclaration(
          &Module, llvm::Intrinsic::abs, {Input->getType()});
      auto *Result = B.CreateZExtOrBitCast(
          B.CreateCall(Abs, {Input, B.getInt1(Poison)}), B.getInt64Ty());
      B.CreateStore(Result, Fn->getArg(1));
      B.CreateRet(Result);
      const uint64_t Mask = Bits == 64 ? UINT64_MAX : (UINT64_C(1) << Bits) - 1;
      const uint64_t Sign = UINT64_C(1) << (Bits - 1);
      Driver += "{ const uint64_t mask = UINT64_C(" + std::to_string(Mask) +
                "), sign = UINT64_C(" + std::to_string(Sign) + ");\n";
      Driver += R"(
  const uint64_t inputs[] = {0, 1, 2, UINT64_MAX, sign-1, sign, sign+1};
  for (unsigned i=0; i<sizeof(inputs)/sizeof(inputs[0]); ++i) {
    const uint64_t value = inputs[i] & mask;
)";
      if (Poison)
        Driver += "    if (value == sign) continue;\n";
      Driver += "    uint64_t stored = 0; calls = 0;\n";
      Driver +=
          "    const uint64_t result = " + Name + "(inputs[i], &stored);\n";
      Driver += R"(
    const uint64_t expected = ((value & sign) ? UINT64_C(0)-value : value) & mask;
    if (result != expected || stored != expected || calls != 1) return 1;
  }
}
)";
    }
  ASSERT_FALSE(llvm::verifyModule(Module));
  const std::string Text = emit(Module);
  EXPECT_EQ(Text.find("llvm_abs"), std::string::npos) << Text;
  const std::string Source =
      "#include <stdint.h>\n#include <stdbool.h>\n" + Text +
      "\nstatic volatile unsigned calls;\n"
      "uint64_t produce_integer(uint64_t value) { ++calls; return value; }\n"
      "int main(void) {\n" +
      Driver + "return 0;\n}\n";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, FxSnapshotsRetainLegacyAnd64BitStateEffects) {
#if !defined(__x86_64__) && !defined(_M_X64)
  GTEST_SKIP() << "native x64 snapshot oracle required";
#endif
  llvm::LLVMContext Context;
  llvm::Module Module("fx-snapshots", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  const llvm::Intrinsic::ID IDs[] = {
      llvm::Intrinsic::x86_fxsave, llvm::Intrinsic::x86_fxsave64,
      llvm::Intrinsic::x86_fxrstor, llvm::Intrinsic::x86_fxrstor64};
  const char *Names[] = {"save_legacy", "save_64", "restore_legacy",
                         "restore_64"};
  for (unsigned I = 0; I < 4; ++I) {
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, Names[I], Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(&Module, IDs[I]),
                 {Fn->getArg(0)});
    B.CreateRetVoid();
  }
  ASSERT_FALSE(llvm::verifyModule(Module));
  const std::string Text = emit(Module);
  EXPECT_EQ(Text.find("llvm_x86_fx"), std::string::npos);
  const std::string Source =
      "#include <stdint.h>\n#include <string.h>\n" + Text + R"fx(
int main(void) {
  _Alignas(16) unsigned char expected[512]={0}, actual[512]={0};
  for(unsigned form=0;form<2;++form) {
    __asm__ volatile("fninit\n\tfldpi\n\tfchs\n\tfxsave64 (%0)"::"r"(expected):"memory","st");
  if (form)
    save_64(actual);
  else
    save_legacy(actual);
  if (memcmp(expected, actual, 5))
    return 1;
  for (unsigned slot = 0; slot < 8; ++slot)
    if (memcmp(expected + 32 + slot * 16, actual + 32 + slot * 16, 10))
      return 2;
  __asm__ volatile("fninit" ::: "memory", "st");
  if (form)
    restore_64(actual);
  else
    restore_legacy(actual);
  __asm__ volatile("fxsave64 (%0)" ::"r"(actual) : "memory");
  if (memcmp(expected, actual, 5))
    return 3;
  for (unsigned slot = 0; slot < 8; ++slot)
    if (memcmp(expected + 32 + slot * 16, actual + 32 + slot * 16, 10))
      return 4;
}
__asm__ volatile("fninit" ::: "memory", "st");
return 0;
}
)fx";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Level, true);
}

TEST(LLVMCIntrinsicSemantics, SaturatingConversionsClampBeforeCasting) {
  llvm::LLVMContext Context;
  llvm::Module Module("saturating-conversions", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt128Ty();
  auto Producer = Module.getOrInsertFunction(
      "produce_double", Builder.getDoubleTy(), Builder.getDoubleTy());
  std::string Table;
  for (unsigned Bits : {1u, 8u, 16u, 32u, 64u, 128u})
    for (bool Signed : {false, true})
      for (bool Single : {false, true})
        for (bool Assigned : {false, true}) {
          const std::string Name =
              "sat_" + std::to_string(Bits) + "_" + std::to_string(Signed) +
              "_" + std::to_string(Single) + "_" + std::to_string(Assigned);
          Table += Name + ",";
          auto *Function = llvm::Function::Create(
              llvm::FunctionType::get(
                  Wide, {Builder.getDoubleTy(), Builder.getPtrTy()}, false),
              llvm::GlobalValue::ExternalLinkage, Name, Module);
          Builder.SetInsertPoint(
              llvm::BasicBlock::Create(Context, "entry", Function));
          llvm::Value *Input =
              Builder.CreateCall(Producer, {Function->getArg(0)});
          if (Single)
            Input = Builder.CreateFPTrunc(Input, Builder.getFloatTy());
          auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
              &Module,
              Signed ? llvm::Intrinsic::fptosi_sat
                     : llvm::Intrinsic::fptoui_sat,
              {Builder.getIntNTy(Bits), Input->getType()});
          auto *Result = Builder.CreateCall(Intrinsic, {Input});
          Builder.CreateStore(Assigned
                                  ? Builder.CreateZExtOrBitCast(Result, Wide)
                                  : llvm::ConstantInt::get(Wide, 42),
                              Function->getArg(1));
          Builder.CreateRet(Builder.CreateZExtOrBitCast(Result, Wide));
        }
  const std::string Text = emit(Module);
  EXPECT_EQ(Text.find("llvm_x2E_"), std::string::npos) << Text;
  const std::string Source = "#include <stdint.h>\n#include <stdbool.h>\n" +
                             Text + R"(
typedef unsigned __int128 U128;
static unsigned calls;
double produce_double(double value) { ++calls; return value; }
int main(void) {
  U128 (*functions[])(double, void *) = {)" +
                             Table + R"(};
  const unsigned widths[] = {1, 8, 16, 32, 64, 128};
  for (unsigned w = 0; w < 6; ++w)
    for (unsigned sign = 0; sign < 2; ++sign) {
      const unsigned bits = widths[w];
      const U128 mask = ~(U128)0 >> (128 - bits);
      const U128 max = mask >> sign;
      const U128 min = sign ? (U128)1 << (bits - 1) : 0;
      double bound = 1;
      for (unsigned b = 0; b < bits - sign; ++b) bound *= 2;
      const double inputs[] = {0, -0.0, 0.75, -0.75, 1.75, -1.75,
          __builtin_inf(), -__builtin_inf(), __builtin_nan(""),
          bound, -bound, bound * 2, -bound * 2};
      const U128 expected[] = {0, 0, 0, 0, max ? 1 : 0, sign ? mask : 0,
          max, min, 0, max, min, max, min};
      for (unsigned single = 0; single < 2; ++single)
        for (unsigned assigned = 0; assigned < 2; ++assigned)
          for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
            calls = 0;
            U128 stored = 99;
            if (functions[w * 8 + sign * 4 + single * 2 + assigned](
                    inputs[i], &stored) != expected[i]) return 1;
            if (stored != (assigned ? expected[i] : 42)) return 2;
            if (calls != 1) return 3;
          }
    }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, BitReverseUsesTheExactIntegerWidth) {
  llvm::LLVMContext Context;
  llvm::Module Module("bit-reverse", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt128Ty();
  std::string Table;
  for (unsigned Bits : {1u, 3u, 7u, 8u, 16u, 24u, 32u, 64u, 65u, 128u}) {
    const std::string Name = "reverse_" + std::to_string(Bits);
    Table += Name + ",";
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Wide, {Wide, Builder.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, Name, Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
        &Module, llvm::Intrinsic::bitreverse, {Integer});
    auto *Result = Builder.CreateCall(
        Intrinsic,
        {Builder.CreateTruncOrBitCast(Function->getArg(0), Integer)});
    Builder.CreateStore(Builder.CreateZExtOrBitCast(Result, Wide),
                        Function->getArg(1));
    Builder.CreateRet(Builder.CreateZExtOrBitCast(Result, Wide));
  }
  const std::string Text = emit(Module);
  EXPECT_EQ(Text.find("llvm_x2E_"), std::string::npos) << Text;
  const std::string Source = "#include <stdint.h>\n#include <stdbool.h>\n" +
                             Text + R"(
typedef unsigned __int128 U128;
int main(void) {
  U128 (*functions[])(U128, void *) = {)" +
                             Table + R"(};
  const unsigned widths[] = {1, 3, 7, 8, 16, 24, 32, 64, 65, 128};
  for (unsigned w = 0; w < 10; ++w) {
    const unsigned bits = widths[w];
    const U128 mask = ~(U128)0 >> (128 - bits);
    U128 stored = 0;
    if (functions[w](~(U128)0, &stored) != mask || stored != mask) return 1;
    for (unsigned bit = 0; bit < 128; ++bit) {
      const U128 expected = bit < bits ? (U128)1 << (bits - bit - 1) : 0;
      if (functions[w]((U128)1 << bit, &stored) != expected ||
          stored != expected) return 2;
    }
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, ScalarByteSwapPreservesEveryByte) {
  llvm::LLVMContext Context;
  llvm::Module Module("byte-swap", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt128Ty();
  std::string Table;
  for (unsigned Bits = 16; Bits <= 128; Bits += 16) {
    const std::string Name = "swap_" + std::to_string(Bits);
    Table += Name + ",";
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Wide, {Wide}, false),
        llvm::GlobalValue::ExternalLinkage, Name, Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
        &Module, llvm::Intrinsic::bswap, {Integer});
    auto *Result = Builder.CreateCall(
        Intrinsic,
        {Builder.CreateTruncOrBitCast(Function->getArg(0), Integer)});
    Builder.CreateRet(Builder.CreateZExtOrBitCast(Result, Wide));
  }
  const std::string Text = emit(Module);
  EXPECT_EQ(Text.find("= llvm_bswap_i128("), std::string::npos) << Text;
  const std::string Source = "#include <stdint.h>\n" + Text + R"(
typedef unsigned __int128 U128;
int main(void) {
  U128 (*functions[])(U128) = {)" +
                             Table + R"(};
  for (unsigned i = 0; i < 8; ++i) {
    const unsigned bytes = 2 * (i + 1);
    for (unsigned b = 0; b < 16; ++b) {
      U128 marker = 0x91 + b;
      U128 expected = b < bytes ? marker << (8 * (bytes - b - 1)) : 0;
      if (functions[i](marker << (8 * b)) != expected) return 1;
    }
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, ScalarUnaryRejectsUnsupportedShapes) {
  for (const auto Kind :
       {llvm::Intrinsic::bitreverse, llvm::Intrinsic::fptosi_sat,
        llvm::Intrinsic::fptoui_sat}) {
    llvm::LLVMContext Context;
    llvm::Module Module("unsupported-unary", Context);
    llvm::IRBuilder<> Builder(Context);
    llvm::Type *Input = Kind == llvm::Intrinsic::bitreverse
                            ? Builder.getIntNTy(129)
                            : Builder.getHalfTy();
    auto *Output = Builder.getIntNTy(129);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Output, {Input}, false),
        llvm::GlobalValue::ExternalLinkage, "bad_unary", Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    llvm::SmallVector<llvm::Type *, 2> Types{Output};
    if (Kind != llvm::Intrinsic::bitreverse)
      Types.push_back(Input);
    auto *Intrinsic =
        llvm::Intrinsic::getOrInsertDeclaration(&Module, Kind, Types);
    Builder.CreateRet(Builder.CreateCall(Intrinsic, {Function->getArg(0)}));
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    EXPECT_THROW(LLVMCEmitter().emit(Module, Stream, {}), std::runtime_error);
  }
}

TEST(LLVMCIntrinsicSemantics, FunnelShiftHelpersAvoidFunctionNameCollisions) {
  for (bool IntrinsicFirst : {false, true}) {
    SCOPED_TRACE(IntrinsicFirst);
    llvm::LLVMContext Context;
    llvm::Module Module("funnel-helper-identities", Context);
    llvm::IRBuilder<> Builder(Context);
    auto *Wide = Builder.getInt128Ty();
    std::string Table;
    for (unsigned Bits : {8u, 16u, 32u, 64u, 128u}) {
      auto *Ty = Builder.getIntNTy(Bits);
      for (bool Left : {true, false}) {
        const auto ID = Left ? llvm::Intrinsic::fshl : llvm::Intrinsic::fshr;
        const std::string Suffix =
            std::string(Left ? "fshl_i" : "fshr_i") + std::to_string(Bits);
        llvm::Function *Intrinsic = nullptr;
        if (IntrinsicFirst)
          Intrinsic =
              llvm::Intrinsic::getOrInsertDeclaration(&Module, ID, {Ty});
        // A normal two-argument function occupies the intrinsic helper's
        // preferred C spelling. Both identities must survive either order.
        auto *Collision =
            llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                   llvm::GlobalValue::ExternalLinkage,
                                   "neverd_llvm_" + Suffix, Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Collision));
        Builder.CreateRet(
            Builder.CreateXor(Collision->getArg(0), Collision->getArg(1)));
        if (!IntrinsicFirst)
          Intrinsic =
              llvm::Intrinsic::getOrInsertDeclaration(&Module, ID, {Ty});
        const std::string Name = "check_" + Suffix;
        Table += Name + ",";
        auto *Fn = llvm::Function::Create(
            llvm::FunctionType::get(Wide, {Wide, Wide, Wide}, false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
        auto *A = Builder.CreateTruncOrBitCast(Fn->getArg(0), Ty);
        auto *B = Builder.CreateTruncOrBitCast(Fn->getArg(1), Ty);
        auto *Count = Builder.CreateTruncOrBitCast(Fn->getArg(2), Ty);
        auto *Shift = Builder.CreateCall(Intrinsic, {A, B, Count});
        auto *Other = Builder.CreateCall(Collision, {A, B});
        Builder.CreateRet(
            Builder.CreateZExtOrBitCast(Builder.CreateXor(Shift, Other), Wide));
      }
    }
    const std::string Source = "#include <stdint.h>\n" + emit(Module) + R"(
typedef unsigned __int128 U128;
int main(void) {
  U128 (*functions[])(U128, U128, U128) = {)" +
                               Table + R"(};
  const unsigned widths[] = {8, 16, 32, 64, 128};
  const U128 values[] = {0, 1, 0x89abcdefu, ~(U128)0,
                        ((U128)1 << 127) | ((U128)1 << 63)};
  for (unsigned w = 0; w < 5; ++w) {
    const unsigned width = widths[w];
    const U128 mask = ~(U128)0 >> (128 - width);
    for (unsigned i = 0; i < 5; ++i)
      for (unsigned j = 0; j < 5; ++j)
        for (unsigned count = 0; count < 2 * width + 1; ++count) {
          const U128 a = values[i] & mask, b = values[j] & mask;
          const unsigned shift = (count & (unsigned)mask) % width;
          const U128 left = shift ? ((a << shift) | (b >> (width - shift))) & mask : a;
          const U128 right = shift ? ((a << (width - shift)) | (b >> shift)) & mask : b;
          if (functions[2*w](a, b, count) != (left ^ a ^ b)) return 1;
          if (functions[2*w+1](a, b, count) != (right ^ a ^ b)) return 2;
        }
  }
  return 0;
}
)";
    for (llvm::StringRef Optimization : {"-O0", "-O2"})
      compileAndCheck(Source, false, {}, Optimization, true);
  }
}

TEST(LLVMCIntrinsicSemantics, IntegerMinMaxKeepsWidthsSignednessAndProducers) {
  llvm::LLVMContext Context;
  llvm::Module Module("integer-minmax", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt128Ty();
  auto Producer = Module.getOrInsertFunction("produce128", Wide, Wide);
  auto *Collision = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getInt8Ty(),
                              {Builder.getInt8Ty(), Builder.getInt8Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "neverd_llvm_umin_i8", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Collision));
  Builder.CreateRet(
      Builder.CreateXor(Collision->getArg(0), Collision->getArg(1)));
  const llvm::Intrinsic::ID Kinds[] = {
      llvm::Intrinsic::umin, llvm::Intrinsic::umax, llvm::Intrinsic::smin,
      llvm::Intrinsic::smax};
  std::string Table;
  for (unsigned Bits : {1u, 8u, 16u, 32u, 64u, 128u}) {
    for (unsigned Kind = 0; Kind != 4; ++Kind) {
      for (bool Assigned : {false, true}) {
        const std::string Name = "minmax_" + std::to_string(Bits) + "_" +
                                 std::to_string(Kind) + "_" +
                                 std::to_string(Assigned);
        Table += Name + ",";
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Wide, {Wide, Wide, Builder.getPtrTy()},
                                    false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Function));
        auto *Left = Builder.CreateCall(Producer, {Function->getArg(0)});
        auto *Right = Builder.CreateCall(Producer, {Function->getArg(1)});
        auto *Integer = Builder.getIntNTy(Bits);
        auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
            &Module, Kinds[Kind], {Integer});
        auto *Chosen = Builder.CreateCall(
            Intrinsic, {Builder.CreateTruncOrBitCast(Left, Integer),
                        Builder.CreateTruncOrBitCast(Right, Integer)});
        // Two direct uses exercise assigned calls; one exercises inline calls.
        Builder.CreateStore(Assigned ? Builder.CreateZExtOrBitCast(Chosen, Wide)
                                     : Left,
                            Function->getArg(2));
        Builder.CreateRet(Builder.CreateZExtOrBitCast(Chosen, Wide));
      }
    }
  }
  const std::string Text = emit(Module);
  EXPECT_EQ(Text.find("llvm_x2E_"), std::string::npos) << Text;
  // Runtime compilers may happen to evaluate C arguments left to right. Also
  // reject an expression that leaves these LLVM-ordered calls unsequenced.
  llvm::SmallVector<llvm::StringRef, 64> Lines;
  llvm::StringRef(Text).split(Lines, '\n');
  for (llvm::StringRef Line : Lines) {
    const auto First = Line.find("produce128(");
    if (First != llvm::StringRef::npos)
      EXPECT_EQ(Line.find("produce128(", First + 1), llvm::StringRef::npos)
          << Line.str();
  }
  const std::string Source = "#include <stdint.h>\n#include <stdbool.h>\n" +
                             Text + R"(
typedef unsigned __int128 U128;
static unsigned calls;
static U128 observed[2];
U128 produce128(U128 value) {
  if (calls < 2) observed[calls] = value;
  ++calls;
  return value;
}
int main(void) {
  if (neverd_llvm_umin_i8(0xf0, 0x33) != 0xc3) return 4;
  U128 (*functions[])(U128, U128, void *) = {)" +
                             Table + R"(};
  const unsigned widths[] = {1, 8, 16, 32, 64, 128};
  for (unsigned width = 0; width < 6; ++width) {
    const unsigned bits = widths[width];
    const U128 mask = ~(U128)0 >> (128 - bits);
    const U128 sign = (U128)1 << (bits - 1);
    const U128 values[] = {0, 1, sign - 1, sign, sign + 1, mask,
                          ~(U128)0, ((U128)1 << 100) | 0xabcdef};
    for (unsigned a = 0; a < 8; ++a)
      for (unsigned b = 0; b < 8; ++b)
        for (unsigned kind = 0; kind < 4; ++kind)
          for (unsigned assigned = 0; assigned < 2; ++assigned) {
            const U128 left = values[a] & mask, right = values[b] & mask;
            const int different_signs = !!(left & sign) != !!(right & sign);
            const int less = kind >= 2 && different_signs
                               ? !!(left & sign) : left < right;
            const U128 expected = (kind & 1) ? (less ? right : left)
                                             : (less ? left : right);
            U128 stored = 0;
            calls = 0;
            if (functions[width * 8 + kind * 2 + assigned](
                    values[a], values[b], &stored) != expected) return 1;
            if (stored != (assigned ? expected : values[a])) return 2;
            if (calls != 2 || observed[0] != values[a] ||
                observed[1] != values[b]) return 3;
          }
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization);
}

TEST(LLVMCIntrinsicSemantics, ThreeWayComparisonKeepsWidthsSignsAndProducers) {
  llvm::LLVMContext Context;
  llvm::Module Module("three-way-comparison", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  auto *Wide = B.getInt128Ty();
  auto Producer = Module.getOrInsertFunction("compare_producer", Wide, Wide);
  std::string Table;
  for (unsigned Bits : {1u, 7u, 8u, 16u, 32u, 64u, 128u})
    for (unsigned ResultBits : {2u, 8u, 32u, 128u})
      for (bool Signed : {false, true}) {
        const std::string Name = "compare_" + std::to_string(Bits) + "_" +
                                 std::to_string(ResultBits) + "_" +
                                 std::to_string(Signed);
        Table += Name + ",";
        auto *Fn = llvm::Function::Create(
            llvm::FunctionType::get(Wide, {Wide, Wide, B.getPtrTy()}, false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
        auto *Left = B.CreateCall(Producer, {Fn->getArg(0)});
        auto *Right = B.CreateCall(Producer, {Fn->getArg(1)});
        auto *Input = B.getIntNTy(Bits);
        auto *Result = B.getIntNTy(ResultBits);
        auto *Compare = llvm::Intrinsic::getOrInsertDeclaration(
            &Module, Signed ? llvm::Intrinsic::scmp : llvm::Intrinsic::ucmp,
            {Result, Input});
        auto *Value =
            B.CreateCall(Compare, {B.CreateTruncOrBitCast(Left, Input),
                                   B.CreateTruncOrBitCast(Right, Input)});
        // Two uses require an assigned value, while the extension may inline.
        B.CreateStore(B.CreateZExtOrBitCast(Value, Wide), Fn->getArg(2));
        B.CreateRet(B.CreateZExtOrBitCast(Value, Wide));
      }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const std::string Text = emit(Module);
  EXPECT_NE(Text.find("neverd_llvm_ucmp_i2_i1("), std::string::npos);
  EXPECT_NE(Text.find("neverd_llvm_scmp_i128_i128("), std::string::npos);
  const std::string Source = "#include <stdint.h>\n" + Text + R"c(
typedef unsigned __int128 U;
static unsigned calls;
static U observed[2];
U compare_producer(U value) {
  if (calls < 2) observed[calls] = value;
  ++calls;
  return value;
}
int main(void) {
  U (*functions[])(U, U, void *) = {)c" +
                             Table + R"c(};
  const unsigned widths[] = {1, 7, 8, 16, 32, 64, 128};
  const unsigned results[] = {2, 8, 32, 128};
  for (unsigned w = 0; w < 7; ++w) {
    U mask = ~(U)0 >> (128 - widths[w]);
    U sign = (U)1 << (widths[w] - 1);
    U values[] = {0, 1, sign - 1, sign, sign + 1, mask, ~(U)0};
    for (unsigned r = 0; r < 4; ++r)
      for (unsigned s = 0; s < 2; ++s)
        for (unsigned a = 0; a < 7; ++a)
          for (unsigned b = 0; b < 7; ++b) {
            U left = values[a] & mask, right = values[b] & mask;
            int less = s && !!(left & sign) != !!(right & sign)
                           ? !!(left & sign) : left < right;
            U expected = left == right ? 0 : less ? ~(U)0 : 1;
            expected &= ~(U)0 >> (128 - results[r]);
            U stored = 0;
            calls = 0;
            U actual = functions[w * 8 + r * 2 + s](values[a], values[b], &stored);
            if (actual != expected || stored != expected) return 1;
            if (calls != 2 || observed[0] != values[a] || observed[1] != values[b]) return 2;
          }
  }
  return 0;
}
)c";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization);
}

TEST(LLVMCIntrinsicSemantics, FixedVectorMinMaxComparesUnsignedLanes) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    declare <4 x i16> @llvm.umin.v4i16(<4 x i16>, <4 x i16>)
    declare <4 x i16> @llvm.umax.v4i16(<4 x i16>, <4 x i16>)
    define i64 @extrema(i64 %a, i64 %b, i32 %maximum) {
      %left = bitcast i64 %a to <4 x i16>
      %right = bitcast i64 %b to <4 x i16>
      %lo = call <4 x i16> @llvm.umin.v4i16(<4 x i16> %left, <4 x i16> %right)
      %hi = call <4 x i16> @llvm.umax.v4i16(<4 x i16> %left, <4 x i16> %right)
      %choose = icmp ne i32 %maximum, 0
      %lanes = select i1 %choose, <4 x i16> %hi, <4 x i16> %lo
      %result = bitcast <4 x i16> %lanes to i64
      ret i64 %result
    })",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  Module->setDataLayout("e-p:64:64");
  const std::string Source =
      "#include <stdint.h>\n#include <stdbool.h>\n" + emit(*Module) + R"(
int main(void) {
  const uint64_t a = UINT64_C(0x80007fff1234ffff);
  const uint64_t b = UINT64_C(0x7fff800055550000);
  return extrema(a, b, 0) != UINT64_C(0x7fff7fff12340000) ||
         extrema(a, b, 1) != UINT64_C(0x800080005555ffff);
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization);
}

TEST(LLVMCIntrinsicSemantics, IntegerMinMaxRejectsUnsupportedScalarWidths) {
  for (unsigned Bits : {2u, 7u, 24u, 65u, 129u}) {
    SCOPED_TRACE(Bits);
    llvm::LLVMContext Context;
    llvm::Module Module("unsupported-minmax", Context);
    llvm::IRBuilder<> Builder(Context);
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Integer, {Integer, Integer}, false),
        llvm::GlobalValue::ExternalLinkage, "bad_minmax", Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
        &Module, llvm::Intrinsic::umin, {Integer});
    Builder.CreateRet(Builder.CreateCall(
        Intrinsic, {Function->getArg(0), Function->getArg(1)}));
    std::string Text;
    llvm::raw_string_ostream Output(Text);
    EXPECT_THROW(LLVMCEmitter().emit(Module, Output, {}), std::runtime_error);
  }
}

TEST(LLVMCIntrinsicSemantics, IntegerMinMaxRejectsMismatchedOperands) {
  llvm::LLVMContext Context;
  llvm::Module Module("malformed-minmax", Context);
  llvm::IRBuilder<> Builder(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getInt8Ty(),
                              {Builder.getInt8Ty(), Builder.getInt16Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "bad_minmax", Module);
  auto *Malformed = llvm::Function::Create(Function->getFunctionType(),
                                           llvm::GlobalValue::ExternalLinkage,
                                           "llvm.umin.i8", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  Builder.CreateRet(Builder.CreateCall(
      Malformed, {Function->getArg(0), Function->getArg(1)}));
  std::string Text;
  llvm::raw_string_ostream Output(Text);
  EXPECT_THROW(LLVMCEmitter().emit(Module, Output, {}), std::runtime_error);
}

TEST(LLVMCIntrinsicSemantics, IntegerMinMaxRejectsMismatchedCallsite) {
  llvm::LLVMContext Context;
  llvm::Module Module("mismatched-minmax-callsite", Context);
  llvm::IRBuilder<> Builder(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getInt16Ty(),
                              {Builder.getInt8Ty(), Builder.getInt8Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "bad_minmax", Module);
  auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
      &Module, llvm::Intrinsic::umin, {Builder.getInt8Ty()});
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  // Opaque pointers permit constructing this malformed call, for which
  // getCalledFunction() returns null rather than the known declaration.
  auto *Call = Builder.CreateCall(Function->getFunctionType(), Intrinsic,
                                  {Function->getArg(0), Function->getArg(1)});
  ASSERT_EQ(Call->getCalledFunction(), nullptr);
  Builder.CreateRet(Call);
  std::string Text;
  llvm::raw_string_ostream Output(Text);
  EXPECT_THROW(LLVMCEmitter().emit(Module, Output, {}), std::runtime_error);
}

TEST(LLVMCIntrinsicSemantics, UnsignedSaturationKeepsWidthsAndProducers) {
  llvm::LLVMContext Context;
  llvm::Module Module("integer-saturation", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt128Ty();
  auto Producer = Module.getOrInsertFunction("produce128", Wide, Wide);
  auto *Collision = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getInt8Ty(),
                              {Builder.getInt8Ty(), Builder.getInt8Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "neverd_llvm_uadd_sat_i8", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Collision));
  Builder.CreateRet(
      Builder.CreateXor(Collision->getArg(0), Collision->getArg(1)));
  const llvm::Intrinsic::ID Kinds[] = {llvm::Intrinsic::uadd_sat,
                                       llvm::Intrinsic::usub_sat};
  std::string Table;
  for (unsigned Bits : {1u, 8u, 16u, 32u, 64u, 128u}) {
    for (unsigned Kind = 0; Kind != 2; ++Kind) {
      for (bool Assigned : {false, true}) {
        const std::string Name = "saturation_" + std::to_string(Bits) + "_" +
                                 std::to_string(Kind) + "_" +
                                 std::to_string(Assigned);
        Table += Name + ",";
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Wide, {Wide, Wide, Builder.getPtrTy()},
                                    false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Function));
        auto *Left = Builder.CreateCall(Producer, {Function->getArg(0)});
        auto *Right = Builder.CreateCall(Producer, {Function->getArg(1)});
        auto *Integer = Builder.getIntNTy(Bits);
        auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
            &Module, Kinds[Kind], {Integer});
        auto *Chosen = Builder.CreateCall(
            Intrinsic, {Builder.CreateTruncOrBitCast(Left, Integer),
                        Builder.CreateTruncOrBitCast(Right, Integer)});
        // Two direct uses exercise assigned calls; one exercises inline calls.
        Builder.CreateStore(Assigned ? Builder.CreateZExtOrBitCast(Chosen, Wide)
                                     : Left,
                            Function->getArg(2));
        Builder.CreateRet(Builder.CreateZExtOrBitCast(Chosen, Wide));
      }
    }
  }
  const std::string Text = emit(Module);
  EXPECT_EQ(Text.find("llvm_x2E_"), std::string::npos) << Text;
  // Runtime compilers may happen to evaluate C arguments left to right. Also
  // reject an expression that leaves these LLVM-ordered calls unsequenced.
  llvm::SmallVector<llvm::StringRef, 64> Lines;
  llvm::StringRef(Text).split(Lines, '\n');
  for (llvm::StringRef Line : Lines) {
    const auto First = Line.find("produce128(");
    if (First != llvm::StringRef::npos)
      EXPECT_EQ(Line.find("produce128(", First + 1), llvm::StringRef::npos)
          << Line.str();
  }
  const std::string Source = "#include <stdint.h>\n#include <stdbool.h>\n" +
                             Text + R"(
typedef unsigned __int128 U128;
static unsigned calls;
static U128 observed[2];
U128 produce128(U128 value) {
  if (calls < 2) observed[calls] = value;
  ++calls;
  return value;
}
int main(void) {
  if (neverd_llvm_uadd_sat_i8(0xf0, 0x33) != 0xc3) return 4;
  U128 (*functions[])(U128, U128, void *) = {)" +
                             Table + R"(};
  const unsigned widths[] = {1, 8, 16, 32, 64, 128};
  for (unsigned width = 0; width < 6; ++width) {
    const unsigned bits = widths[width];
    const U128 mask = ~(U128)0 >> (128 - bits);
    const U128 sign = (U128)1 << (bits - 1);
    const U128 values[] = {0, 1, sign - 1, sign, sign + 1, mask,
                          ~(U128)0, ((U128)1 << 100) | 0xabcdef};
    for (unsigned a = 0; a < 8; ++a)
      for (unsigned b = 0; b < 8; ++b)
        for (unsigned kind = 0; kind < 2; ++kind)
          for (unsigned assigned = 0; assigned < 2; ++assigned) {
            const U128 left = values[a] & mask, right = values[b] & mask;
            const U128 wrapped = (kind ? left - right : left + right) & mask;
            const int overflow = kind ? wrapped > left : wrapped < left;
            const U128 expected = overflow ? (kind ? 0 : mask) : wrapped;
            U128 stored = 0;
            calls = 0;
            if (functions[width * 4 + kind * 2 + assigned](
                    values[a], values[b], &stored) != expected) return 1;
            if (stored != (assigned ? expected : values[a])) return 2;
            if (calls != 2 || observed[0] != values[a] ||
                observed[1] != values[b]) return 3;
          }
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, IntegerHelpersAndAtomicsTakeFrameAddressBits) {
  llvm::LLVMContext Context;
  llvm::Module Module("integer-frame-operands", Context);
  Module.setDataLayout("e-p:64:64-i64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Integer = Builder.getInt64Ty();
  auto Observe = Module.getOrInsertFunction("observe_frame", Integer, Integer);
  const llvm::Intrinsic::ID Kinds[] = {
      llvm::Intrinsic::uadd_sat, llvm::Intrinsic::usub_sat,
      llvm::Intrinsic::umin, llvm::Intrinsic::umax};
  for (unsigned Kind = 0; Kind != 6; ++Kind) {
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Integer, {Builder.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage,
        "frame_integer_" + std::to_string(Kind), Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Frame = Builder.CreateAlloca(
        llvm::ArrayType::get(Builder.getInt8Ty(), 64), nullptr, "frame");
    auto *End = Builder.CreateGEP(Builder.getInt8Ty(), Frame,
                                  Builder.getInt64(40), "frame_end");
    auto *Address = Builder.CreateSub(Builder.CreatePtrToInt(End, Integer),
                                      Builder.getInt64(16), "address");
    auto *Pointer = Builder.CreateIntToPtr(Address, Builder.getPtrTy());
    Builder.CreateStore(Builder.getInt64(0x123456789), Pointer);
    llvm::Value *Result;
    if (Kind < 4) {
      auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
          &Module, Kinds[Kind], {Integer});
      auto *Bound = Builder.getInt64(Kind == 2 ? UINT64_MAX : 0);
      llvm::Value *Left = Kind == 2 ? Bound : Address;
      llvm::Value *Right = Kind == 2 ? Address : Bound;
      Result = Builder.CreateCall(Intrinsic, {Left, Right});
      Builder.CreateRet(Builder.CreateCall(Observe, {Result}));
    } else if (Kind == 4) {
      Result = Builder.CreateAtomicRMW(
          llvm::AtomicRMWInst::Xchg, Function->getArg(0), Address,
          llvm::Align(8), llvm::AtomicOrdering::SequentiallyConsistent);
      auto *Stored = Builder.CreateLoad(Integer, Function->getArg(0));
      auto *Observed = Builder.CreateCall(Observe, {Stored});
      Builder.CreateRet(Builder.CreateXor(Result, Observed));
    } else {
      auto *NextAddress = Builder.CreateAdd(Address, Builder.getInt64(8));
      Builder.CreateStore(
          Builder.getInt64(0x987654321),
          Builder.CreateIntToPtr(NextAddress, Builder.getPtrTy()));
      Builder.CreateStore(Address, Function->getArg(0));
      auto *Exchange = Builder.CreateAtomicCmpXchg(
          Function->getArg(0), Address, NextAddress, llvm::Align(8),
          llvm::AtomicOrdering::SequentiallyConsistent,
          llvm::AtomicOrdering::SequentiallyConsistent);
      auto *Before = Builder.CreateCall(
          Observe, {Builder.CreateExtractValue(Exchange, 0)});
      auto *After = Builder.CreateCall(
          Observe, {Builder.CreateLoad(Integer, Function->getArg(0))});
      Builder.CreateRet(Builder.CreateXor(Before, After));
    }
  }
  const std::string Text = emit(Module);
  const std::string Source = R"(
#include <stdint.h>
#include <stdbool.h>
)" + Text + R"(
static unsigned visits;
uint64_t observe_frame(uint64_t address) {
    ++visits;
    return *(uint64_t *)(uintptr_t)address;
}
int main(void) {
    uint64_t cell = 0xfeedface;
    if (frame_integer_0(&cell) != UINT64_C(0x123456789)) return 1;
    if (frame_integer_1(&cell) != UINT64_C(0x123456789)) return 2;
    if (frame_integer_2(&cell) != UINT64_C(0x123456789)) return 3;
    if (frame_integer_3(&cell) != UINT64_C(0x123456789)) return 4;
    if (frame_integer_4(&cell) != (UINT64_C(0xfeedface) ^
                                    UINT64_C(0x123456789))) return 5;
    if (frame_integer_5(&cell) != (UINT64_C(0x123456789) ^
                                    UINT64_C(0x987654321))) return 6;
    return visits != 7;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, AtomicUpdatesKeepProgramOrderAcrossObservers) {
  llvm::LLVMContext Context;
  llvm::Module Module("ordered-rmw-results", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  auto *Word = B.getInt32Ty();
  auto Observe =
      Module.getOrInsertFunction("observe_atomic_cell", Word, B.getPtrTy());
  const llvm::AtomicRMWInst::BinOp Operations[] = {
      llvm::AtomicRMWInst::Xchg, llvm::AtomicRMWInst::Add,
      llvm::AtomicRMWInst::Sub,  llvm::AtomicRMWInst::And,
      llvm::AtomicRMWInst::Or,   llvm::AtomicRMWInst::Xor,
      llvm::AtomicRMWInst::Min,  llvm::AtomicRMWInst::Max,
      llvm::AtomicRMWInst::UMin, llvm::AtomicRMWInst::UMax};
  std::string Driver;
  for (unsigned Kind = 0; Kind < std::size(Operations); ++Kind)
    for (unsigned Uses = 0; Uses < 3; ++Uses) {
      const auto Name =
          "ordered_rmw_" + std::to_string(Kind) + "_" + std::to_string(Uses);
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(Word, {B.getPtrTy(), Word}, false),
          llvm::GlobalValue::ExternalLinkage, Name, Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
      auto *Old = B.CreateAtomicRMW(
          Operations[Kind], Fn->getArg(0), Fn->getArg(1), llvm::Align(4),
          llvm::AtomicOrdering::SequentiallyConsistent);
      // This load and callback both observe the completed write. The RMW
      // must remain here even if its returned snapshot has only one user.
      auto *After = B.CreateLoad(Word, Fn->getArg(0));
      auto *Observed = B.CreateCall(Observe, {Fn->getArg(0)});
      auto *Result = B.CreateAdd(After, Observed);
      if (Uses)
        Result = B.CreateXor(
            Result, Uses == 1
                        ? Old
                        : B.CreateAdd(Old, B.CreateMul(Old, B.getInt32(3))));
      B.CreateRet(Result);
      Driver += "for(unsigned i=0;i<4;++i) for(unsigned j=0;j<4;++j) {\n"
                "uint32_t old=values[i], desired=values[j], cell=old;\n";
      Driver += "uint32_t expected=updated(" + std::to_string(Kind) +
                ",old,desired); calls=0;\n";
      Driver += "uint32_t result=" + Name + "(&cell,desired);\n";
      Driver += "if(cell!=expected || calls!=1 || seen!=expected) return 1;\n";
      Driver += "if(result!=((expected+expected) ^ " +
                (Uses == 0   ? std::string("0u")
                 : Uses == 1 ? "old"
                             : "old*4u") +
                ")) return 2;\n}\n";
    }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const auto Text = "#include <stdint.h>\n#include <stdbool.h>\n" +
                    emit(Module) + R"(
static unsigned calls;
static uint32_t seen;
uint32_t observe_atomic_cell(void *cell) {
  ++calls;
  seen = *(uint32_t *)cell;
  return seen;
}
static uint32_t updated(unsigned kind, uint32_t a, uint32_t b) {
  switch(kind) {
  case 0: return b;
  case 1: return a+b;
  case 2: return a-b;
  case 3: return a&b;
  case 4: return a|b;
  case 5: return a^b;
  case 6: return (int32_t)a < (int32_t)b ? a : b;
  case 7: return (int32_t)a > (int32_t)b ? a : b;
  case 8: return a < b ? a : b;
  default: return a > b ? a : b;
  }
}
int main(void) {
  const uint32_t values[] = {0, UINT32_MAX, 0x80000001u, 0x7fffffffu};
)" + Driver + "return 0;\n}\n";
  for (const char *Level : {"-O0", "-O2"})
    compileAndCheck(Text, false, {}, Level, true);
}

TEST(LLVMCIntrinsicSemantics, CompareExchangePreservesResultsEffectsAndOrder) {
  llvm::LLVMContext Context;
  llvm::Module Module("ordered-compare-exchange", Context);
  Module.setDataLayout("e-p:64:64-i64:64");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  auto Observe = Module.getOrInsertFunction("observe_exchange", B.getVoidTy(),
                                            B.getPtrTy(), B.getInt32Ty());
  using Order = llvm::AtomicOrdering;
  const std::pair<Order, Order> Orders[] = {
      {Order::Monotonic, Order::Monotonic},
      {Order::Acquire, Order::Monotonic},
      {Order::Acquire, Order::Acquire},
      {Order::Release, Order::Monotonic},
      {Order::AcquireRelease, Order::Monotonic},
      {Order::AcquireRelease, Order::Acquire},
      {Order::SequentiallyConsistent, Order::Monotonic},
      {Order::SequentiallyConsistent, Order::Acquire},
      {Order::SequentiallyConsistent, Order::SequentiallyConsistent}};
  unsigned Index = 0;
  std::string Declarations, Driver;
  for (unsigned Bits : {8u, 16u, 32u, 64u})
    for (bool Weak : {false, true})
      for (bool Volatile : {false, true})
        for (bool Frame : {false, true})
          for (unsigned Uses = 0; Uses != 4; ++Uses) {
            SCOPED_TRACE(Index);
            const std::string Name = "exchange_" + std::to_string(Index);
            const auto [Success, Failure] = Orders[Index++ % std::size(Orders)];
            auto *Word = B.getIntNTy(Bits);
            auto *Fn = llvm::Function::Create(
                llvm::FunctionType::get(B.getVoidTy(),
                                        {B.getPtrTy(), B.getInt64Ty(),
                                         B.getInt64Ty(), B.getPtrTy()},
                                        false),
                llvm::GlobalValue::ExternalLinkage, Name, Module);
            B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
            llvm::Value *Cell = Fn->getArg(0);
            if (Frame) {
              Cell = B.CreateAlloca(Word, nullptr, "cell");
              B.CreateStore(B.CreateLoad(Word, Fn->getArg(0)), Cell);
            }
            auto *Exchange = B.CreateAtomicCmpXchg(
                Cell, B.CreateTruncOrBitCast(Fn->getArg(1), Word),
                B.CreateTruncOrBitCast(Fn->getArg(2), Word),
                llvm::Align(Bits / 8), Success, Failure);
            Exchange->setWeak(Weak);
            Exchange->setVolatile(Volatile);
            auto *After = B.CreateLoad(Word, Cell);
            B.CreateCall(Observe, {Cell, B.getInt32(Bits)});
            if (Frame)
              B.CreateStore(B.CreateLoad(Word, Cell), Fn->getArg(0));
            // The observer changes the cell again. Reading the old value or
            // recomputing success later would lose this operation's snapshot.
            if (Uses & 1)
              B.CreateStore(
                  B.CreateZExtOrBitCast(B.CreateExtractValue(Exchange, 0),
                                        B.getInt64Ty()),
                  Fn->getArg(3));
            if (Uses & 2)
              B.CreateStore(
                  B.CreateZExt(B.CreateExtractValue(Exchange, 1),
                               B.getInt64Ty()),
                  B.CreateGEP(B.getInt64Ty(), Fn->getArg(3), B.getInt64(1)));
            B.CreateStore(
                B.CreateZExtOrBitCast(After, B.getInt64Ty()),
                B.CreateGEP(B.getInt64Ty(), Fn->getArg(3), B.getInt64(2)));
            B.CreateRetVoid();
            Declarations +=
                "void " + Name + "(void *, uint64_t, uint64_t, void *);\n";
            const auto Type = "uint" + std::to_string(Bits) + "_t";
            Driver += "{ typedef " + Type + " word;\n";
            Driver += "const uint64_t sign=UINT64_C(1)<<" +
                      std::to_string(Bits - 1) + ";\n";
            Driver += R"(
  const uint64_t values[] = {0, 1, UINT64_MAX, sign, sign-1};
  for(unsigned i=0;i<5;++i) for(unsigned j=0;j<5;++j)
    for(unsigned k=0;k<5;++k) {
      const word old=(word)values[i], expected=(word)values[j],
                 desired=(word)values[k];
      struct { word before, cell, after; } cells = {17, old, 39};
      uint64_t output[3] = {UINT64_MAX, UINT64_MAX, UINT64_MAX};
      visits=0; seen=0;
)";
            Driver += Name + "(&cells.cell,values[j],values[k],output);\n";
            Driver += R"(
      if(visits!=1 || cells.before!=17 || cells.after!=39) return 1;
      if(cells.cell!=(word)(seen ^ 0x5a) || output[2]!=seen) return 2;
      if(old!=expected && seen!=old) return 3;
)";
            Driver += Weak ? "if(old==expected && seen!=old && seen!=desired) "
                             "return 4;\n"
                           : "if(old==expected && seen!=desired) return 4;\n";
            if (Uses & 1)
              Driver += "if(output[0]!=old) return 5;\n";
            if (Uses & 2) {
              Driver +=
                  "if(output[1]>1 || (output[1] && old!=expected)) return 6;\n";
              if (!Weak)
                Driver += "if(output[1]!=(old==expected)) return 7;\n";
              Driver += "if(seen!=(output[1]?desired:old)) return 8;\n";
            }
            Driver += "}}\n";
          }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const auto Text =
      "#include <stdint.h>\n#include <stdbool.h>\n" + emit(Module);
  EXPECT_EQ(llvm::StringRef(Text).count("__atomic_compare_exchange_n("), Index);
  EXPECT_EQ(Text.find("/* unhandled:"), std::string::npos);
  // Keep the independent observer and oracle in another translation unit.
  // An undefined aggregate from a missing CAS must not let optimization
  // erase its own runtime checks.
  llvm::SmallString<128> Harness;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-cas", "c", Harness));
  llvm::FileRemover RemoveHarness(Harness);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(Harness, EC);
    ASSERT_FALSE(EC);
    OS << "#include <stdint.h>\n"
       << Declarations << R"(
static unsigned visits;
static uint64_t seen;
void observe_exchange(void *cell, uint32_t bits) {
  ++visits;
  switch(bits) {
  case 8: seen=*(uint8_t *)cell; *(uint8_t *)cell=(uint8_t)(seen^0x5a); break;
  case 16: seen=*(uint16_t *)cell; *(uint16_t *)cell=(uint16_t)(seen^0x5a); break;
  case 32: seen=*(uint32_t *)cell; *(uint32_t *)cell=(uint32_t)(seen^0x5a); break;
  default: seen=*(uint64_t *)cell; *(uint64_t *)cell=seen^0x5a; break;
  }
}
int main(void) {
)" << Driver
       << "return 0;\n}\n";
  }
  for (const char *Level : {"-O0", "-O2"})
    compileAndCheck(Text, false, {}, Level, true, Harness);
  compileAndCheck(Text, true,
                  {"cmpxchg ptr", "cmpxchg weak ptr", "cmpxchg volatile ptr",
                   "cmpxchg weak volatile ptr", "monotonic monotonic",
                   "acquire acquire", "release monotonic", "acq_rel acquire",
                   "seq_cst seq_cst"},
                  "-O0");
}

TEST(LLVMCIntrinsicSemantics, CompareExchangePreservesPointerSnapshots) {
  llvm::LLVMContext Context;
  llvm::Module Module("pointer-compare-exchange", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  auto Observe = Module.getOrInsertFunction("observe_pointer", B.getVoidTy(),
                                            B.getPtrTy());
  for (bool Volatile : {false, true}) {
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(
            B.getPtrTy(),
            {B.getPtrTy(), B.getPtrTy(), B.getPtrTy(), B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage,
        Volatile ? "exchange_volatile_pointer" : "exchange_pointer", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    auto *Exchange = B.CreateAtomicCmpXchg(
        Fn->getArg(0), Fn->getArg(1), Fn->getArg(2), llvm::Align(8),
        llvm::AtomicOrdering::SequentiallyConsistent,
        llvm::AtomicOrdering::SequentiallyConsistent);
    Exchange->setVolatile(Volatile);
    B.CreateCall(Observe, {Fn->getArg(0)});
    B.CreateStore(
        B.CreateZExt(B.CreateExtractValue(Exchange, 1), B.getInt32Ty()),
        Fn->getArg(3));
    B.CreateRet(B.CreateExtractValue(Exchange, 0));
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const auto Text =
      "#include <stdint.h>\n#include <stdbool.h>\n" + emit(Module) + R"(
static unsigned visits;
static void *seen;
static int replacement;
void observe_pointer(void *cell) {
  ++visits; seen=*(void **)cell; *(void **)cell=&replacement;
}
int main(void) {
  int a, b;
  void *values[]={0,&a,&b};
  for(unsigned vol=0;vol<2;++vol) for(unsigned i=0;i<3;++i)
    for(unsigned j=0;j<3;++j) for(unsigned k=0;k<3;++k) {
      void *cell=values[i]; uint32_t success=9; visits=0;
      void *old=vol ? exchange_volatile_pointer(&cell,values[j],values[k],&success)
                    : exchange_pointer(&cell,values[j],values[k],&success);
      if(old!=values[i] || success!=(i==j)) return 1;
      if(visits!=1 || seen!=(i==j?values[k]:values[i])) return 2;
      if(cell!=&replacement) return 3;
    }
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndCheck(Text, false, {}, Level, true);
}

TEST(LLVMCIntrinsicSemantics, CompareExchangeCarriesA128BitPair) {
  // AArch64 CASP and x86-64 LOCK CMPXCHG16B lift to one 128-bit
  // compare-exchange. Where C has a native 128-bit integer the builtin
  // carries the whole pair: either half decides the comparison, and the old
  // value comes back whole.
  llvm::LLVMContext Context;
  llvm::Module Module("pair-compare-exchange", Context);
  Module.setDataLayout("e-p:64:64-i64:64-i128:128");
  llvm::IRBuilder<llvm::NoFolder> B(Context);
  using Order = llvm::AtomicOrdering;
  // CASP, CASPA, CASPAL, CASPL and LOCK CMPXCHG16B.
  const std::pair<Order, Order> Orders[] = {
      {Order::Monotonic, Order::Monotonic},
      {Order::Acquire, Order::Acquire},
      {Order::AcquireRelease, Order::Acquire},
      {Order::Release, Order::Monotonic},
      {Order::SequentiallyConsistent, Order::SequentiallyConsistent}};
  auto *Pair = B.getInt128Ty();
  std::string Exchanges;
  for (unsigned I = 0; I != std::size(Orders); ++I) {
    const std::string Name = "exchange_pair_" + std::to_string(I);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(
            B.getVoidTy(), {B.getPtrTy(), B.getPtrTy(), B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, Name, Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    auto *Expected = B.CreateLoad(Pair, Fn->getArg(1));
    auto *Desired =
        B.CreateLoad(Pair, B.CreateGEP(Pair, Fn->getArg(1), B.getInt64(1)));
    auto *Exchange =
        B.CreateAtomicCmpXchg(Fn->getArg(0), Expected, Desired, llvm::Align(16),
                              Orders[I].first, Orders[I].second);
    B.CreateStore(B.CreateExtractValue(Exchange, 0), Fn->getArg(2));
    B.CreateStore(B.CreateZExt(B.CreateExtractValue(Exchange, 1), Pair),
                  B.CreateGEP(Pair, Fn->getArg(2), B.getInt64(1)));
    B.CreateRetVoid();
    Exchanges += Name + ", ";
  }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const auto Text = "#include <stdint.h>\n#include <stdbool.h>\n" +
                    emit(Module) +
                    "void (*const exchanges[])(void *, void *, void *) = {" +
                    Exchanges + "};\n" + R"(
int main(void) {
  const __uint128_t high = (__uint128_t)1 << 64;
  const __uint128_t values[] = {0, 1, high, high | 1, ~(__uint128_t)0};
  for(unsigned f=0;f<sizeof(exchanges)/sizeof(exchanges[0]);++f)
    for(unsigned i=0;i<5;++i) for(unsigned j=0;j<5;++j) for(unsigned k=0;k<5;++k) {
      _Alignas(16) __uint128_t cell = values[i];
      _Alignas(16) __uint128_t in[2] = {values[j], values[k]};
      _Alignas(16) __uint128_t out[2] = {7, 7};
      exchanges[f](&cell, in, out);
      if(out[0]!=values[i]) return 1;
      if(out[1]!=(values[i]==values[j])) return 2;
      if(cell!=(values[i]==values[j]?values[k]:values[i])) return 3;
    }
  return 0;
}
)";
  EXPECT_EQ(llvm::StringRef(Text).count(
                "__atomic_compare_exchange_n((__uint128_t *)"),
            std::size(Orders))
      << Text;
  for (const char *Pair : {"__ATOMIC_RELAXED, __ATOMIC_RELAXED",
                           "__ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE",
                           "__ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE",
                           "__ATOMIC_RELEASE, __ATOMIC_RELAXED",
                           "__ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST"})
    EXPECT_NE(Text.find(Pair), std::string::npos) << Pair << "\n" << Text;
  // x86-64 inlines the 16-byte builtin only with CMPXCHG16B, which LOCK
  // CMPXCHG16B itself requires; AArch64 always inlines it.
  llvm::SmallVector<llvm::StringRef, 1> Flags;
  if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() ==
      llvm::Triple::x86_64)
    Flags.push_back("-mcx16");
  for (const char *Level : {"-O0", "-O2"})
    compileAndCheck(Text, false, {}, Level, true, {}, Flags);
}

TEST(LLVMCIntrinsicSemantics, CompareExchangeRejectsUnrepresentableContracts) {
  for (unsigned Variant = 0; Variant != 8; ++Variant) {
    SCOPED_TRACE(Variant);
    llvm::LLVMContext Context;
    llvm::Module Module("unsupported-compare-exchange", Context);
    // Variant 0 is a 128-bit pair where C has no 128-bit integer.
    Module.setDataLayout(Variant == 0 ? "e-p:32:32-p1:64:64-ni:1"
                                      : "e-p:64:64-p1:64:64-ni:1");
    llvm::IRBuilder<> B(Context);
    auto *Value = Variant == 4 ? static_cast<llvm::Type *>(B.getPtrTy(1))
                               : B.getIntNTy(Variant == 0 ? 128 : 64);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(
            B.getVoidTy(), {B.getPtrTy(Variant == 2 ? 1 : 0), Value, Value},
            false),
        llvm::GlobalValue::ExternalLinkage, "unsupported_exchange", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    auto *Exchange = B.CreateAtomicCmpXchg(
        Fn->getArg(0), Fn->getArg(1), Fn->getArg(2),
        llvm::Align(Variant == 0   ? 16
                    : Variant == 1 ? 1
                                   : 8),
        Variant == 5   ? llvm::AtomicOrdering::Monotonic
        : Variant == 6 ? llvm::AtomicOrdering::Release
                       : llvm::AtomicOrdering::SequentiallyConsistent,
        (Variant == 5 || Variant == 6) ? llvm::AtomicOrdering::Acquire
                                       : llvm::AtomicOrdering::Monotonic);
    if (Variant == 3)
      Exchange->setSyncScopeID(Context.getOrInsertSyncScopeID("device"));
    if (Variant == 7)
      Exchange->setSyncScopeID(llvm::SyncScope::SingleThread);
    B.CreateRetVoid();
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    EXPECT_THROW(emit(Module), std::runtime_error);
  }
}

TEST(LLVMCIntrinsicSemantics,
     UnsignedSaturationRejectsUnsupportedScalarWidths) {
  for (unsigned Bits : {2u, 7u, 24u, 65u, 129u}) {
    SCOPED_TRACE(Bits);
    llvm::LLVMContext Context;
    llvm::Module Module("unsupported-saturation", Context);
    llvm::IRBuilder<> Builder(Context);
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Integer, {Integer, Integer}, false),
        llvm::GlobalValue::ExternalLinkage, "bad_saturation", Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
        &Module, llvm::Intrinsic::uadd_sat, {Integer});
    Builder.CreateRet(Builder.CreateCall(
        Intrinsic, {Function->getArg(0), Function->getArg(1)}));
    std::string Text;
    llvm::raw_string_ostream Output(Text);
    EXPECT_THROW(LLVMCEmitter().emit(Module, Output, {}), std::runtime_error);
  }
}

TEST(LLVMCIntrinsicSemantics, SignedSaturationClampsAtBothBounds) {
  // A signed sum or difference outside its width's range gives the nearest
  // bound; the helper works on the unsigned carriers the values have.
  llvm::LLVMContext Context;
  llvm::Module Module("signed-saturation", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt128Ty();
  const llvm::Intrinsic::ID Kinds[] = {llvm::Intrinsic::sadd_sat,
                                       llvm::Intrinsic::ssub_sat};
  std::string Table;
  for (unsigned Bits : {1u, 8u, 16u, 32u, 64u, 128u})
    for (unsigned Kind = 0; Kind != 2; ++Kind) {
      const std::string Name =
          "signed_" + std::to_string(Bits) + "_" + std::to_string(Kind);
      Table += Name + ",";
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(Wide, {Wide, Wide}, false),
          llvm::GlobalValue::ExternalLinkage, Name, Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Integer = Builder.getIntNTy(Bits);
      auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
          &Module, Kinds[Kind], {Integer});
      auto *Result = Builder.CreateCall(
          Intrinsic,
          {Builder.CreateTruncOrBitCast(Function->getArg(0), Integer),
           Builder.CreateTruncOrBitCast(Function->getArg(1), Integer)});
      Builder.CreateRet(Builder.CreateZExtOrBitCast(Result, Wide));
    }
  const std::string Text = emit(Module);
  EXPECT_NE(Text.find("neverd_llvm_sadd_sat_i8("), std::string::npos) << Text;
  EXPECT_NE(Text.find("neverd_llvm_ssub_sat_i128("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("llvm_x2E_"), std::string::npos) << Text;
  const std::string Source = "#include <stdint.h>\n#include <stdbool.h>\n" +
                             Text + R"(
typedef unsigned __int128 U128;
typedef __int128 I128;
static U128 reference(unsigned bits, int subtract, U128 left, U128 right) {
  const U128 mask = ~(U128)0 >> (128 - bits);
  const I128 a = (I128)(left << (128 - bits)) >> (128 - bits);
  const I128 b = (I128)(right << (128 - bits)) >> (128 - bits);
  const U128 sign = (U128)1 << (bits - 1);
  I128 exact;
  const int wrapped = subtract ? __builtin_sub_overflow(a, b, &exact)
                               : __builtin_add_overflow(a, b, &exact);
  U128 result = (U128)exact & mask;
  /* The exact value is outside the width when it wrapped at 128 bits or
     does not sign-extend from the width. */
  if (wrapped || ((I128)(result << (128 - bits)) >> (128 - bits)) != exact)
    result = a < 0 ? sign : sign - 1;
  return result & mask;
}
int main(void) {
  U128 (*functions[])(U128, U128) = {)" +
                             Table + R"(};
  const unsigned widths[] = {1, 8, 16, 32, 64, 128};
  for (unsigned width = 0; width < 6; ++width) {
    const unsigned bits = widths[width];
    const U128 mask = ~(U128)0 >> (128 - bits);
    const U128 sign = (U128)1 << (bits - 1);
    const U128 values[] = {0, 1, 2, sign - 2, sign - 1, sign, sign + 1,
                          mask - 1, mask, ((U128)0x5a5a << 100) | 0xabcdef};
    for (unsigned a = 0; a < 10; ++a)
      for (unsigned b = 0; b < 10; ++b)
        for (unsigned kind = 0; kind < 2; ++kind)
          if (functions[width * 2 + kind](values[a], values[b]) !=
              reference(bits, kind, values[a] & mask, values[b] & mask))
            return 1 + width * 2 + kind;
  }
  /* Every pair of bytes. */
  for (unsigned a = 0; a < 256; ++a)
    for (unsigned b = 0; b < 256; ++b)
      for (unsigned kind = 0; kind < 2; ++kind)
        if (functions[2 + kind](a, b) != reference(8, kind, a, b)) return 20;
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, ThreeWayComparisonsOrderSignedAndUnsigned) {
  // scmp and ucmp give -1, 0 or 1 in the result's width for operands of
  // another width.
  llvm::LLVMContext Context;
  llvm::Module Module("three-way", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt128Ty();
  const llvm::Intrinsic::ID Kinds[] = {llvm::Intrinsic::scmp,
                                       llvm::Intrinsic::ucmp};
  std::string Table;
  for (unsigned Bits : {8u, 16u, 32u, 64u, 128u})
    for (unsigned ResultBits : {8u, 32u})
      for (unsigned Kind = 0; Kind != 2; ++Kind) {
        const std::string Name = "order_" + std::to_string(Bits) + "_" +
                                 std::to_string(ResultBits) + "_" +
                                 std::to_string(Kind);
        Table += Name + ",";
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Wide, {Wide, Wide}, false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Function));
        auto *Integer = Builder.getIntNTy(Bits);
        auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
            &Module, Kinds[Kind], {Builder.getIntNTy(ResultBits), Integer});
        auto *Result = Builder.CreateCall(
            Intrinsic,
            {Builder.CreateTruncOrBitCast(Function->getArg(0), Integer),
             Builder.CreateTruncOrBitCast(Function->getArg(1), Integer)});
        Builder.CreateRet(Builder.CreateZExt(Result, Wide));
      }
  const std::string Text = emit(Module);
  EXPECT_NE(Text.find("neverd_llvm_scmp_i32_i64("), std::string::npos) << Text;
  EXPECT_NE(Text.find("neverd_llvm_ucmp_i8_i128("), std::string::npos) << Text;
  const std::string Source = "#include <stdint.h>\n#include <stdbool.h>\n" +
                             Text + R"(
typedef unsigned __int128 U128;
typedef __int128 I128;
int main(void) {
  U128 (*functions[])(U128, U128) = {)" +
                             Table + R"(};
  const unsigned widths[] = {8, 16, 32, 64, 128};
  const unsigned results[] = {8, 32};
  for (unsigned width = 0; width < 5; ++width) {
    const unsigned bits = widths[width];
    const U128 mask = ~(U128)0 >> (128 - bits);
    const U128 sign = (U128)1 << (bits - 1);
    const U128 values[] = {0, 1, sign - 1, sign, sign + 1, mask,
                          ((U128)0x5a5a << 100) | 0xabcdef};
    for (unsigned a = 0; a < 7; ++a)
      for (unsigned b = 0; b < 7; ++b)
        for (unsigned result = 0; result < 2; ++result)
          for (unsigned kind = 0; kind < 2; ++kind) {
            const U128 left = values[a] & mask, right = values[b] & mask;
            const I128 sl = (I128)(left << (128 - bits)) >> (128 - bits);
            const I128 sr = (I128)(right << (128 - bits)) >> (128 - bits);
            const int order = kind ? (left > right) - (left < right)
                                   : (sl > sr) - (sl < sr);
            const U128 expected =
                (U128)(I128)order & (~(U128)0 >> (128 - results[result]));
            if (functions[width * 4 + result * 2 + kind](
                    values[a], values[b]) != expected)
              return 1 + width * 4 + result * 2 + kind;
          }
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, ThreeWayComparisonRejectsUncarriedWidths) {
  llvm::LLVMContext Context;
  llvm::Module Module("odd-three-way", Context);
  llvm::IRBuilder<> Builder(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getIntNTy(129),
                              {Builder.getInt32Ty(), Builder.getInt32Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "odd_order", Module);
  auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
      &Module, llvm::Intrinsic::scmp,
      {Builder.getIntNTy(129), Builder.getInt32Ty()});
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  Builder.CreateRet(Builder.CreateCall(
      Intrinsic, {Function->getArg(0), Function->getArg(1)}));
  std::string Text;
  llvm::raw_string_ostream Output(Text);
  EXPECT_THROW(LLVMCEmitter().emit(Module, Output, {}), std::runtime_error);
}

TEST(LLVMCIntrinsicSemantics, OverflowArithmeticGivesTheWrappedResultAndFlag) {
  // Each of the six gives the result wrapped to its width and whether the
  // exact one, signed or unsigned, was outside it.
  llvm::LLVMContext Context;
  llvm::Module Module("overflow-arithmetic", Context);
  // The result pairs are laid out as the host lays out the C records.
  Module.setDataLayout("e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-"
                       "i128:128-f80:128-n8:16:32:64-S128");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Wide = Builder.getInt64Ty();
  const llvm::Intrinsic::ID Kinds[] = {
      llvm::Intrinsic::uadd_with_overflow, llvm::Intrinsic::usub_with_overflow,
      llvm::Intrinsic::umul_with_overflow, llvm::Intrinsic::sadd_with_overflow,
      llvm::Intrinsic::ssub_with_overflow, llvm::Intrinsic::smul_with_overflow};
  std::string Table;
  for (unsigned Bits : {8u, 16u, 32u, 64u})
    for (unsigned Kind = 0; Kind != 6; ++Kind) {
      const std::string Name =
          "overflow_" + std::to_string(Bits) + "_" + std::to_string(Kind);
      Table += Name + ",";
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(Wide, {Wide, Wide, Builder.getPtrTy()},
                                  false),
          llvm::GlobalValue::ExternalLinkage, Name, Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Integer = Builder.getIntNTy(Bits);
      auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
          &Module, Kinds[Kind], {Integer});
      auto *Pair = Builder.CreateCall(
          Intrinsic,
          {Builder.CreateTruncOrBitCast(Function->getArg(0), Integer),
           Builder.CreateTruncOrBitCast(Function->getArg(1), Integer)});
      Builder.CreateStore(
          Builder.CreateZExt(Builder.CreateExtractValue(Pair, 1),
                             Builder.getInt8Ty()),
          Function->getArg(2));
      Builder.CreateRet(Builder.CreateZExtOrBitCast(
          Builder.CreateExtractValue(Pair, 0), Wide));
    }
  const std::string Text = emit(Module);
  EXPECT_NE(Text.find("__builtin_mul_overflow("), std::string::npos) << Text;
  EXPECT_EQ(Text.find("llvm_"), std::string::npos) << Text;
  const std::string Source = "#include <stdint.h>\n#include <stdbool.h>\n" +
                             Text + R"(
typedef unsigned __int128 U128;
typedef __int128 I128;
int main(void) {
  uint64_t (*functions[])(uint64_t, uint64_t, void *) = {)" +
                             Table + R"(};
  const unsigned widths[] = {8, 16, 32, 64};
  for (unsigned width = 0; width < 4; ++width) {
    const unsigned bits = widths[width];
    const uint64_t mask = ~(uint64_t)0 >> (64 - bits);
    const uint64_t sign = (uint64_t)1 << (bits - 1);
    const uint64_t values[] = {0, 1, 2, 3, sign - 1, sign, sign + 1, mask - 1,
                               mask, 0x123456789abcdef1 & mask};
    for (unsigned a = 0; a < 10; ++a)
      for (unsigned b = 0; b < 10; ++b)
        for (unsigned kind = 0; kind < 6; ++kind) {
          const int is_signed = kind >= 3;
          const unsigned operation = kind % 3;
          /* Exact in 128 bits: no operand is wider than 64. An unsigned
             product may need all 128 of them. */
          uint64_t wrapped;
          int expected;
          if (!is_signed && operation == 2) {
            const U128 exact = (U128)values[a] * values[b];
            wrapped = (uint64_t)exact & mask;
            expected = exact > mask;
          } else {
            const I128 left = is_signed
                ? (I128)((int64_t)(values[a] << (64 - bits)) >> (64 - bits))
                : (I128)values[a];
            const I128 right = is_signed
                ? (I128)((int64_t)(values[b] << (64 - bits)) >> (64 - bits))
                : (I128)values[b];
            const I128 exact = operation == 0 ? left + right
                               : operation == 1 ? left - right : left * right;
            wrapped = (uint64_t)exact & mask;
            const I128 back = is_signed
                ? (I128)((int64_t)(wrapped << (64 - bits)) >> (64 - bits))
                : (I128)wrapped;
            expected = back != exact;
          }
          uint8_t overflow = 0xff;
          if (functions[width * 6 + kind](values[a], values[b], &overflow) !=
              wrapped)
            return 1 + width * 6 + kind;
          if (overflow != expected) return 40 + width * 6 + kind;
        }
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, true);
}

TEST(LLVMCIntrinsicSemantics, FloatingPointIntrinsicsAreCompilerBuiltins) {
  // Check the emitted operations at each width, including round-to-even on
  // hosts whose C runtime has no entry point for the compiler builtin.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare double @llvm.fma.f64(double, double, double)
declare float @llvm.fma.f32(float, float, float)
declare double @llvm.minimum.f64(double, double)
declare double @llvm.maximum.f64(double, double)
declare double @llvm.minnum.f64(double, double)
declare double @llvm.maxnum.f64(double, double)
declare double @llvm.copysign.f64(double, double)
declare half @llvm.roundeven.f16(half)
declare float @llvm.roundeven.f32(float)
declare double @llvm.roundeven.f64(double)
declare double @llvm.trunc.f64(double)
declare double @llvm.fabs.f64(double)
declare double @llvm.sqrt.f64(double)
declare double @llvm.floor.f64(double)
declare double @llvm.ceil.f64(double)
declare half @llvm.fma.f16(half, half, half)
declare half @llvm.maximum.f16(half, half)
define half @fused_half(half %a, half %b) {
  %r = call half @llvm.fma.f16(half %a, half %b, half 0xH3E00)
  %m = call half @llvm.maximum.f16(half %r, half 0xH4000)
  ret half %m
}
define double @fused(double %a, double %b, double %c) {
  %r = call double @llvm.fma.f64(double %a, double %b, double %c)
  ret double %r
}
define float @fused_single(float %a, float %b, float %c) {
  %r = call float @llvm.fma.f32(float %a, float %b, float %c)
  ret float %r
}
define double @least(double %a, double %b) {
  %r = call double @llvm.minimum.f64(double %a, double %b)
  ret double %r
}
define double @greatest(double %a, double %b) {
  %r = call double @llvm.maximum.f64(double %a, double %b)
  ret double %r
}
define double @least_number(double %a, double %b) {
  %r = call double @llvm.minnum.f64(double %a, double %b)
  ret double %r
}
define double @greatest_number(double %a, double %b) {
  %r = call double @llvm.maxnum.f64(double %a, double %b)
  ret double %r
}
define double @signed_as(double %a, double %b) {
  %r = call double @llvm.copysign.f64(double %a, double %b)
  ret double %r
}
define half @to_even_half(half %a) {
  %r = call half @llvm.roundeven.f16(half %a)
  ret half %r
}
define float @to_even_single(float %a) {
  %r = call float @llvm.roundeven.f32(float %a)
  ret float %r
}
define double @to_even(double %a) {
  %r = call double @llvm.roundeven.f64(double %a)
  ret double %r
}
define double @toward_zero(double %a) {
  %r = call double @llvm.trunc.f64(double %a)
  ret double %r
}
define double @magnitude_root(double %a) {
  %m = call double @llvm.fabs.f64(double %a)
  %r = call double @llvm.sqrt.f64(double %m)
  ret double %r
}
define double @between(double %a) {
  %f = call double @llvm.floor.f64(double %a)
  %c = call double @llvm.ceil.f64(double %a)
  %r = fadd double %f, %c
  ret double %r
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  for (llvm::StringRef Spelling :
       {"__builtin_elementwise_fma(", "__builtin_elementwise_minimum(",
        "__builtin_elementwise_maximum(", "__builtin_elementwise_minimumnum(",
        "__builtin_elementwise_maximumnum(", "__builtin_elementwise_copysign(",
        "__builtin_elementwise_roundeven(", "__builtin_elementwise_trunc(",
        "__builtin_elementwise_abs(", "__builtin_elementwise_sqrt(",
        "__builtin_elementwise_floor(", "__builtin_elementwise_ceil("})
    EXPECT_NE(Text.find(Spelling.str()), std::string::npos)
        << Spelling.str() << "\n"
        << Text;
  for (auto Width : {"16", "32", "64"})
    EXPECT_NE(Text.find(std::string("neverd_llvm_roundeven_f") + Width + "("),
              std::string::npos)
        << Text;
  EXPECT_EQ(Text.find("llvm_x2E_"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("math.h"), std::string::npos) << Text;
  const std::string Source = Text + R"(
#include <fenv.h>
static uint64_t bits(double value) {
  uint64_t out;
  __builtin_memcpy(&out, &value, 8);
  return out;
}
int main(void) {
  /* The product 1 + 2^-26 + 2^-54 rounds to 1 + 2^-26 before the sum unless
     the two are fused. */
  volatile double a = 1.0 + 0x1p-27, c = -(1.0 + 0x1p-26);
  if (fused(a, a, c) != 0x1p-54) return 1;
  volatile float fa = 1.0f + 0x1p-12f, fc = -(1.0f + 0x1p-11f);
  if (fused_single(fa, fa, fc) != 0x1p-24f) return 2;
  volatile double nan = __builtin_nan(""), one = 1.0, zero = 0.0;
  const double negative_zero = -zero;
  /* minimum and maximum order the zeros and keep a NaN. */
  if (bits(least(zero, negative_zero)) != bits(-0.0)) return 3;
  if (bits(least(negative_zero, zero)) != bits(-0.0)) return 4;
  if (bits(greatest(negative_zero, zero)) != bits(0.0)) return 5;
  if (least(nan, one) == least(nan, one)) return 6;
  if (greatest(one, nan) == greatest(one, nan)) return 7;
  /* minnum and maxnum give the number. */
  if (least_number(nan, one) != 1.0 || least_number(one, nan) != 1.0) return 8;
  if (greatest_number(nan, one) != 1.0) return 9;
  if (bits(signed_as(one, negative_zero)) != bits(-1.0)) return 10;
  volatile double half = 2.5, odd = 3.5, down = -2.5;
  if (to_even(half) != 2.0 || to_even(odd) != 4.0 || to_even(down) != -2.0)
    return 11;
  if (toward_zero(down) != -2.0 || toward_zero(half) != 2.0) return 12;
  volatile double minus_nine = -9.0;
  if (magnitude_root(minus_nine) != 3.0) return 13;
  if (between(half) != 5.0) return 14;
  /* A half constant is a half: 1.5 * 2 + 1.5, then the greater of it and 2. */
  volatile _Float16 small = 1.5f16, two = 2.0f16;
  if (fused_half(small, two) != 4.5f16) return 15;
  const struct { double x, expected; } rounds[] = {
    {-4.5, -4}, {-3.5, -4}, {-2.5, -2}, {-1.5, -2}, {-0.5, -0.0},
    {-0.25, -0.0}, {-0.0, -0.0}, {0.0, 0.0}, {0.25, 0.0}, {0.5, 0.0},
    {1.5, 2}, {2.5, 2}, {3.5, 4}, {4.5, 4},
    {-__builtin_inf(), -__builtin_inf()}, {__builtin_inf(), __builtin_inf()}
  };
  const int modes[] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
  const int saved = fegetround();
  for (unsigned m = 0; m < sizeof(modes) / sizeof(*modes); ++m) {
    if (fesetround(modes[m])) return 16;
    for (unsigned i = 0; i < sizeof(rounds) / sizeof(*rounds); ++i) {
      volatile double x = rounds[i].x;
      uint64_t want = bits(rounds[i].expected);
      if (bits(to_even(x)) != want || bits(to_even_single((float)x)) != want ||
          bits(to_even_half((_Float16)x)) != want) return 17;
    }
    volatile double dtiny = -0x1p-1074, dmax = 0x1.fffffffffffffp1023;
    volatile float stiny = -0x1p-149f, smax = 0x1.fffffep127f;
    volatile _Float16 htiny = -0x1p-24f16, hmax = 65504.0f16;
    if (bits(to_even(dtiny)) != bits(-0.0) || to_even(dmax) != dmax ||
        bits(to_even_single(stiny)) != bits(-0.0) ||
        to_even_single(smax) != smax ||
        bits(to_even_half(htiny)) != bits(-0.0) ||
        to_even_half(hmax) != hmax) return 18;
    if (!__builtin_isnan(to_even(nan)) ||
        !__builtin_isnan(to_even_single((float)nan)) ||
        !__builtin_isnan(to_even_half((_Float16)nan))) return 19;
  }
  return fesetround(saved) != 0;
}
)";
  // An older compiler lacks some of these builtins, and one without the
  // half type cannot build the half operands.
  const auto Compiler = llvm::sys::findProgramByName("clang");
  if (!Compiler ||
      !neverd::test::compilerAccepts(
          *Compiler, "c",
          "double f(double a, double b) {\n"
          "  return __builtin_elementwise_minimum(\n"
          "      __builtin_elementwise_fma(a, b, a),\n"
          "      __builtin_elementwise_roundeven(b));\n"
          "}\n"
          "_Float16 h(_Float16 a) { return __builtin_elementwise_sqrt(a); }\n",
          {}))
    GTEST_SKIP() << "this Clang lacks the elementwise builtins the C spells";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization, false, {}, {},
                    /*LinkMath=*/true);
}

TEST(LLVMCIntrinsicSemantics, AnUnknownOperandOfATypeGenericBuiltinHasItsType) {
  // An undefined value prints as the integer zero whatever its type. A
  // type-generic builtin takes operands of one type, so each is cast to the
  // type the intrinsic takes, as the C library routine converted it.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare double @llvm.sqrt.f64(double)
declare double @llvm.fma.f64(double, double, double)
declare float @llvm.minimum.f32(float, float)
define double @root_of_nothing() {
  %r = call double @llvm.sqrt.f64(double undef)
  ret double %r
}
define double @fused_with_nothing(double %a) {
  %r = call double @llvm.fma.f64(double %a, double undef, double 1.5)
  ret double %r
}
define float @least_of_one(float %a) {
  %r = call float @llvm.minimum.f32(float %a, float undef)
  ret float %r
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  EXPECT_NE(Text.find("__builtin_elementwise_sqrt((double)("),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("__builtin_elementwise_minimum((float)("),
            std::string::npos)
      << Text;
  const auto Compiler = llvm::sys::findProgramByName("clang");
  if (!Compiler ||
      !neverd::test::compilerAccepts(
          *Compiler, "c",
          "float f(float a) { return __builtin_elementwise_minimum(a, a); }\n",
          {}))
    GTEST_SKIP() << "this Clang lacks the elementwise builtins the C spells";
  compileAndCheck(Text + "\nint main(void) { return 0; }\n", false, {}, "-O1",
                  false, {}, {}, /*LinkMath=*/true);
}

TEST(LLVMCIntrinsicSemantics,
     TargetOperationsPrintAsTheirBuiltinsAndIntrinsics) {
  // What an architecture's own intrinsic prints as: the compiler builtin
  // that makes the instruction, or the header intrinsic that names it.
  struct Case {
    Arch Architecture;
    const char *Triple;
    const char *IR;
    std::vector<const char *> Spellings;
  };
  const Case Cases[] = {
      {Arch::AArch64,
       "aarch64-linux-gnu",
       R"ir(
declare i64 @llvm.aarch64.get.fpsr()
declare void @llvm.aarch64.set.fpsr(i64)
declare i64 @llvm.aarch64.get.fpcr()
declare void @llvm.aarch64.set.fpcr(i64)
declare i32 @llvm.aarch64.fjcvtzs(double)
declare i32 @llvm.aarch64.crc32b(i32, i32)
declare i32 @llvm.aarch64.crc32cx(i32, i64)
declare i32 @llvm.aarch64.crypto.sha1h(i32)
define i64 @state(i64 %v, double %d, i32 %c) {
  %s = call i64 @llvm.aarch64.get.fpsr()
  call void @llvm.aarch64.set.fpsr(i64 %v)
  %m = call i64 @llvm.aarch64.get.fpcr()
  call void @llvm.aarch64.set.fpcr(i64 %s)
  %j = call i32 @llvm.aarch64.fjcvtzs(double %d)
  %b = call i32 @llvm.aarch64.crc32b(i32 %c, i32 %j)
  %x = call i32 @llvm.aarch64.crc32cx(i32 %b, i64 %m)
  %h = call i32 @llvm.aarch64.crypto.sha1h(i32 %x)
  %w = zext i32 %h to i64
  ret i64 %w
}
)ir",
       {"__builtin_arm_rsr64(\"fpsr\")", "__builtin_arm_wsr64(\"fpsr\", ",
        "__builtin_arm_rsr64(\"fpcr\")", "__builtin_arm_wsr64(\"fpcr\", ",
        "__builtin_arm_jcvt(", "__builtin_arm_crc32b(",
        "__builtin_arm_crc32cd(", "vsha1h_u32("}},
      {Arch::ARM,
       "armv7-linux-gnueabi",
       R"ir(
declare i32 @llvm.arm.crc32h(i32, i32)
declare i32 @llvm.arm.crc32cw(i32, i32)
declare i32 @llvm.arm.neon.sha1h(i32)
define i32 @steps(i32 %c, i32 %d) {
  call void asm sideeffect "clrex", "~{memory}"()
  %a = call i32 @llvm.arm.crc32h(i32 %c, i32 %d)
  %b = call i32 @llvm.arm.crc32cw(i32 %a, i32 %d)
  %h = call i32 @llvm.arm.neon.sha1h(i32 %b)
  ret i32 %h
}
)ir",
       {"__builtin_arm_clrex()", "__builtin_arm_crc32h(",
        "__builtin_arm_crc32cw(", "vsha1h_u32("}},
      {Arch::X64,
       "x86_64-linux-gnu",
       R"ir(
declare i32 @llvm.x86.sse42.crc32.32.8(i32, i8)
declare i64 @llvm.x86.sse42.crc32.64.64(i64, i64)
define i64 @steps(i32 %c, i8 %d, i64 %q) {
  %a = call i32 @llvm.x86.sse42.crc32.32.8(i32 %c, i8 %d)
  %w = zext i32 %a to i64
  %b = call i64 @llvm.x86.sse42.crc32.64.64(i64 %w, i64 %q)
  ret i64 %b
}
)ir",
       {"_mm_crc32_u8(", "_mm_crc32_u64("}}};
  for (const Case &Target : Cases) {
    SCOPED_TRACE(Target.Triple);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(Target.IR, Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setTargetTriple(llvm::Triple(Target.Triple));
    CEmitterOptions Options;
    Options.TheArch = Target.Architecture;
    Options.EmitIncludes = false;
    std::vector<CEmitterOptions::RefusedDefinition> Refused;
    Options.RefusedDefinitions = &Refused;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
    EXPECT_TRUE(Refused.empty()) << Refused.front().Reason;
    for (const char *Spelling : Target.Spellings)
      EXPECT_NE(Text.find(Spelling), std::string::npos) << Spelling << "\n"
                                                        << Text;
    EXPECT_EQ(Text.find("llvm_"), std::string::npos) << Text;
  }
}

TEST(LLVMCIntrinsicSemantics, AnIntrinsicWithNoCSpellingRefusesItsFunction) {
  // The sanitized name of an LLVM intrinsic declares nothing, so a call to
  // it would not compile. The function that needs it is left out by name,
  // whether the call is a statement or part of an expression.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
declare double @llvm.exp.f64(double)
declare void @llvm.pseudoprobe(i64, i64, i32, i64)
define i64 @kept(i64 %x) {
  %r = add i64 %x, 1
  ret i64 %r
}
define double @unspelled(double %x) {
  %r = call double @llvm.exp.f64(double %x)
  ret double %r
}
define double @unspelled_twice(double %x, ptr %out) {
  %r = call double @llvm.exp.f64(double %x)
  store double %r, ptr %out
  ret double %r
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.EmitIncludes = false;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  Options.RefusedDefinitions = &Refused;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  ASSERT_EQ(Refused.size(), 2u) << Text;
  for (const auto &Definition : Refused)
    EXPECT_EQ(Definition.Reason,
              "LLVM intrinsic has no C spelling: llvm.exp.f64");
  EXPECT_EQ(Text.find("llvm_exp"), std::string::npos) << Text;
  EXPECT_NE(Text.find("kept("), std::string::npos) << Text;
  // Text that cannot name what it leaves out is read, not built, and names
  // the intrinsic instead: a unit without the list, and one function alone.
  Options.RefusedDefinitions = nullptr;
  std::string Unit;
  llvm::raw_string_ostream UnitOS(Unit);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, UnitOS, Options));
  EXPECT_NE(Unit.find("llvm_exp_f64("), std::string::npos) << Unit;
  std::string Shown;
  llvm::raw_string_ostream ShownOS(Shown);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, ShownOS, Options, nullptr, nullptr,
                                  Module->getFunction("unspelled")));
  EXPECT_NE(Shown.find("llvm_exp_f64("), std::string::npos) << Shown;
}

TEST(LLVMCIntrinsicSemantics, UnsignedSaturationRejectsMismatchedOperands) {
  llvm::LLVMContext Context;
  llvm::Module Module("malformed-saturation", Context);
  llvm::IRBuilder<> Builder(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getInt8Ty(),
                              {Builder.getInt8Ty(), Builder.getInt16Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "bad_saturation", Module);
  auto *Malformed = llvm::Function::Create(Function->getFunctionType(),
                                           llvm::GlobalValue::ExternalLinkage,
                                           "llvm.uadd.sat.i8", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  Builder.CreateRet(Builder.CreateCall(
      Malformed, {Function->getArg(0), Function->getArg(1)}));
  std::string Text;
  llvm::raw_string_ostream Output(Text);
  EXPECT_THROW(LLVMCEmitter().emit(Module, Output, {}), std::runtime_error);
}

TEST(LLVMCIntrinsicSemantics, UnsignedSaturationRejectsMismatchedCallsite) {
  llvm::LLVMContext Context;
  llvm::Module Module("mismatched-saturation-callsite", Context);
  llvm::IRBuilder<> Builder(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(Builder.getInt16Ty(),
                              {Builder.getInt8Ty(), Builder.getInt8Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "bad_saturation", Module);
  auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
      &Module, llvm::Intrinsic::uadd_sat, {Builder.getInt8Ty()});
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
  // Opaque pointers permit constructing this malformed call, for which
  // getCalledFunction() returns null rather than the known declaration.
  auto *Call = Builder.CreateCall(Function->getFunctionType(), Intrinsic,
                                  {Function->getArg(0), Function->getArg(1)});
  ASSERT_EQ(Call->getCalledFunction(), nullptr);
  Builder.CreateRet(Call);
  std::string Text;
  llvm::raw_string_ostream Output(Text);
  EXPECT_THROW(LLVMCEmitter().emit(Module, Output, {}), std::runtime_error);
}

TEST(LLVMCIntrinsicSemantics, SingleUseCallsKeepEffectsAndExecutionPaths) {
  llvm::LLVMContext Context;
  llvm::Module Module("ordered-calls", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Word = Builder.getInt64Ty();
  auto Producer = Module.getOrInsertFunction("next_value", Word, Word);
  auto Consumer =
      Module.getOrInsertFunction("combine_values", Word, Word, Word);
  auto Read = Module.getOrInsertFunction("read_cell", Word, Builder.getPtrTy());

  auto *Pair = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word, Word}, false),
      llvm::GlobalValue::ExternalLinkage, "ordered_pair", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Pair));
  auto *Left = Builder.CreateCall(Producer, {Pair->getArg(0)});
  auto *Right = Builder.CreateCall(Producer, {Pair->getArg(1)});
  Builder.CreateRet(Builder.CreateAdd(
      Builder.CreateCall(Consumer, {Left, Right}), Builder.getInt64(1)));

  auto *Memory = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Builder.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "read_before_store", Module);
  Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Memory));
  auto *ReadBefore = Builder.CreateCall(Read, {Memory->getArg(0)});
  Builder.CreateStore(Builder.getInt64(7), Memory->getArg(0));
  Builder.CreateRet(Builder.CreateAdd(ReadBefore, Builder.getInt64(1)));

  auto *Conditional = llvm::Function::Create(
      llvm::FunctionType::get(Word, {Word}, false),
      llvm::GlobalValue::ExternalLinkage, "call_before_branch", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", Conditional);
  auto *Then = llvm::BasicBlock::Create(Context, "then", Conditional);
  auto *Else = llvm::BasicBlock::Create(Context, "else", Conditional);
  Builder.SetInsertPoint(Entry);
  auto *Always = Builder.CreateCall(Producer, {Conditional->getArg(0)});
  Builder.CreateCondBr(
      Builder.CreateICmpNE(Conditional->getArg(0), Builder.getInt64(0)), Then,
      Else);
  Builder.SetInsertPoint(Then);
  Builder.CreateRet(Builder.CreateAdd(Always, Builder.getInt64(1)));
  Builder.SetInsertPoint(Else);
  Builder.CreateRet(Builder.getInt64(99));

  const std::string Text = emit(Module);
  llvm::SmallVector<llvm::StringRef, 64> Lines;
  llvm::StringRef(Text).split(Lines, '\n');
  for (llvm::StringRef Line : Lines) {
    const auto First = Line.find("next_value(");
    if (First != llvm::StringRef::npos)
      EXPECT_EQ(Line.find("next_value(", First + 1), llvm::StringRef::npos)
          << Line.str();
  }
  const std::string Source =
      "#include <stdint.h>\n#include <stdbool.h>\n" + Text + R"(
static unsigned calls;
static uint64_t observed[2];
uint64_t next_value(uint64_t value) {
  if (calls < 2) observed[calls] = value;
  ++calls;
  return value;
}
uint64_t combine_values(uint64_t left, uint64_t right) {
  if (calls != 2 || observed[0] != left || observed[1] != right) return 999;
  return left * 10 + right;
}
uint64_t read_cell(void *pointer) { return *(uint64_t *)pointer; }
int main(void) {
  calls = 0;
  if (ordered_pair(3, 5) != 36 || calls != 2) return 1;
  uint64_t cell = 41;
  if (read_before_store(&cell) != 42 || cell != 7) return 2;
  for (uint64_t value = 0; value < 2; ++value) {
    calls = 0;
    if (call_before_branch(value) != (value ? value + 1 : 99) ||
        calls != 1 || observed[0] != value) return 3;
  }
  return 0;
}
)";
  for (llvm::StringRef Optimization : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Optimization);
}

TEST(LLVMCIntrinsicSemantics, RepStosFrameBufferSharesBackingWithIndexedLoads) {
  std::string Source = "#include <stdint.h>\n";
  for (bool Backward : {false, true}) {
    llvm::LLVMContext C;
    llvm::Module M("frame-stos", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<llvm::NoFolder> B(C);
    const std::string Name = Backward ? "frame_fill_backward" : "frame_fill";
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(),
                                {B.getInt64Ty(), B.getInt64Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, Name, M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
    auto *Frame = B.CreateAlloca(llvm::ArrayType::get(B.getInt8Ty(), 160),
                                 nullptr, "frame");
    auto Addr = [&](uint64_t Offset) {
      return B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(Offset));
    };
    B.CreateGEP(B.getInt8Ty(), Frame, B.getInt64(144), "frame_end");
    B.CreateStore(B.getInt8(0xCC), Addr(79));
    B.CreateStore(B.getInt8(0xDD), Addr(144));
    B.CreateStore(B.getInt8(0), Addr(80));
    auto *RetTy = llvm::StructType::get(C, {B.getInt64Ty(), B.getInt64Ty()});
    auto *AsmTy = llvm::FunctionType::get(
        RetTy, {B.getInt64Ty(), B.getInt64Ty(), B.getInt8Ty()}, false);
    auto *IA = llvm::InlineAsm::get(
        AsmTy, Backward ? "std\n\trep stosb\n\tcld" : "rep stosb",
        "={di},={cx},0,1,{ax},~{memory},~{dirflag},~{flags}", true);
    B.CreateCall(IA,
                 {B.CreatePtrToInt(Addr(Backward ? 143 : 80), B.getInt64Ty()),
                  F->getArg(1), B.getInt8(0x5A)});
    auto *Indexed = B.CreateGEP(B.getInt8Ty(), Frame,
                                B.CreateAdd(F->getArg(0), B.getInt64(80)));
    auto Load = [&](llvm::Value *Ptr) {
      return B.CreateZExt(B.CreateLoad(B.getInt8Ty(), Ptr), B.getInt32Ty());
    };
    auto *Result =
        B.CreateOr(Load(Indexed), B.CreateShl(Load(Addr(80)), B.getInt32(8)));
    Result = B.CreateOr(Result, B.CreateShl(Load(Addr(79)), B.getInt32(16)));
    Result = B.CreateOr(Result, B.CreateShl(Load(Addr(144)), B.getInt32(24)));
    B.CreateRet(Result);
    const std::string Text = emit(M);
    EXPECT_EQ(Text.find("&var_"), std::string::npos) << Text;
    Source += Text;
  }
  Source += "int main(void) { for(uint64_t i=0;i<64;++i) { "
            "if(frame_fill(i,64)!=0xDDCC5A5Au) return 1; "
            "if(frame_fill_backward(i,64)!=0xDDCC5A5Au) return 2; "
            "} return 0; }\n";
  compileAndCheck(Source);
}

TEST(LLVMCIntrinsicSemantics, RepStosForwardBackwardDynamicAndZeroCount) {
  std::string Source = "#include <stdint.h>\n";
  for (unsigned Bytes : {1u, 2u, 4u, 8u}) {
    for (auto Dir :
         {X86RepStos::Forward, X86RepStos::Backward, X86RepStos::Dynamic}) {
      const std::string Name =
          "fill" + std::to_string(Bytes) + "_" + std::to_string(Dir);
      StosFixture F(Bytes, Dir, Name);
      ASSERT_TRUE(classifyX86RepStos(Arch::X64, *F.Call));
      Source += emit(F.M);
    }
  }
  Source += "int main(void) { unsigned char data[80];\n";
  for (unsigned Bytes : {1u, 2u, 4u, 8u}) {
    for (auto Dir :
         {X86RepStos::Forward, X86RepStos::Backward, X86RepStos::Dynamic}) {
      for (bool Backward : {false, true}) {
        if (Dir != X86RepStos::Dynamic &&
            Backward != (Dir == X86RepStos::Backward))
          continue;
        const std::string Name =
            "fill" + std::to_string(Bytes) + "_" + std::to_string(Dir);
        const std::string Df =
            Dir == X86RepStos::Dynamic ? (Backward ? ",7" : ",0") : "";
        const unsigned Start = 8 + (Backward ? 3 * Bytes : 0);
        Source += "for (unsigned i=0;i<80;++i) data[i]=0xCC;\n";
        Source += Name + "((uintptr_t)&data[" + std::to_string(Start) +
                  "],4,(uint" + std::to_string(Bytes * 8) +
                  "_t)0x8877665544332211ULL" + Df + ");\n";
        Source += "for (unsigned i=0;i<80;++i) { unsigned char expected=0xCC; "
                  "if(i>=8 && i<" +
                  std::to_string(8 + 4 * Bytes) +
                  ") "
                  "expected=(unsigned char)(0x8877665544332211ULL >> (((i-8)%" +
                  std::to_string(Bytes) +
                  ")*8)); if(data[i]!=expected)return 1; }\n";
        Source += Name + "(0,0,0" + Df + ");\n";
      }
    }
  }
  Source += "return 0;}\n";
  compileAndCheck(Source);
}

TEST(LLVMCIntrinsicSemantics, RepStosRejectsUnprovedContracts) {
  for (unsigned Variant = 0; Variant < 3; ++Variant) {
    StosFixture F(1, X86RepStos::Dynamic, "bad_fill", Variant == 0,
                  Variant == 1, Variant == 2);
    EXPECT_FALSE(classifyX86RepStos(Arch::X64, *F.Call));
    EXPECT_DEATH((void)emit(F.M),
                 "unsupported REP STOS inline assembly contract");
  }
}

TEST(LLVMCIntrinsicSemantics, RepMovsForwardBackwardDynamicAndOverlap) {
  // copy<bytes>_<dir>(source, destination, count[, df]) moves count
  // elements, the way the processor does: an element is read whole before it
  // is written, and a forward byte copy one byte up repeats the first byte.
  std::string Source = "#include <stdint.h>\n";
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (auto Dir :
         {X86RepMovs::Forward, X86RepMovs::Backward, X86RepMovs::Dynamic}) {
      const std::string Name =
          "copy" + std::to_string(Bytes) + "_" + std::to_string(Dir);
      MovsFixture F(Bytes, Dir, Name);
      ASSERT_TRUE(classifyX86RepMovs(Arch::X64, *F.Call));
      Source += emit(F.M);
    }
  Source += R"c(
static unsigned char data[96];
static void reset(void) {
  for (unsigned i = 0; i < 96; ++i)
    data[i] = (unsigned char)i;
}
static int expect(unsigned from, unsigned to, unsigned bytes, int backward) {
  /* bytes moved from data[from] to data[to] as the processor moves them */
  unsigned char model[96];
  for (unsigned i = 0; i < 96; ++i)
    model[i] = (unsigned char)i;
  for (unsigned e = 0; e < 4; ++e) {
    unsigned at = backward ? 3 - e : e;
    unsigned char element[8];
    for (unsigned b = 0; b < bytes; ++b)
      element[b] = model[from + at * bytes + b];
    for (unsigned b = 0; b < bytes; ++b)
      model[to + at * bytes + b] = element[b];
  }
  for (unsigned i = 0; i < 96; ++i)
    if (data[i] != model[i])
      return 0;
  return 1;
}
int main(void) {
)c";
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (auto Dir :
         {X86RepMovs::Forward, X86RepMovs::Backward, X86RepMovs::Dynamic})
      for (bool Backward : {false, true}) {
        if (Dir != X86RepMovs::Dynamic &&
            Backward != (Dir == X86RepMovs::Backward))
          continue;
        const std::string Name =
            "copy" + std::to_string(Bytes) + "_" + std::to_string(Dir);
        const std::string Df =
            Dir == X86RepMovs::Dynamic ? (Backward ? ",1" : ",0") : "";
        // Disjoint, then overlapping by one byte upward.
        for (unsigned To : {48u, 9u}) {
          const unsigned From = 8;
          const unsigned Start = Backward ? 3 * Bytes : 0;
          Source += "reset(); " + Name + "((uintptr_t)&data[" +
                    std::to_string(From + Start) + "],(uintptr_t)&data[" +
                    std::to_string(To + Start) + "],4" + Df + ");\n";
          Source += "if (!expect(" + std::to_string(From) + "," +
                    std::to_string(To) + "," + std::to_string(Bytes) + "," +
                    (Backward ? "1" : "0") + ")) return 1;\n";
        }
        Source += Name + "(0,0,0" + Df + ");\n";
      }
  Source += "return 0;}\n";
  compileAndCheck(Source);
}

TEST(LLVMCIntrinsicSemantics, RepMovsRejectsUnprovedContracts) {
  for (unsigned Variant = 0; Variant < 3; ++Variant) {
    MovsFixture F(1, X86RepMovs::Dynamic, "bad_copy", Variant == 0,
                  Variant == 1, Variant == 2);
    EXPECT_FALSE(classifyX86RepMovs(Arch::X64, *F.Call));
    EXPECT_DEATH((void)emit(F.M),
                 "unsupported REP MOVS inline assembly contract");
  }
}

TEST(LLVMCIntrinsicSemantics,
     TimestampPairRetainsUnusedReadsAndChecksContracts) {
  for (bool Live : {false, true})
    for (unsigned Mutation = 0; Mutation != 5; ++Mutation) {
      llvm::LLVMContext C;
      llvm::Module M("rdtscp", C);
      M.setDataLayout("e-p:64:64-i64:64");
      llvm::IRBuilder<> B(C);
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(B.getVoidTy(), false),
          llvm::GlobalValue::ExternalLinkage, "sample", M);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
      auto *Native = llvm::Intrinsic::getOrInsertDeclaration(
          &M, llvm::Intrinsic::x86_rdtscp);
      auto *Call = B.CreateCall(Native);
      B.CreateRetVoid();
      switch (Mutation) {
      case 1:
        Call->setMemoryEffects(llvm::MemoryEffects::none());
        break;
      case 2:
        Call->setCallingConv(llvm::CallingConv::Fast);
        break;
      case 3:
        Call->addFnAttr(llvm::Attribute::Speculatable);
        break;
      case 4:
        Call->addFnAttr(llvm::Attribute::NoReturn);
        break;
      }
      if (Mutation) {
        EXPECT_THROW(renderX86TimestampCall(Arch::X64, *Call, "answer", Live),
                     std::invalid_argument);
        continue;
      }
      const auto Rendered =
          renderX86TimestampCall(Arch::X64, *Call, "answer", Live);
      ASSERT_TRUE(Rendered);
      EXPECT_NE(Rendered->Code.find("__rdtscp(&"), std::string::npos);
      EXPECT_EQ(Rendered->Code.find("llvm_x86_rdtscp"), std::string::npos);
      EXPECT_THROW(renderX86TimestampCall(Arch::AArch64, *Call, "answer", Live),
                   std::invalid_argument);
      if (Live) {
        EXPECT_NE(Rendered->Code.find("answer.field_0"), std::string::npos);
        EXPECT_NE(Rendered->Code.find("answer.field_1"), std::string::npos);
      } else {
        const auto Source = emit(M);
        EXPECT_NE(Source.find("__rdtscp(&"), std::string::npos);
        compileAndCheck("#include <stdint.h>\n#include <x86intrin.h>\n" +
                            Source + "\nint main(void) { sample(); return 0; }",
                        false, {}, "-O2");
      }
    }
}

TEST(LLVMCIntrinsicSemantics,
     LocalAddressKeepsTargetIntrinsicAndInitializesResult) {
  llvm::LLVMContext C;
  llvm::Module M("localaddress", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Fn =
      llvm::Function::Create(llvm::FunctionType::get(B.getVoidTy(), false),
                             llvm::GlobalValue::ExternalLinkage, "parent", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Address = B.CreateCall(llvm::Intrinsic::getOrInsertDeclaration(
      &M, llvm::Intrinsic::localaddress));
  auto Consume =
      M.getOrInsertFunction("use_parent", B.getVoidTy(), B.getPtrTy());
  B.CreateCall(Consume, {Address});
  B.CreateRetVoid();
  const auto Text = emit(M);
  EXPECT_NE(Text.find("__asm__(\"llvm.localaddress\")"), std::string::npos)
      << Text;
  compileAndCheck(Text, true);
}

TEST(LLVMCIntrinsicSemantics, ReturnSlotAddressTracksTheCompiledFrame) {
#if !defined(__x86_64__) && !defined(_M_X64)
  GTEST_SKIP() << "the return-slot execution control requires x64";
#endif
  llvm::LLVMContext C;
  llvm::Module M("return_slot", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "slot_matches", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Storage = B.CreateAlloca(B.getInt8Ty(), Fn->getArg(0));
  Storage->setAlignment(llvm::Align(64));
  B.CreateStore(B.getInt8(37), Storage)->setVolatile(true);
  auto *Last = B.CreateGEP(B.getInt8Ty(), Storage,
                           B.CreateSub(Fn->getArg(0), B.getInt64(1)));
  B.CreateStore(B.getInt8(37), Last)->setVolatile(true);
  auto *Address = B.CreateIntrinsic(llvm::Intrinsic::addressofreturnaddress,
                                    {B.getPtrTy()}, {});
  auto *Expected = B.CreateIntrinsic(llvm::Intrinsic::returnaddress,
                                     {B.getPtrTy()}, {B.getInt32(0)});
  auto *Actual = B.CreateLoad(B.getInt64Ty(), Address);
  auto *Marker = B.CreateLoad(B.getInt8Ty(), Last);
  Marker->setVolatile(true);
  B.CreateRet(B.CreateZExt(
      B.CreateAnd(
          B.CreateICmpEQ(Actual, B.CreatePtrToInt(Expected, B.getInt64Ty())),
          B.CreateICmpEQ(Marker, B.getInt8(37))),
      B.getInt64Ty()));
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  const auto Text = "#include <stdint.h>\n" + emit(M) + R"C(
int main(void) {
  for (unsigned n = 1; n <= 96; ++n)
    if (!slot_matches(n)) return 1;
  return 0;
}
)C";
  for (auto Optimization : {"-O0", "-O2"})
    for (auto Frame : {"-fomit-frame-pointer", "-fno-omit-frame-pointer"})
      compileAndCheck(Text, false, {}, Optimization, true, {}, {Frame});
}

TEST(LLVMCIntrinsicSemantics, ReturnSlotAddressRejectsUnrepresentedTargets) {
  for (auto Architecture : {Arch::X86, Arch::X64, Arch::AArch64})
    for (unsigned Space : {0u, 1u}) {
      SCOPED_TRACE(testing::Message()
                   << unsigned(Architecture) << '/' << Space);
      llvm::LLVMContext C;
      llvm::Module M("return_slot", C);
      M.setDataLayout(Architecture == Arch::X86 ? "e-p:32:32" : "e-p:64:64");
      llvm::IRBuilder<> B(C);
      auto *Pointer = B.getPtrTy(Space);
      auto *Fn = llvm::Function::Create(llvm::FunctionType::get(Pointer, false),
                                        llvm::GlobalValue::ExternalLinkage,
                                        "get_slot", M);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
      B.CreateRet(B.CreateIntrinsic(llvm::Intrinsic::addressofreturnaddress,
                                    {Pointer}, {}));
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      std::string Text;
      llvm::raw_string_ostream Output(Text);
      if (Space || Architecture == Arch::AArch64)
        EXPECT_THROW(LLVMCEmitter().emit(M, Output, Options),
                     std::invalid_argument);
      else {
        ASSERT_TRUE(LLVMCEmitter().emit(M, Output, Options));
        EXPECT_NE(Text.find("llvm.addressofreturnaddress.p0"),
                  std::string::npos);
      }
    }
}

TEST(LLVMCIntrinsicSemantics, IntegerAddressAdditionUsesIntegerArithmetic) {
  llvm::LLVMContext C;
  llvm::Module M("address-add", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy(), B.getInt64Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "add_address", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Address = B.CreatePtrToInt(Fn->getArg(0), B.getInt64Ty());
  auto *Added = B.CreateAdd(Address, Fn->getArg(1));
  // Two uses force the addition to remain a statement in the C output.
  auto Sink =
      M.getOrInsertFunction("use_integer", B.getVoidTy(), B.getInt64Ty());
  B.CreateCall(Sink, {Added});
  B.CreateRet(Added);
  const auto Text = emit(M);
  compileAndCheck("#include <stdint.h>\n" + Text +
                  "void use_integer(uint64_t x) {(void)x;}\n"
                  "int main(void) {char b[8]; return add_address(b, "
                  "UINT64_MAX) != (uintptr_t)b-1;}\n");
}

TEST(LLVMCIntrinsicSemantics, ConstantRotateGuardsUseActualIntegerWidths) {
  llvm::LLVMContext C;
  llvm::Module M("rotate-guards", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "rotate_guard", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto Shift = [&](unsigned Count, bool Left) {
    auto *Home = B.CreateAlloca(B.getInt64Ty());
    B.CreateStore(B.getInt64(Count), Home);
    auto *N = B.CreateLoad(B.getInt64Ty(), Home);
    auto *Masked = B.CreateURem(N, B.getInt64(64));
    auto *Value = Left ? B.CreateShl(Fn->getArg(0), Masked)
                       : B.CreateLShr(Fn->getArg(0), Masked);
    return B.CreateSelect(B.CreateICmpULT(N, B.getInt64(64)), Value,
                          B.getInt64(0));
  };
  auto *Rotated = B.CreateOr(Shift(16, true), Shift(48, false));
  // i8 255 is negative only for signed comparison; zext must retain 255.
  auto *Unsigned = B.CreateICmpULT(B.getInt8(255), B.getInt8(1));
  auto *Signed = B.CreateICmpSLT(B.getInt8(255), B.getInt8(1));
  auto *Extended = B.CreateICmpEQ(B.CreateZExt(B.getInt8(255), B.getInt64Ty()),
                                  B.getInt64(255));
  auto *Wrapped =
      B.CreateICmpEQ(B.CreateAdd(B.getInt8(255), B.getInt8(1)), B.getInt8(0));
  auto *Correct = B.CreateAnd(B.CreateAnd(B.CreateNot(Unsigned), Signed),
                              B.CreateAnd(Extended, Wrapped));
  B.CreateRet(B.CreateSelect(Correct, Rotated, B.getInt64(0)));
  const auto Text = emit(M);
  EXPECT_EQ(Text.find(" % "), std::string::npos) << Text;
  EXPECT_EQ(Text.find(" ? "), std::string::npos) << Text;
  compileAndCheck(
      "#include <stdint.h>\n" + Text +
      "int main(void) { uint64_t a[]={0,1,0x8000000000000001ULL,UINT64_MAX};"
      "for(unsigned i=0;i<4;++i)if(rotate_guard(a[i])!=((a[i]<<16)|(a[i]>>48)))"
      "return 1; return 0;}\n");
}

TEST(LLVMCIntrinsicSemantics, ConstantSelectPreservesCallAndVolatileProducer) {
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    llvm::LLVMContext C;
    llvm::Module M("select-effects", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<llvm::NoFolder> B(C);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy(), B.getInt1Ty()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "select_effects", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
    auto Callee = M.getOrInsertFunction("tick", B.getInt64Ty());
    auto *Called = B.CreateCall(Callee);
    auto *Loaded = B.CreateLoad(B.getInt64Ty(), Fn->getArg(0));
    Loaded->setVolatile(Mode != 1);
    if (Mode != 0)
      Loaded->setAtomic(Mode == 1
                            ? llvm::AtomicOrdering::Acquire
                            : llvm::AtomicOrdering::SequentiallyConsistent);
    auto *Chosen = B.CreateSelect(B.CreateICmpULT(B.getInt8(255), B.getInt8(1)),
                                  Called, Loaded);
    B.CreateRet(B.CreateSelect(Fn->getArg(1), Chosen, B.getInt64(9)));
    const auto Text = emit(M);
    EXPECT_NE(Text.find("tick()"), std::string::npos) << Text;
    if (Mode != 1)
      EXPECT_NE(Text.find("volatile"), std::string::npos) << Text;
    if (Mode != 0) {
      EXPECT_NE(Text.find("__atomic_load("), std::string::npos) << Text;
      EXPECT_NE(Text.find(Mode == 1 ? "__ATOMIC_ACQUIRE" : "__ATOMIC_SEQ_CST"),
                std::string::npos)
          << Text;
    }
    EXPECT_NE(Text.find(" ? "), std::string::npos) << Text;
    compileAndCheck("#include <stdint.h>\n#include <stdbool.h>\n" + Text +
                    "static int calls; uint64_t tick(void) {++calls;return 3;}"
                    "int main(void) { uint64_t x=17; "
                    "if(select_effects(&x,1)!=17 || calls!=1)"
                    "return 1; if(select_effects(&x,0)!=9 || calls!=2)return "
                    "2;return 0;}\n");
  }
}

TEST(LLVMCIntrinsicSemantics, VolatileAndAtomicPointerLoadsQualifyTheSlot) {
  for (unsigned Mode = 0; Mode < 3; ++Mode) {
    SCOPED_TRACE(Mode);
    llvm::LLVMContext C;
    llvm::Module M("pointer-load", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getPtrTy(), {B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, "read_pointer", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
    auto *Loaded = B.CreateLoad(B.getPtrTy(), Fn->getArg(0));
    Loaded->setVolatile(Mode != 1);
    if (Mode != 0)
      Loaded->setAtomic(Mode == 1
                            ? llvm::AtomicOrdering::Acquire
                            : llvm::AtomicOrdering::SequentiallyConsistent);
    B.CreateRet(Loaded);
    const auto Text = emit(M);
    if (Mode != 1)
      EXPECT_NE(Text.find("void* volatile*"), std::string::npos) << Text;
    compileAndCheck(
        "#include <stdint.h>\n" + Text +
        "int main(void) {int x=7;void *p=&x;return read_pointer(&p)!=&x;}\n");
  }
}

TEST(LLVMCIntrinsicSemantics, ShortCircuitKeepsTheSecondReadConditional) {
  llvm::LLVMContext C;
  llvm::Module M("conditional-load", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy(), B.getPtrTy()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "test_both", M);
  auto *First = llvm::BasicBlock::Create(C, "first", Fn);
  auto *Second = llvm::BasicBlock::Create(C, "second", Fn);
  auto *Hit = llvm::BasicBlock::Create(C, "hit", Fn);
  auto *Miss = llvm::BasicBlock::Create(C, "miss", Fn);
  auto *Exit = llvm::BasicBlock::Create(C, "exit", Fn);
  B.SetInsertPoint(First);
  auto *A = B.CreateLoad(B.getInt32Ty(), Fn->getArg(0), true);
  B.CreateCondBr(B.CreateIsNull(A), Second, Miss);
  B.SetInsertPoint(Second);
  auto *D = B.CreateLoad(B.getInt32Ty(), Fn->getArg(1), true);
  B.CreateCondBr(B.CreateIsNull(D), Hit, Miss);
  for (auto *Arm : {Hit, Miss}) {
    B.SetInsertPoint(Arm);
    B.CreateCall(M.getOrInsertFunction(Arm->getName(), B.getVoidTy()));
    B.CreateBr(Exit);
  }
  B.SetInsertPoint(Exit);
  B.CreateRetVoid();
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  const auto Source = "#include <stdint.h>\n" + emit(M) + R"(
static unsigned hits, misses;
void hit(void) { ++hits; }
void miss(void) { ++misses; }
int main(void) {
  uint32_t a = 1, b = 0;
  test_both(&a, 0);
  test_both(&b, &a);
  test_both(&b, &b);
  return hits != 1 || misses != 2;
}
)";
  compileAndCheck(Source, false, {}, "-O2", false, {},
                  {"-Werror=uninitialized"});
}

TEST(LLVMCIntrinsicSemantics, UnusedObservableLoadKeepsConditionalBlock) {
  for (bool Atomic : {false, true}) {
    SCOPED_TRACE(Atomic);
    llvm::LLVMContext C;
    llvm::Module M("unused-observable-load", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {B.getPtrTy(), B.getInt1Ty()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "conditional_read", M);
    auto *Entry = llvm::BasicBlock::Create(C, "entry", Fn);
    auto *Probe = llvm::BasicBlock::Create(C, "probe", Fn);
    auto *Join = llvm::BasicBlock::Create(C, "join", Fn);
    B.SetInsertPoint(Entry);
    B.CreateCondBr(Fn->getArg(1), Probe, Join);
    B.SetInsertPoint(Probe);
    auto *Loaded = B.CreateLoad(B.getInt32Ty(), Fn->getArg(0), "observed");
    if (Atomic)
      Loaded->setAtomic(llvm::AtomicOrdering::Acquire);
    else
      Loaded->setVolatile(true);
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    B.CreateRet(B.getInt32(7));
    const auto Text = "#include <stdint.h>\n" + emit(M);
    // Windows C may strengthen a volatile read to an atomic acquire read.
    compileAndCheck(
        Text, true,
        Atomic ? std::vector<llvm::StringRef>{"load atomic", " acquire"}
               : std::vector<llvm::StringRef>{"volatile i32"});
    compileAndCheck(
        Text + "int main(void){uint32_t x=1;return "
               "conditional_read(0,0)!=7 || conditional_read(&x,1)!=7;}\n");
  }
}

struct ObservableFieldDebug final : NullDebugContext {
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    if (Address != 0x1000)
      return std::nullopt;
    auto Record = NdType::makeNamedRecord("ObservedRecord", 8);
    Record->FieldDisplayNames = {"bits"};
    Record->FieldDisplayOffsets = {4};
    Record->FieldDisplayTypes = {NdType::makeInt(4, false)};
    FunctionSym F;
    F.Name = "read_then_clear";
    F.Addr = Address;
    F.Params = {{"this", NdType::makePtr(Record)}};
    return F;
  }
  bool hasInfo() const override { return true; }
};

TEST(LLVMCIntrinsicSemantics, ObservableFieldCastUsesCapturedValue) {
  for (bool Atomic : {false, true}) {
    SCOPED_TRACE(Atomic);
    llvm::LLVMContext C;
    llvm::Module M("observable-field", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<llvm::NoFolder> B(C);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, "read_then_clear", M);
    rewrite_source::setOriginalVA(*Fn, 0x1000);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
    auto *Ptr = B.CreateGEP(B.getInt8Ty(), Fn->getArg(0), B.getInt64(4));
    auto *Loaded = B.CreateLoad(B.getInt32Ty(), Ptr, "observed_field");
    if (Atomic)
      Loaded->setAtomic(llvm::AtomicOrdering::Acquire);
    else
      Loaded->setVolatile(true);
    B.CreateStore(B.getInt32(0), Ptr);
    B.CreateRet(B.CreateSExt(Loaded, B.getInt64Ty()));
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    CEmitterOptions Options;
    Options.EmitIncludes = false;
    ObservableFieldDebug Debug;
    ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options, &Debug));
    compileAndCheck(
        "#include <stdint.h>\n"
        "typedef struct {uint32_t pad,bits;} ObservedRecord;\n" +
        Text +
        "int main(void){ObservedRecord r={0,0x80000001u};return "
        "read_then_clear(&r)!=UINT64_C(0xffffffff80000001) || r.bits!=0;}\n");
  }
}

TEST(LLVMCIntrinsicSemantics, ObservableReadonlyImageLoadKeepsDeclaration) {
  for (bool Only : {false, true}) {
    for (bool Atomic : {false, true}) {
      SCOPED_TRACE(Only);
      SCOPED_TRACE(Atomic);
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Bits = Bitness::Bits64;
      Image.Base = 0x1000;
      Segment Data;
      Data.VA = 0x2000;
      Data.Size = 4;
      Data.FileSz = 4;
      Data.Flags = SegmentFlags::Readable;
      Data.Data = {17, 0, 0, 0};
      Image.Segments.push_back(Data);
      llvm::LLVMContext C;
      llvm::Module M("readonly-observable", C);
      M.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(C);
      auto *Global = new llvm::GlobalVariable(
          M, B.getInt32Ty(), false, llvm::GlobalValue::ExternalLinkage, nullptr,
          "__nd_data_2000");
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(B.getInt32Ty(), false),
          llvm::GlobalValue::ExternalLinkage, "read_image", M);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
      auto *Loaded = B.CreateLoad(B.getInt32Ty(), Global);
      if (Atomic)
        Loaded->setAtomic(llvm::AtomicOrdering::Acquire);
      else
        Loaded->setVolatile(true);
      B.CreateRet(Loaded);
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      CEmitterOptions Options;
      Options.EmitIncludes = false;
      ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options, nullptr, &Image,
                                      Only ? Fn : nullptr));
      EXPECT_NE(Text.find("extern uint32_t dword_2000;"), std::string::npos)
          << Text;
      // The snapshot says 17, but the retained read must observe the actual
      // C object's value rather than silently substituting that snapshot.
      compileAndCheck(
          "#include <stdint.h>\n" + Text +
          "uint32_t dword_2000=29;int main(void){return read_image()!=29;}\n");
    }
  }
}

TEST(LLVMCIntrinsicSemantics, X87FpremKeepsTenByteOperandsAndC2) {
  llvm::LLVMContext C;
  llvm::Module M("x87-fprem-c2", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *I80 = B.getIntNTy(80);
  auto *F80 = llvm::Type::getX86_FP80Ty(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(
          B.getInt32Ty(),
          {B.getPtrTy(), B.getPtrTy(), B.getPtrTy(), B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "fprem_c2", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto Arg = Fn->arg_begin();
  llvm::Value *Large = &*Arg++;
  llvm::Value *Small = &*Arg++;
  llvm::Value *Remainder = &*Arg++;
  llvm::Value *StatusOut = &*Arg;
  auto *Init = llvm::InlineAsm::get(
      llvm::FunctionType::get(B.getVoidTy(), {}, false), "fninit",
      x87StateConstraints(X87StateEffect::Reset), true);
  B.CreateCall(Init);
  auto *LargeBits = B.CreateLoad(I80, Large, "large_bits");
  LargeBits->setVolatile(true);
  auto *SmallBits = B.CreateLoad(I80, Small, "small_bits");
  SmallBits->setVolatile(true);
  auto *Fprem = llvm::InlineAsm::get(
      llvm::FunctionType::get(F80, {F80, F80}, false), "fprem",
      "=&{st},0,{st(1)},~{dirflag},~{fpsr},~{flags}", true);
  auto *Reduced = B.CreateCall(
      Fprem, {B.CreateBitCast(LargeBits, F80), B.CreateBitCast(SmallBits, F80)},
      "partial_remainder");
  // A pure bitcast between FPREM and FNSTSW can make C compilation spill and
  // pop the x87 stack.  The status must be captured in the same asm as FPREM.
  auto *RemainderBits = B.CreateBitCast(Reduced, I80);
  auto *Fnstsw = llvm::InlineAsm::get(
      llvm::FunctionType::get(B.getInt16Ty(), {}, false), "fnstsw $0",
      "={ax},~{dirflag},~{fpsr},~{flags}", true);
  auto *Status = B.CreateCall(Fnstsw, {}, "x87_status");
  B.CreateStore(Status, StatusOut)->setVolatile(true);
  B.CreateStore(RemainderBits, Remainder)->setVolatile(true);
  auto *C2 = B.CreateAnd(Status, B.getInt16(0x0400));
  B.CreateRet(B.CreateSelect(B.CreateICmpNE(C2, B.getInt16(0)), B.getInt32(0),
                             B.getInt32(1)));

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("__uint128_t"), std::string::npos) << Text;
  EXPECT_NE(Text.find("long double"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__builtin_memcpy"), std::string::npos) << Text;
  EXPECT_NE(Text.find("fprem\\n\\tfnstsw %%ax"), std::string::npos) << Text;
  EXPECT_NE(Text.find("fnstsw %%ax"), std::string::npos) << Text;
  EXPECT_NE(Text.find("0x400"), std::string::npos) << Text;
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck(
      "#include <stdint.h>\n" + Text +
      "int main(void) {\n"
      "  unsigned char large[10] = {1,0,0,0,0,0,0,0x80,0xfe,0x7f};\n"
      "  unsigned char small[10] = {3,0,0,0,0,0,0,0x80,0xbe,0xff};\n"
      "  unsigned char remainder[10] = {0};\n"
      "  uint16_t status = 0;\n"
      "  int result = fprem_c2(large, small, remainder, &status);\n"
      "  return result || (status & 0x3c00) != 0x3400;\n"
      "}\n");
#endif
}

TEST(LLVMCIntrinsicSemantics, X87FusedFpremStatusKeepsTop) {
  llvm::LLVMContext C;
  llvm::Module M("x87-fused-fprem-status", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *I80 = B.getIntNTy(80);
  auto *F80 = llvm::Type::getX86_FP80Ty(C);
  auto *Pair = llvm::StructType::create(C, "struct.neverd.x87.fprem_result");
  Pair->setBody({F80, B.getInt16Ty()});
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(
          B.getVoidTy(), {B.getPtrTy(), B.getPtrTy(), B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "fused_fprem", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto Arg = Fn->arg_begin();
  llvm::Value *Large = &*Arg++;
  llvm::Value *Small = &*Arg++;
  llvm::Value *StatusOut = &*Arg;
  auto *Init = llvm::InlineAsm::get(
      llvm::FunctionType::get(B.getVoidTy(), {}, false), "fninit",
      x87StateConstraints(X87StateEffect::Reset), true);
  B.CreateCall(Init);
  auto *LargeBits = B.CreateLoad(I80, Large, "large_bits");
  LargeBits->setVolatile(true);
  auto *SmallBits = B.CreateLoad(I80, Small, "small_bits");
  SmallBits->setVolatile(true);
  auto *Fprem = llvm::InlineAsm::get(
      llvm::FunctionType::get(Pair, {F80, F80}, false), "fprem\n\tfnstsw $1",
      "=&{st},={ax},0,{st(1)},~{dirflag},~{fpsr},~{flags}", true);
  auto *Reduced = B.CreateCall(
      Fprem, {B.CreateBitCast(LargeBits, F80), B.CreateBitCast(SmallBits, F80)},
      "partial_remainder_and_status");
  auto *RemainderBits = B.CreateBitCast(B.CreateExtractValue(Reduced, 0), I80);
  B.CreateStore(B.CreateExtractValue(Reduced, 1), StatusOut)->setVolatile(true);
  (void)RemainderBits;
  B.CreateRetVoid();

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("fprem\\n\\tfnstsw %%ax"), std::string::npos) << Text;
  EXPECT_NE(Text.find("field_0"), std::string::npos) << Text;
  EXPECT_NE(Text.find("field_1"), std::string::npos) << Text;
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck(
      "#include <stdint.h>\n" + Text +
      "int main(void) {\n"
      "  unsigned char large[10] = {1,0,0,0,0,0,0,0x80,0xfe,0x7f};\n"
      "  unsigned char small[10] = {3,0,0,0,0,0,0,0x80,0xbe,0xff};\n"
      "  uint16_t status = 0;\n"
      "  fused_fprem(large, small, &status);\n"
      "  return (status & 0x3c00) != 0x3400;\n"
      "}\n");
#endif
}

TEST(LLVMCIntrinsicSemantics, LinuxX64SyscallUsesRegisterABI) {
  llvm::LLVMContext C;
  llvm::Module M("linux-x64-syscall", C);
  M.setDataLayout("e-p:64:64");
  M.setTargetTriple(llvm::Triple("x86_64-unknown-linux-gnu"));
  llvm::IRBuilder<> B(C);
  auto *I64 = B.getInt64Ty();
  auto *Pair = llvm::StructType::create(C, "neverd.x64.syscall_result");
  Pair->setBody({I64, I64});
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(I64, {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "neverd_test_getpid", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Syscall = llvm::InlineAsm::get(
      llvm::FunctionType::get(Pair, {I64, I64, I64, I64, I64, I64, I64}, false),
      "syscall",
      "={ax},={r11},0,{di},{si},{dx},{r10},{r8},{r9},~{rcx},~{memory},"
      "~{dirflag},~{fpsr},~{flags}",
      true);
  auto *PairValue = B.CreateCall(
      Syscall, {B.getInt64(39), B.getInt64(0), B.getInt64(0), B.getInt64(0),
                B.getInt64(0), B.getInt64(0), B.getInt64(0)});
  B.CreateStore(B.CreateExtractValue(PairValue, 1), &*Fn->arg_begin());
  B.CreateRet(B.CreateExtractValue(PairValue, 0));

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("__asm__(\"r10\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__(\"r8\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__(\"r9\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__(\"r11\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__ volatile(\"syscall\""), std::string::npos)
      << Text;
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck("#include <stdint.h>\n#include <unistd.h>\n" + Text +
                  "int main(void) {\n"
                  "  uint64_t flags = 0;\n"
                  "  uint64_t pid = neverd_test_getpid(&flags);\n"
                  "  return pid == (uint64_t)getpid() && (flags & 2) ? 0 : 1;\n"
                  "}\n");
#endif
}

TEST(LLVMCIntrinsicSemantics, LinuxX64SyscallTakesAFrameAddressAsItsWord) {
  // Go's runtime.usleep passes nanosleep its request, a frame local's
  // address, in RDI: the register takes the address as the word it is, not
  // as the pointer C spells it. time(2) writes its result through it.
  llvm::LLVMContext C;
  llvm::Module M("linux-x64-syscall-frame", C);
  M.setDataLayout("e-p:64:64");
  M.setTargetTriple(llvm::Triple("x86_64-unknown-linux-gnu"));
  llvm::IRBuilder<> B(C);
  auto *I8 = B.getInt8Ty();
  auto *I64 = B.getInt64Ty();
  auto *Pair = llvm::StructType::create(C, "neverd.x64.syscall_result");
  Pair->setBody({I64, I64});
  auto *Fn = llvm::Function::Create(llvm::FunctionType::get(I64, {}, false),
                                    llvm::GlobalValue::ExternalLinkage,
                                    "neverd_test_time", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Frame = B.CreateAlloca(llvm::ArrayType::get(I8, 64), nullptr, "frame");
  auto *Rsp = B.CreatePtrToInt(B.CreateInBoundsGEP(I8, Frame, B.getInt64(40)),
                               I64, "rsp_init");
  auto *Address = B.CreateAdd(Rsp, llvm::ConstantInt::getSigned(I64, -24));
  auto *Slot = B.CreateIntToPtr(Address, B.getPtrTy());
  B.CreateStore(B.getInt64(0), Slot);
  auto *Syscall = llvm::InlineAsm::get(
      llvm::FunctionType::get(Pair, {I64, I64, I64, I64, I64, I64, I64}, false),
      "syscall",
      "={ax},={r11},0,{di},{si},{dx},{r10},{r8},{r9},~{rcx},~{memory},"
      "~{dirflag},~{fpsr},~{flags}",
      true);
  auto *Result = B.CreateCall(Syscall, {B.getInt64(201), Address, B.getInt64(0),
                                        B.getInt64(0), B.getInt64(0),
                                        B.getInt64(0), B.getInt64(0)});
  auto *Stored = B.CreateLoad(I64, Slot);
  B.CreateRet(B.CreateSub(B.CreateExtractValue(Result, 0), Stored));

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("__asm__ volatile(\"syscall\""), std::string::npos)
      << Text;
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck("#include <stdint.h>\n" + Text +
                  "int main(void) { return neverd_test_time() != 0; }\n");
#endif
}

TEST(LLVMCIntrinsicSemantics, WindowsX64SyscallUsesTheServiceConvention) {
  llvm::LLVMContext C;
  llvm::Module M("windows-x64-syscall", C);
  M.setDataLayout("e-p:64:64");
  M.setTargetTriple(llvm::Triple("x86_64-pc-windows-msvc"));
  llvm::IRBuilder<> B(C);
  auto *I64 = B.getInt64Ty();
  auto *Regs = llvm::StructType::create(C, "neverd.x64.windows_syscall_result");
  Regs->setBody({I64, I64, I64, I64, I64, I64});
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(I64, {B.getPtrTy()}, false),
      llvm::GlobalValue::ExternalLinkage, "neverd_test_nt_service", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Syscall = llvm::InlineAsm::get(
      llvm::FunctionType::get(Regs, {I64, I64, I64, I64, I64}, false),
      "syscall",
      "={ax},={r11},={dx},={r8},={r9},={r10},0,2,3,4,5,~{rcx},~{memory},"
      "~{dirflag},~{fpsr},~{flags}",
      true);
  auto *Result =
      B.CreateCall(Syscall, {B.getInt64(0x55), B.getInt64(2), B.getInt64(3),
                             B.getInt64(4), B.getInt64(1)});
  B.CreateStore(B.CreateExtractValue(Result, 2), &*Fn->arg_begin());
  B.CreateRet(B.CreateExtractValue(Result, 0));

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("requires Windows x86-64"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__(\"r10\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__(\"r8\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__(\"r9\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__(\"r11\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("\"+d\"("), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm__ volatile(\"syscall\""), std::string::npos)
      << Text;
}

TEST(LLVMCIntrinsicSemantics, X87I80BitcastMaterializesExpressionSource) {
  llvm::LLVMContext C;
  llvm::Module M("x87-i80-bitcast-expression", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> B(C);
  auto *I80 = B.getIntNTy(80);
  auto *F80 = llvm::Type::getX86_FP80Ty(C);
  auto *Fn = llvm::Function::Create(llvm::FunctionType::get(I80, {I80}, false),
                                    llvm::GlobalValue::ExternalLinkage,
                                    "x87_bits_roundtrip", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto *Value = B.CreateAdd(&*Fn->arg_begin(), llvm::ConstantInt::get(I80, 1));
  B.CreateRet(B.CreateBitCast(B.CreateBitCast(Value, F80), I80));

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("__uint128_t"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__builtin_memcpy"), std::string::npos) << Text;
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck("#include <stdint.h>\n" + Text +
                  "int main(void) {\n"
                  "  __uint128_t bits = (((__uint128_t)0x7ffeULL << 64) | "
                  "0x8000000000000001ULL);\n"
                  "  return x87_bits_roundtrip(bits) == bits + 1 ? 0 : 1;\n"
                  "}\n");
#endif
}

TEST(LLVMCIntrinsicSemantics, FloatingBitcastsKeepSignedZeroAndNaNPayloads) {
  llvm::LLVMContext Context;
  llvm::Module Module("floating-bitcast-representations", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  for (unsigned Bits : {32u, 64u}) {
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Float = Bits == 32 ? Builder.getFloatTy() : Builder.getDoubleTy();
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Integer, {Integer}, false),
        llvm::GlobalValue::ExternalLinkage, "bits" + std::to_string(Bits),
        Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    Builder.CreateRet(Builder.CreateBitCast(
        Builder.CreateBitCast(Function->getArg(0), Float), Integer));
  }
  compileAndCheck("#include <stdint.h>\n" + emit(Module) + R"(
int main(void) {
  const uint32_t small[] = {0, UINT32_C(0x80000000), UINT32_C(0x7f800000),
                           UINT32_C(0x7fc12345), UINT32_C(0xffc54321)};
  const uint64_t large[] = {0, UINT64_C(0x8000000000000000),
      UINT64_C(0x7ff0000000000000), UINT64_C(0x7ff8123456789abc),
      UINT64_C(0xfff8fedcba987654)};
  for (unsigned i = 0; i < sizeof(small) / sizeof(small[0]); ++i)
    if (bits32(small[i]) != small[i] || bits64(large[i]) != large[i])
      return (int)i + 1;
  return 0;
}
)");
}

TEST(LLVMCIntrinsicSemantics, IntegerToFloatUsesOpcodeSignednessAndWidth) {
  llvm::LLVMContext Context;
  llvm::Module Module("integer-to-floating-values", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  std::string Main = "int main(void) {\n";
  for (unsigned FloatBits : {32U, 64U}) {
    auto *Float =
        FloatBits == 32 ? Builder.getFloatTy() : Builder.getDoubleTy();
    const std::string FloatType = FloatBits == 32 ? "float" : "double";
    for (unsigned Bits : {1U, 7U, 8U, 15U, 16U, 24U, 32U, 40U, 64U, 80U, 128U,
                          129U, 256U, 512U}) {
      // Keep every oracle value finite in its floating destination.
      if (FloatBits == 32 && Bits > 64)
        continue;
      auto *Integer = Builder.getIntNTy(Bits);
      const std::string Suffix =
          std::to_string(Bits) + "_" + std::to_string(FloatBits);
      for (bool Signed : {false, true}) {
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Float, {Integer}, false),
            llvm::GlobalValue::ExternalLinkage,
            (Signed ? "signed_to_float_" : "unsigned_to_float_") + Suffix,
            Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Function));
        Builder.CreateRet(Builder.CreateCast(Signed ? llvm::Instruction::SIToFP
                                                    : llvm::Instruction::UIToFP,
                                             Function->getArg(0), Float));
      }
      const std::string SignValue = "0x1p" + std::to_string(Bits - 1);
      Main += "{ typedef unsigned _BitInt(" + std::to_string(Bits) +
              ") bits; const bits sign = (bits)1 << " +
              std::to_string(Bits - 1) +
              ";\n"
              "const bits values[] = {0, 1, sign - 1, sign, ~(bits)0};\n"
              "const " +
              FloatType + " signed_values[] = {0, " + (Bits == 1 ? "-1" : "1") +
              ", (" + FloatType + ")(" + SignValue + " - 1.0), -" + SignValue +
              ", -1};\n"
              "const " +
              FloatType + " unsigned_values[] = {0, 1, (" + FloatType + ")(" +
              SignValue + " - 1.0), " + SignValue + ", (" + FloatType +
              ")(0x1p" + std::to_string(Bits) +
              " - 1.0)};\n"
              "for (unsigned i = 0; i != 5; ++i) {\n"
              "if (signed_to_float_" +
              Suffix +
              "(values[i]) != signed_values[i]) return 1;\n"
              "if (unsigned_to_float_" +
              Suffix +
              "(values[i]) != unsigned_values[i]) return 2;\n"
              "}}\n";
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const auto Source = "#include <stdint.h>\n" + emit(Module) + Main;
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Level, true);
}

TEST(LLVMCIntrinsicSemantics, FloatToIntegerPreservesSignedResultBits) {
  llvm::LLVMContext Context;
  llvm::Module Module("floating-to-integer-values", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  std::string Main = "int main(void) {\n";
  for (unsigned FloatBits : {32U, 64U}) {
    auto *Float =
        FloatBits == 32 ? Builder.getFloatTy() : Builder.getDoubleTy();
    const std::string FloatType = FloatBits == 32 ? "float" : "double";
    for (unsigned Bits : {1U, 7U, 8U, 15U, 16U, 24U, 32U, 40U, 64U, 80U, 128U,
                          129U, 256U, 512U}) {
      if (FloatBits == 32 && Bits > 64)
        continue;
      auto *Integer = Builder.getIntNTy(Bits);
      const std::string Suffix =
          std::to_string(Bits) + "_" + std::to_string(FloatBits);
      for (bool Signed : {false, true}) {
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Integer, {Float}, false),
            llvm::GlobalValue::ExternalLinkage,
            (Signed ? "float_to_signed_" : "float_to_unsigned_") + Suffix,
            Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Function));
        Builder.CreateRet(Builder.CreateCast(Signed ? llvm::Instruction::FPToSI
                                                    : llvm::Instruction::FPToUI,
                                             Function->getArg(0), Integer));
      }
      const std::string SignValue = "0x1p" + std::to_string(Bits - 1);
      Main += "{ typedef unsigned _BitInt(" + std::to_string(Bits) +
              ") bits; const bits sign = (bits)1 << " +
              std::to_string(Bits - 1) +
              ";\n"
              "const " +
              FloatType + " signed_values[] = {-" + SignValue +
              ", -1.75, -0.75, 0, 0.75, " + (Bits == 1 ? "0" : "1.75") + ", " +
              SignValue +
              " / 2};\n"
              "const bits signed_bits[] = {sign, ~(bits)0, 0, 0, 0, " +
              (Bits == 1 ? "0" : "1") + ", " + (Bits == 1 ? "0" : "sign >> 1") +
              "};\n"
              "const " +
              FloatType + " unsigned_values[] = {-0.75, 0, 0.75, 1.75, " +
              SignValue +
              "};\n"
              "const bits unsigned_bits[] = {0, 0, 0, 1, sign};\n"
              "for (unsigned i = 0; i != 7; ++i)\n"
              "if (float_to_signed_" +
              Suffix +
              "(signed_values[i]) != signed_bits[i]) return 1;\n"
              "for (unsigned i = 0; i != 5; ++i)\n"
              "if (float_to_unsigned_" +
              Suffix +
              "(unsigned_values[i]) != unsigned_bits[i]) return 2;\n"
              "}\n";
    }
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const auto Source = "#include <stdint.h>\n" + emit(Module) + Main;
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Level, true);
}

TEST(LLVMCIntrinsicSemantics, PackedIntegerNumericCastsKeepEveryLimb) {
  llvm::LLVMContext Context;
  llvm::Module Module("packed-integer-numeric-casts", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  std::string Main = "int main(void) {\n";
  for (unsigned Bits : {1024U, 1984U, 2048U}) {
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Float = Builder.getDoubleTy();
    const std::string Width = std::to_string(Bits);
    for (bool ToFloat : {false, true})
      for (bool Signed : {false, true}) {
        llvm::Type *Input = ToFloat ? Integer : Float;
        llvm::Type *Output = ToFloat ? Float : Integer;
        const auto Opcode = ToFloat ? (Signed ? llvm::Instruction::SIToFP
                                              : llvm::Instruction::UIToFP)
                                    : (Signed ? llvm::Instruction::FPToSI
                                              : llvm::Instruction::FPToUI);
        const std::string Name =
            std::string(ToFloat ? "to_float_" : "from_float_") +
            (Signed ? "signed_" : "unsigned_") + Width;
        auto *Function = llvm::Function::Create(
            llvm::FunctionType::get(Output, {Input}, false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        Builder.SetInsertPoint(
            llvm::BasicBlock::Create(Context, "entry", Function));
        Builder.CreateRet(
            Builder.CreateCast(Opcode, Function->getArg(0), Output));
      }
    // The complete integer sign/magnitude may exceed double's range. Small
    // signed values still observe every upper limb of the wider carrier.
    Main += "{ typedef unsigned _BitInt(" + Width +
            ") bits;\n"
            "const int values[] = {-17, -1, 0, 1, 17};\n"
            "for (unsigned i = 0; i != 5; ++i) {\n"
            "const bits expected = (bits)values[i];\n"
            "if (from_float_signed_" +
            Width +
            "(values[i]) != expected) return 1;\n"
            "if (to_float_signed_" +
            Width +
            "(expected) != values[i]) return 2;\n"
            "if (values[i] >= 0 && (from_float_unsigned_" +
            Width + "(values[i]) != expected || to_float_unsigned_" + Width +
            "(expected) != values[i])) return 3;\n"
            "}\n"
            "if (from_float_signed_" +
            Width + "(-1.75) != ~(bits)0 || from_float_unsigned_" + Width +
            "(1.75) != 1) return 4;\n"
            "}\n";
  }
  Main += "return 0; }\n";
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  const auto Source = "#include <stdint.h>\n" + emit(Module) + Main;
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Level, true);
}

TEST(LLVMCIntrinsicSemantics, PackedWideVectorCastsKeepLaneOrder) {
  for (bool LittleEndian : {false, true}) {
    SCOPED_TRACE(LittleEndian);
    llvm::LLVMContext Context;
    llvm::Module Module("packed-wide-vector-casts", Context);
    Module.setDataLayout(LittleEndian ? "e-p:64:64" : "E-p:64:64");
    llvm::IRBuilder<llvm::NoFolder> Builder(Context);
    std::string Main = "int main(void) {\n";
    for (unsigned Bits : {1024U, 2048U}) {
      auto *Integer = Builder.getIntNTy(Bits);
      auto *Vector =
          llvm::FixedVectorType::get(Builder.getInt64Ty(), Bits / 64);
      const std::string Width = std::to_string(Bits);
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(Integer, {Integer}, false),
          llvm::GlobalValue::ExternalLinkage, "lanes" + Width, Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Function));
      llvm::Value *Value = Builder.CreateBitCast(Function->getArg(0), Vector);
      for (unsigned Lane = 0; Lane != Bits / 64; ++Lane) {
        auto *Part = Builder.CreateExtractElement(Value, Lane);
        Value = Builder.CreateInsertElement(
            Value, Builder.CreateXor(Part, Builder.getInt64(Lane + 1)), Lane);
      }
      Builder.CreateRet(Builder.CreateBitCast(Value, Integer));
      Main += "{ typedef unsigned _BitInt(" + Width +
              ") bits;\n"
              "bits input = 0, mask = 0;\n"
              "for (unsigned i = 0; i != " +
              std::to_string(Bits / 64) +
              "; ++i) {\n"
              "const unsigned shift = " +
              (LittleEndian ? "64 * i" : Width + " - 64 * (i + 1)") +
              ";\n"
              "input |= (bits)(UINT64_C(0xfedcba9876543210) + i) << shift;\n"
              "mask |= (bits)(i + 1) << shift;\n"
              "}\n"
              "if (lanes" +
              Width +
              "(input) != (input ^ mask)) return 1;\n"
              "}\n";
    }
    Main += "return 0; }\n";
    ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
    const auto Source = "#include <stdint.h>\n" + emit(Module) + Main;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      compileAndCheck(Source, false, {}, Level, true);
  }
}

TEST(LLVMCIntrinsicSemantics, FloatingComparisonsReadBitcastValue) {
  llvm::LLVMContext Context;
  llvm::Module Module("floating-bitcast-comparison", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  for (unsigned Bits : {32U, 64U}) {
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Float = Bits == 32 ? Builder.getFloatTy() : Builder.getDoubleTy();
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt32Ty(), {Integer}, false),
        llvm::GlobalValue::ExternalLinkage, "classify" + std::to_string(Bits),
        Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Value = Builder.CreateBitCast(Function->getArg(0), Float);
    auto *Zero = llvm::ConstantFP::get(Float, 0.0);
    auto *Equal = Builder.CreateZExt(Builder.CreateFCmpOEQ(Value, Zero),
                                     Builder.getInt32Ty());
    auto *Less = Builder.CreateZExt(Builder.CreateFCmpOLT(Value, Zero),
                                    Builder.getInt32Ty());
    auto *NaN = Builder.CreateZExt(Builder.CreateFCmpUNO(Value, Zero),
                                   Builder.getInt32Ty());
    Builder.CreateRet(
        Builder.CreateOr(Builder.CreateOr(Equal, Builder.CreateShl(Less, 1)),
                         Builder.CreateShl(NaN, 2)));
  }
  const auto Source = "#include <stdint.h>\n" + emit(Module) + R"(
int main(void) {
  const uint32_t small[] = {0, UINT32_C(0x80000000), UINT32_C(0x3f800000),
    UINT32_C(0xbf800000), UINT32_C(0x7f800000), UINT32_C(0xff800000),
    UINT32_C(0x7fc12345), UINT32_C(0xffc54321), 1, UINT32_C(0x80000001)};
  const uint64_t large[] = {0, UINT64_C(0x8000000000000000),
    UINT64_C(0x3ff0000000000000), UINT64_C(0xbff0000000000000),
    UINT64_C(0x7ff0000000000000), UINT64_C(0xfff0000000000000),
    UINT64_C(0x7ff8123456789abc), UINT64_C(0xfff8fedcba987654),
    1, UINT64_C(0x8000000000000001)};
  const unsigned expected[] = {1, 1, 0, 2, 0, 2, 4, 4, 0, 2};
  for (unsigned i = 0; i != 10; ++i)
    if (classify32(small[i]) != expected[i] ||
        classify64(large[i]) != expected[i]) return (int)i + 1;
  return 0;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"})
    compileAndCheck(Source, false, {}, Level);
}

TEST(LLVMCIntrinsicSemantics, FloatingPredicatesKeepNaNsAndProducerEffects) {
  llvm::LLVMContext Context;
  llvm::Module Module("floating-predicates", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<llvm::NoFolder> Builder(Context);
  auto *Double = Builder.getDoubleTy();
  auto *Producer = llvm::Function::Create(
      llvm::FunctionType::get(Double, {Double}, false),
      llvm::GlobalValue::ExternalLinkage, "produce", Module);
  for (unsigned Index = 0; Index <= llvm::CmpInst::FCMP_TRUE; ++Index) {
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Builder.getInt32Ty(), {Double, Double}, false),
        llvm::GlobalValue::ExternalLinkage, "compare" + std::to_string(Index),
        Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Left = Builder.CreateCall(Producer, {Function->getArg(0)});
    auto *Right = Builder.CreateCall(Producer, {Function->getArg(1)});
    auto *Compare = Builder.CreateFCmp(
        static_cast<llvm::CmpInst::Predicate>(Index), Left, Right);
    Builder.CreateRet(Builder.CreateZExt(Compare, Builder.getInt32Ty()));
  }
  compileAndCheck("#include <stdint.h>\n" + emit(Module) + R"(
static unsigned calls;
static double observed[2];
double produce(double value) { observed[calls++] = value; return value; }
int main(void) {
  uint32_t (*functions[])(double, double) = {
    compare0, compare1, compare2, compare3, compare4, compare5, compare6,
    compare7, compare8, compare9, compare10, compare11, compare12,
    compare13, compare14, compare15};
  const double values[] = {-1, 0, 1, __builtin_nan("")};
  for (unsigned a = 0; a < 4; ++a)
    for (unsigned b = 0; b < 4; ++b)
      for (unsigned predicate = 0; predicate < 16; ++predicate) {
        const double left = values[a], right = values[b];
        const int unordered = __builtin_isnan(left) || __builtin_isnan(right);
        const int ordered = !unordered;
        const int expected[] = {
          0, ordered && left == right, ordered && left > right,
          ordered && left >= right, ordered && left < right,
          ordered && left <= right, ordered && left != right, ordered,
          unordered, unordered || left == right, unordered || left > right,
          unordered || left >= right, unordered || left < right,
          unordered || left <= right, unordered || left != right, 1};
        calls = 0;
        if (functions[predicate](left, right) != (unsigned)expected[predicate] ||
            calls != 2) return (int)predicate + 1;
        if (!(observed[0] == left ||
              (__builtin_isnan(observed[0]) && __builtin_isnan(left))) ||
            !(observed[1] == right ||
              (__builtin_isnan(observed[1]) && __builtin_isnan(right)))) return 17;
      }
  return 0;
}
)");
}

TEST(LLVMCIntrinsicSemantics, X87SaturatingConversionsGuardUndefinedCasts) {
  llvm::LLVMContext Context;
  llvm::Module Module("x87-saturating-conversions", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> Builder(Context);
  auto *Float = llvm::Type::getX86_FP80Ty(Context);
  for (unsigned Bits : {32u, 64u}) {
    auto *Integer = Builder.getIntNTy(Bits);
    auto *Function =
        llvm::Function::Create(llvm::FunctionType::get(Integer, {Float}, false),
                               llvm::GlobalValue::ExternalLinkage,
                               "saturate" + std::to_string(Bits), Module);
    Builder.SetInsertPoint(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Intrinsic = llvm::Intrinsic::getOrInsertDeclaration(
        &Module, llvm::Intrinsic::fptosi_sat, {Integer, Float});
    Builder.CreateRet(Builder.CreateCall(Intrinsic, {Function->getArg(0)}));
  }
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck("#include <stdint.h>\n" + emit(Module) + R"(
int main(void) {
  const long double nan = __builtin_nanl(""), infinity = __builtin_infl();
  if (saturate32(nan) || saturate64(nan)) return 1;
  if (saturate32(infinity) != INT32_MAX ||
      saturate32(-infinity) != UINT32_C(0x80000000) ||
      saturate64(infinity) != INT64_MAX ||
      saturate64(-infinity) != UINT64_C(0x8000000000000000)) return 2;
  if (saturate32(0x1p31L) != INT32_MAX ||
      saturate64(0x1p63L) != INT64_MAX ||
      saturate32(-0x1p31L) != UINT32_C(0x80000000) ||
      saturate64(-0x1p63L) != UINT64_C(0x8000000000000000)) return 3;
  if (saturate32(17.9L) != 17 || saturate32(-17.9L) != (uint32_t)-17 ||
      saturate64(17.9L) != 17 || saturate64(-17.9L) != (uint64_t)-17) return 4;
  return 0;
}
)");
#else
  GTEST_SKIP() << "native x87 C execution requires Linux x86-64";
#endif
}

TEST(LLVMCIntrinsicSemantics, VolatileI80PointerCopyKeepsTenByteAccesses) {
  llvm::LLVMContext C;
  llvm::Module M("volatile-i80-pointer-copy", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy(), B.getPtrTy()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "copy_volatile_i80", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto Arg = Fn->arg_begin();
  auto *Bits = B.CreateLoad(B.getIntNTy(80), &*Arg++, "bits");
  Bits->setVolatile(true);
  B.CreateStore(Bits, &*Arg)->setVolatile(true);
  B.CreateRetVoid();

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("((const volatile uint8_t*)"), std::string::npos) << Text;
  EXPECT_NE(Text.find("((volatile uint8_t*)"), std::string::npos) << Text;
  EXPECT_NE(Text.find("x87_byte"), std::string::npos) << Text;
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck("#include <stdint.h>\n" + Text +
                  "int main(void) {\n"
                  "  uint8_t source[16] = {1,2,3,4,5,6,7,8,9,10,0xee};\n"
                  "  uint8_t destination[16] = {0};\n"
                  "  destination[10] = 0x77;\n"
                  "  copy_volatile_i80(source, destination);\n"
                  "  for (unsigned i = 0; i < 10; ++i)\n"
                  "    if (destination[i] != source[i]) return 1;\n"
                  "  return source[10] != 0xee || destination[10] != 0x77;\n"
                  "}\n");
#endif
}

TEST(LLVMCIntrinsicSemantics, X87OperandsShareOverlappingImageByteArray) {
  llvm::LLVMContext C;
  llvm::Module M("x87-overlapping-image-data", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *Bytes = llvm::ArrayType::get(B.getInt8Ty(), 32);
  auto *ImageData = new llvm::GlobalVariable(
      M, Bytes, false, llvm::GlobalValue::InternalLinkage,
      llvm::ConstantAggregateZero::get(Bytes), "__nd_data_402000.data");
  auto *Fn = llvm::Function::Create(
      llvm::FunctionType::get(B.getVoidTy(), {B.getPtrTy(), B.getPtrTy()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "copy_x87_operands", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
  auto At = [&](uint64_t Offset) {
    return B.CreateGEP(B.getInt8Ty(), ImageData, B.getInt64(Offset));
  };
  B.CreateStore(B.getInt64(0x8000000000000001ULL), At(0))->setVolatile(true);
  B.CreateStore(B.getInt16(0x7ffe), At(8))->setVolatile(true);
  B.CreateStore(B.getInt64(0x8000000000000003ULL), At(10))->setVolatile(true);
  B.CreateStore(B.getInt16(0xffbe), At(18))->setVolatile(true);
  auto *Large = B.CreateLoad(B.getIntNTy(80), At(0), "large_bits");
  Large->setVolatile(true);
  auto *Small = B.CreateLoad(B.getIntNTy(80), At(10), "small_bits");
  Small->setVolatile(true);
  auto Arg = Fn->arg_begin();
  B.CreateStore(Large, &*Arg++)->setVolatile(true);
  B.CreateStore(Small, &*Arg)->setVolatile(true);
  B.CreateStore(Small, At(20))->setVolatile(true);
  B.CreateStore(B.getInt16(0x0400), At(30))->setVolatile(true);
  B.CreateRetVoid();

  const std::string Text = emit(M);
  EXPECT_NE(Text.find("uint8_t unk_402000[32] = {0};"), std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("_402008"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("_402012"), std::string::npos) << Text;
  EXPECT_NE(Text.find("unk_402000 + 10"), std::string::npos) << Text;
  EXPECT_NE(Text.find("unk_402000 + 30"), std::string::npos) << Text;
  std::string OnlyText;
  llvm::raw_string_ostream OnlyOS(OnlyText);
  CEmitterOptions OnlyOptions;
  OnlyOptions.TheArch = Arch::X64;
  OnlyOptions.EmitIncludes = false;
  EXPECT_TRUE(
      LLVMCEmitter().emit(M, OnlyOS, OnlyOptions, nullptr, nullptr, Fn));
  EXPECT_NE(OnlyText.find("uint8_t unk_402000[32] = {0};"), std::string::npos)
      << OnlyText;
  EXPECT_EQ(OnlyText.find("_402008"), std::string::npos) << OnlyText;
#if defined(__x86_64__) && defined(__linux__)
  compileAndCheck(
      "#include <stdint.h>\n" + Text +
      "int main(void) {\n"
      "  unsigned char large[10] = {0}, small[10] = {0};\n"
      "  const unsigned char want_large[10] = "
      "{1,0,0,0,0,0,0,0x80,0xfe,0x7f};\n"
      "  const unsigned char want_small[10] = "
      "{3,0,0,0,0,0,0,0x80,0xbe,0xff};\n"
      "  copy_x87_operands(large, small);\n"
      "  for (unsigned i = 0; i < 10; ++i) {\n"
      "    if (large[i] != want_large[i] || "
      "unk_402000[i] != want_large[i]) return 1;\n"
      "    if (small[i] != want_small[i] || "
      "unk_402000[10 + i] != want_small[i] || "
      "unk_402000[20 + i] != want_small[i]) return 2;\n"
      "  }\n"
      "  return unk_402000[30] == 0 && unk_402000[31] == 4 ? 0 : 3;\n"
      "}\n");
#endif
}

TEST(LLVMCIntrinsicSemantics, AssumeEvaluatesItsConditionAndRefusesBundles) {
  for (bool Bundle : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module M("assume-condition", Context);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *Pointer = B.getPtrTy();
    auto *Predicate = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt1Ty(), {B.getInt32Ty(), Pointer},
                                false),
        llvm::GlobalValue::ExternalLinkage, "predicate", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Predicate));
    auto *Count = B.CreateLoad(B.getInt32Ty(), Predicate->getArg(1));
    B.CreateStore(B.CreateAdd(Count, B.getInt32(1)), Predicate->getArg(1));
    B.CreateRet(B.CreateICmpULT(Predicate->getArg(0), B.getInt32(16)));
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {B.getInt32Ty(), Pointer},
                                false),
        llvm::GlobalValue::ExternalLinkage, "assuming", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Condition = B.CreateCall(Predicate, {F->getArg(0), F->getArg(1)});
    if (Bundle)
      B.CreateAssumption({llvm::OperandBundleDef("nonnull", F->getArg(1))});
    else
      B.CreateAssumption(Condition);
    B.CreateRet(B.CreateAdd(F->getArg(0), B.getInt32(9)));
    if (Bundle) {
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      EXPECT_THROW(LLVMCEmitter().emit(M, OS, {}), std::runtime_error);
      continue;
    }
    const auto Text = emit(M);
    EXPECT_NE(Text.find("__builtin_unreachable()"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("llvm_x2E_assume"), std::string::npos) << Text;
    const auto Program =
        "#include <stdint.h>\n#include <stdbool.h>\n" + Text + R"(
int main(void) {
 uint32_t calls=0;
 for (uint32_t x=0;x<16;++x)
   if (assuming(x,&calls)!=x+9 || calls!=x+1) return 1;
 return 0;
}
)";
    for (const char *Level : {"-O0", "-O2"})
      compileAndCheck(Program, false, {}, Level, true);
  }
}

// Windows x64 exposes GS reads alone, with a 32-bit offset, so only a constant
// GS offset in COFF output takes an intrinsic. Every other read is native
// assembly that reads the offset the code computes.
std::string emitSegmentReads(llvm::Module &M, BinaryFormat Format,
                             bool PreserveTypes = false) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = Format;
  Options.EmitIncludes = false;
  Options.PreserveLLVMFunctionTypes = PreserveTypes;
  EXPECT_TRUE(LLVMCEmitter().emit(M, OS, Options));
  return Text;
}

size_t occurrences(llvm::StringRef Text, llvm::StringRef Needle) {
  size_t Count = 0;
  for (size_t At = Text.find(Needle); At != llvm::StringRef::npos;
       At = Text.find(Needle, At + Needle.size()))
    ++Count;
  return Count;
}

#if defined(__x86_64__) && defined(__linux__)
constexpr bool kNativeSegmentReads = true;
#else
constexpr bool kNativeSegmentReads = false;
#endif

// Native reads run against a guard page in the process's own segment. Each
// read faults: the handler records its segment offset and shows it the next
// value of a sequence (values[0], then values[1]), and one single step later
// re-arms the page and counts the read. Neither base changes, so thread-local
// storage and the signal machinery keep working.
std::string nativeSegmentHarness(bool GS) {
  return std::string(R"(#define _GNU_SOURCE 1
#include <asm/prctl.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
static unsigned char *page;
static uintptr_t base;
static volatile unsigned reads;
static volatile uint64_t addresses[3];
static uint64_t values[2] = {UINT64_C(0xfedcba9876543210),
                             UINT64_C(0x80000000abcdef71)};
static void on_fault(int signal, siginfo_t *info, void *context) {
  const uintptr_t at = (uintptr_t)info->si_addr;
  (void)signal;
  if (at < (uintptr_t)page || at > (uintptr_t)page + 4096 - 8 ||
      mprotect(page, 4096, PROT_READ | PROT_WRITE))
    _exit(90);
  if (reads < 3)
    addresses[reads] = at - base;
  memcpy((void *)at, &values[reads == 0 ? 0 : 1], 8);
  ((ucontext_t *)context)->uc_mcontext.gregs[REG_EFL] |= 0x100;
}
static void on_step(int signal, siginfo_t *info, void *context) {
  (void)signal;
  (void)info;
  ((ucontext_t *)context)->uc_mcontext.gregs[REG_EFL] &= ~0x100;
  if (mprotect(page, 4096, PROT_NONE))
    _exit(91);
  ++reads;
}
static uint64_t segment_offset(uint64_t displacement) {
  return (uintptr_t)page + displacement - base;
}
static void segment_setup(void) {
  struct sigaction action;
  memset(&action, 0, sizeof action);
  action.sa_flags = SA_SIGINFO;
  action.sa_sigaction = on_fault;
  if (sigaction(SIGSEGV, &action, 0))
    _exit(92);
  action.sa_sigaction = on_step;
  if (sigaction(SIGTRAP, &action, 0))
    _exit(93);
  page = mmap(0, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (page == MAP_FAILED ||
      syscall(SYS_arch_prctl, )") +
         (GS ? "ARCH_GET_GS" : "ARCH_GET_FS") + R"(, &base))
    _exit(94);
}
)";
}

std::string replaceAll(std::string Text, llvm::StringRef From,
                       llvm::StringRef To) {
  for (size_t At = 0; (At = Text.find(From.str(), At)) != std::string::npos;
       At += To.size())
    Text.replace(At, From.size(), To.str());
  return Text;
}

TEST(LLVMCIntrinsicSemantics, VolatileSegmentLoadsKeepDefinitionsAndReadOrder) {
  for (bool GS : {false, true}) {
    for (unsigned Bits : {8u, 16u, 32u, 64u}) {
      for (bool Intrinsic : {false, true}) {
        if (Intrinsic && !GS)
          continue;
        SCOPED_TRACE(GS);
        SCOPED_TRACE(Bits);
        SCOPED_TRACE(Intrinsic);
        llvm::LLVMContext C;
        llvm::Module M("volatile-segment-loads", C);
        M.setDataLayout("e-p:64:64");
        llvm::IRBuilder<llvm::NoFolder> B(C);
        const unsigned AS =
            GS ? kLLVMX86GSAddressSpace : kLLVMX86FSAddressSpace;
        auto *Fn = llvm::Function::Create(
            llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
            llvm::GlobalValue::ExternalLinkage, "read_segment_twice", M);
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
        auto *Pointer = B.CreateIntToPtr(
            Intrinsic ? static_cast<llvm::Value *>(B.getInt64(0x188))
                      : Fn->getArg(0),
            B.getPtrTy(AS));
        auto *First = B.CreateLoad(B.getIntNTy(Bits), Pointer, "first");
        First->setVolatile(true);
        auto *Second = B.CreateLoad(B.getIntNTy(Bits), Pointer, "second");
        Second->setVolatile(true);
        B.CreateRet(
            B.CreateXor(B.CreateZExtOrTrunc(First, B.getInt64Ty()),
                        B.CreateShl(B.CreateZExtOrTrunc(Second, B.getInt64Ty()),
                                    B.getInt64(1))));
        auto *Unused = llvm::Function::Create(
            llvm::FunctionType::get(B.getVoidTy(), {B.getInt64Ty()}, false),
            llvm::GlobalValue::ExternalLinkage, "read_segment_unused", M);
        B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Unused));
        auto *UnusedLoad = B.CreateLoad(
            B.getIntNTy(Bits),
            B.CreateIntToPtr(Intrinsic
                                 ? static_cast<llvm::Value *>(B.getInt64(0x1a0))
                                 : Unused->getArg(0),
                             B.getPtrTy(AS)));
        UnusedLoad->setVolatile(true);
        B.CreateRetVoid();
        ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
        const auto Text = emitSegmentReads(M, Intrinsic ? BinaryFormat::COFF
                                                        : BinaryFormat::ELF);
        const char *Suffix = Bits == 8    ? "byte"
                             : Bits == 16 ? "word"
                             : Bits == 32 ? "dword"
                                          : "qword";
        const std::string Name = std::string("__readgs") + Suffix;
        const char *Opcode = Bits == 8    ? "movb"
                             : Bits == 16 ? "movw"
                             : Bits == 32 ? "movl"
                                          : "movq";
        const std::string Native =
            std::string(Opcode) + " %%" + (GS ? "gs" : "fs") + ":(%1), %0";
        // Both reads of the first function and the unused read of the
        // second keep their definitions, in order.
        if (Intrinsic) {
          EXPECT_EQ(occurrences(Text, Name + "(0x188)"), 2u) << Text;
          EXPECT_EQ(occurrences(Text, Name + "(0x1A0)"), 1u) << Text;
          EXPECT_EQ(occurrences(Text, "__asm__"), 0u) << Text;
        } else {
          EXPECT_EQ(occurrences(Text, Native), 3u) << Text;
          EXPECT_EQ(occurrences(Text, "__read"), 0u) << Text;
        }
        // Each read produces a distinct value, records its address and
        // advances an observable counter: an intrinsic through a declared
        // segment environment on every host, native assembly through real
        // segment memory on Linux x86-64.
        std::string Program;
        if (Intrinsic) {
          Program = "#include <stdint.h>\nstatic unsigned reads;\n"
                    "static uint64_t addresses[3];\n"
                    "static uint64_t observe(uint64_t p) {\n"
                    "  if (reads < 3) addresses[reads] = p;\n"
                    "  return ++reads == 1 ? UINT64_C(0xfedcba9876543210)\n"
                    "                      : UINT64_C(0x80000000abcdef71);\n"
                    "}\n#define " +
                    Name + "(p) ((uintBITS_t)observe(p))\n" + Text + R"(
int main(void) {
  uint64_t first = (uintBITS_t)UINT64_C(0xfedcba9876543210);
  uint64_t second = (uintBITS_t)UINT64_C(0x80000000abcdef71);
  if (read_segment_twice(0) != (first ^ (second << 1)) || reads != 2 ||
      addresses[0] != 0x188 || addresses[1] != 0x188) return 1;
  read_segment_unused(0);
  return reads != 3 || addresses[2] != 0x1a0;
}
)";
        } else {
          if (!kNativeSegmentReads)
            continue;
          Program = nativeSegmentHarness(GS) + Text + R"(
int main(void) {
  uint64_t first = (uintBITS_t)UINT64_C(0xfedcba9876543210);
  uint64_t second = (uintBITS_t)UINT64_C(0x80000000abcdef71);
  segment_setup();
  const uint64_t twice = segment_offset(0x188);
  const uint64_t unused = segment_offset(0x1a0);
  if (read_segment_twice(twice) != (first ^ (second << 1)) || reads != 2 ||
      addresses[0] != twice || addresses[1] != twice) return 1;
  read_segment_unused(unused);
  return reads != 3 || addresses[2] != unused;
}
)";
        }
        Program = replaceAll(Program, "BITS", std::to_string(Bits));
        for (const char *Level : {"-O0", "-O2"})
          compileAndCheck(Program, false, {}, Level);
      }
    }
  }
}

TEST(LLVMCIntrinsicSemantics, ASegmentHoldsNoBytesOfTheImage) {
  // A shared object is mapped from address zero on: %fs:0x28, a thread's
  // stack guard, is no field of the file header those bytes begin with.
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Header;
  Header.VA = 0;
  Header.Data.assign(64, 0x57);
  Header.Size = Header.FileSz = Header.Data.size();
  Header.Flags = SegmentFlags::Readable;
  Image.Segments.push_back(Header);
  llvm::LLVMContext C;
  llvm::Module M("segment-read", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  const auto Reads = [&](const char *Name, unsigned Space) {
    auto *Fn =
        llvm::Function::Create(llvm::FunctionType::get(B.getInt64Ty(), false),
                               llvm::GlobalValue::ExternalLinkage, Name, M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
    B.CreateRet(B.CreateLoad(
        B.getInt64Ty(), B.CreateIntToPtr(B.getInt64(40), B.getPtrTy(Space))));
  };
  Reads("read_guard", kLLVMX86FSAddressSpace);
  Reads("read_header", 0);
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.EmitIncludes = false;
  ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options, nullptr, &Image));
  EXPECT_EQ(occurrences(Text, "0x5757575757575757"), 1u) << Text;
  if (!kNativeSegmentReads)
    return;
  compileAndCheck("#include <stdint.h>\n" + Text + R"(
int main(void) {
  uint64_t guard;
  __asm__("movq %%fs:0x28, %0" : "=r"(guard));
  return read_guard() != guard ||
         read_header() != UINT64_C(0x5757575757575757);
}
)");
}

TEST(LLVMCIntrinsicSemantics, AtomicSegmentLoadsFailClearly) {
  for (unsigned AS : {kLLVMX86GSAddressSpace, kLLVMX86FSAddressSpace}) {
    SCOPED_TRACE(AS);
    llvm::LLVMContext C;
    llvm::Module M("atomic-segment-load", C);
    llvm::IRBuilder<> B(C);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy(AS)}, false),
        llvm::GlobalValue::ExternalLinkage, "read_atomic_segment", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
    auto *Load = B.CreateLoad(B.getInt64Ty(), Fn->getArg(0));
    Load->setAtomic(llvm::AtomicOrdering::Acquire);
    Load->setAlignment(llvm::Align(8));
    B.CreateRet(Load);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_THROW(LLVMCEmitter().emit(M, OS, Options), std::runtime_error);
  }
}

TEST(LLVMCIntrinsicSemantics, VolatileSegmentPointerLoadKeepsItsPointerType) {
  for (bool GS : {false, true}) {
    for (bool Intrinsic : {false, true}) {
      if (Intrinsic && !GS)
        continue;
      SCOPED_TRACE(GS);
      SCOPED_TRACE(Intrinsic);
      llvm::LLVMContext C;
      llvm::Module M("volatile-segment-pointer", C);
      M.setDataLayout("e-p:64:64");
      llvm::IRBuilder<llvm::NoFolder> B(C);
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(B.getPtrTy(), {B.getInt64Ty()}, false),
          llvm::GlobalValue::ExternalLinkage, "read_segment_pointer", M);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
      const unsigned AS = GS ? kLLVMX86GSAddressSpace : kLLVMX86FSAddressSpace;
      auto *Load = B.CreateLoad(
          B.getPtrTy(), B.CreateIntToPtr(Intrinsic ? static_cast<llvm::Value *>(
                                                         B.getInt64(0x188))
                                                   : Fn->getArg(0),
                                         B.getPtrTy(AS)));
      Load->setVolatile(true);
      B.CreateRet(Load);
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      const auto Text = emitSegmentReads(
          M, Intrinsic ? BinaryFormat::COFF : BinaryFormat::ELF,
          /*PreserveTypes=*/true);
      EXPECT_EQ(occurrences(Text, Intrinsic ? "__readgsqword(0x188)"
                                            : (GS ? "movq %%gs:(%1), %0"
                                                  : "movq %%fs:(%1), %0")),
                1u)
          << Text;
      // -Werror=int-conversion rejects a pointer result returned as an
      // integer.
      std::string Program;
      if (Intrinsic) {
        Program = std::string(R"(
#include <stdint.h>
static uint64_t cell, address;
static unsigned reads;
static uint64_t observe(uint64_t offset) {
  ++reads; address = offset; return (uintptr_t)&cell;
}
#define __readgsqword(p) observe(p)
)") + Text + R"(
int main(void) {
  return read_segment_pointer(0) != &cell || reads != 1 || address != 0x188;
}
)";
      } else {
        if (!kNativeSegmentReads)
          continue;
        Program = nativeSegmentHarness(GS) + "static uint64_t cell;\n" + Text +
                  R"(
int main(void) {
  segment_setup();
  values[0] = (uintptr_t)&cell;
  const uint64_t offset = segment_offset(0x188);
  return read_segment_pointer(offset) != &cell || reads != 1 ||
         addresses[0] != offset;
}
)";
      }
      for (const char *Level : {"-O0", "-O2"})
        compileAndCheck(Program, false, {}, Level);
    }
  }
}

TEST(LLVMCIntrinsicSemantics, SegmentReadIsNotAPassthroughBlock) {
  for (bool GS : {false, true}) {
    SCOPED_TRACE(GS);
    llvm::LLVMContext C;
    llvm::Module M("segment-join", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {B.getInt1Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "conditional_segment", M);
    auto *Entry = llvm::BasicBlock::Create(C, "entry", Fn);
    auto *Work = llvm::BasicBlock::Create(C, "work", Fn);
    auto *Read = llvm::BasicBlock::Create(C, "read", Fn);
    auto *Join = llvm::BasicBlock::Create(C, "join", Fn);
    B.SetInsertPoint(Entry);
    B.CreateCondBr(Fn->getArg(0), Read, Work);
    B.SetInsertPoint(Work);
    B.CreateCall(M.getOrInsertFunction("work_first", B.getVoidTy()));
    B.CreateBr(Read);
    B.SetInsertPoint(Read);
    const unsigned AS = GS ? kLLVMX86GSAddressSpace : kLLVMX86FSAddressSpace;
    auto *Ptr = B.CreateIntToPtr(B.getInt64(0x40), B.getPtrTy(AS));
    auto *Load = B.CreateLoad(B.getInt32Ty(), Ptr, "observed");
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    B.CreateRet(B.CreateAdd(Load, B.getInt32(1)));
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    const auto Text = emitSegmentReads(M, BinaryFormat::ELF);
    EXPECT_EQ(llvm::StringRef(Text).count(GS ? "%%gs:" : "%%fs:"), 1u) << Text;
  }
}

TEST(LLVMCIntrinsicSemantics, OrdinarySegmentLoadKeepsItsExistingProjection) {
  for (bool GS : {false, true}) {
    for (bool Intrinsic : {false, true}) {
      if (Intrinsic && !GS)
        continue;
      SCOPED_TRACE(GS);
      SCOPED_TRACE(Intrinsic);
      llvm::LLVMContext C;
      llvm::Module M("ordinary-segment-load", C);
      M.setDataLayout("e-p:64:64");
      llvm::IRBuilder<llvm::NoFolder> B(C);
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false),
          llvm::GlobalValue::ExternalLinkage, "read_ordinary_segment", M);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", Fn));
      const unsigned AS = GS ? kLLVMX86GSAddressSpace : kLLVMX86FSAddressSpace;
      auto *Load = B.CreateLoad(
          B.getInt64Ty(),
          B.CreateIntToPtr(Intrinsic
                               ? static_cast<llvm::Value *>(B.getInt64(0x188))
                               : Fn->getArg(0),
                           B.getPtrTy(AS)));
      B.CreateRet(B.CreateXor(Load, B.CreateShl(Load, B.getInt64(1))));
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      const auto Text = emitSegmentReads(M, Intrinsic ? BinaryFormat::COFF
                                                      : BinaryFormat::ELF);
      // Both uses take one value; how often C reads it is not pinned.
      std::string Program;
      if (Intrinsic) {
        Program = "#include <stdint.h>\n"
                  "#define __readgsqword(p) UINT64_C(0xfedcba9876543210)\n" +
                  Text;
      } else {
        if (!kNativeSegmentReads)
          continue;
        Program = nativeSegmentHarness(GS) + Text;
      }
      Program +=
          std::string(R"(
int main(void) {
  const uint64_t value = UINT64_C(0xfedcba9876543210);
)") +
          (Intrinsic ? "  const uint64_t offset = 0;\n"
                     : "  segment_setup();\n  values[1] = value;\n"
                       "  const uint64_t offset = segment_offset(0x188);\n") +
          R"(  return read_ordinary_segment(offset) != (value ^ (value << 1));
}
)";
      for (const char *Level : {"-O0", "-O2"})
        compileAndCheck(Program, false, {}, Level);
    }
  }
}

llvm::CallInst *cpuQuery(llvm::IRBuilder<> &B, bool XCR, llvm::Value *Leaf,
                         llvm::Value *Subleaf = nullptr) {
  auto *I32 = B.getInt32Ty();
  auto *Result = llvm::StructType::get(
      B.getContext(), XCR ? llvm::ArrayRef<llvm::Type *>({I32, I32})
                          : llvm::ArrayRef<llvm::Type *>({I32, I32, I32, I32}));
  auto *Type =
      llvm::FunctionType::get(Result,
                              XCR ? llvm::ArrayRef<llvm::Type *>({I32})
                                  : llvm::ArrayRef<llvm::Type *>({I32, I32}),
                              false);
  auto *Asm = llvm::InlineAsm::get(
      Type, XCR ? "xgetbv" : "cpuid",
      XCR ? "={eax},={edx},{ecx},~{memory}"
          : "={eax},={ebx},={ecx},={edx},{eax},{ecx},~{memory}",
      true);
  return XCR ? B.CreateCall(Asm, {Leaf}) : B.CreateCall(Asm, {Leaf, Subleaf});
}

TEST(LLVMCIntrinsicSemantics, ParameterNamesAreStableBeforeNarrowViews) {
  class Names : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      FunctionSym F;
      F.Addr = Address;
      F.Name = "cached_parameters";
      F.ReturnType = NdType::makeInt(8);
      F.Params = {{"input-r8", NdType::makeInt(8)},
                  {"input_r8", NdType::makeInt(8)},
                  {"cpuInfo", NdType::makeInt(8)}};
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  for (bool UseDebug : {false, true}) {
    for (bool PreserveTypes : {false, true}) {
      SCOPED_TRACE(UseDebug);
      SCOPED_TRACE(PreserveTypes);
      llvm::LLVMContext C;
      llvm::Module M("cached-parameters", C);
      M.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(C);
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(
              B.getInt64Ty(), {B.getInt64Ty(), B.getInt64Ty(), B.getInt64Ty()},
              false),
          llvm::GlobalValue::ExternalLinkage, "cached_parameters", M);
      F->getArg(0)->setName("input-r8");
      F->getArg(1)->setName("input_r8");
      F->getArg(2)->setName("cpuInfo");
      rewrite_source::setOriginalVA(*F, 0x1000);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
      auto Consume =
          M.getOrInsertFunction("consume_byte", B.getInt64Ty(), B.getInt8Ty());
      llvm::Value *Result = B.getInt64(0);
      for (auto &Arg : F->args())
        Result = B.CreateXor(
            Result,
            B.CreateCall(Consume, {B.CreateTrunc(&Arg, B.getInt8Ty())}));
      B.CreateRet(Result);
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.PreserveLLVMFunctionTypes = PreserveTypes;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      ASSERT_TRUE(
          LLVMCEmitter().emit(M, OS, Options, UseDebug ? &Debug : nullptr));
      const std::string Program = Text + R"(
uint64_t consume_byte(uint8_t x) { return (uint64_t)x * 1234567u; }
int main(void) {
  const uint64_t values[] = {0, 1, 255, 256, UINT64_MAX,
                            UINT64_C(0xfedcba98765432a1)};
  for (unsigned i = 0; i < 6; ++i)
    for (unsigned j = 0; j < 6; ++j) {
      uint64_t a = values[i], b = values[j], c = ~a;
      uint64_t expected = consume_byte((uint8_t)a) ^ consume_byte((uint8_t)b) ^
                          consume_byte((uint8_t)c);
      if (cached_parameters(a, b, c) != expected) return 1;
    }
  return 0;
}
)";
      for (const char *Level : {"-O0", "-O2"})
        compileAndCheck(Program, false, {}, Level);
    }
  }
}

TEST(LLVMCIntrinsicSemantics, CachedDebugParameterFieldsKeepSignatureNames) {
  class FieldNames : public NullDebugContext {
  public:
    TypeRef Record = NdType::makeStruct({NdType::makeInt(8)});
    FieldNames() {
      Record->SourceName = "ParameterRecord";
      Record->FieldDisplayNames = {"value"};
      Record->FieldDisplayOffsets = {0};
      Record->FieldDisplayTypes = {NdType::makeInt(8)};
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      FunctionSym F;
      F.Addr = Address;
      F.Name = "read_parameter_field";
      F.ReturnType = NdType::makeInt(8);
      F.Params = {{"record-input", NdType::makePtr(Record)},
                  {"record_input", NdType::makeInt(8)}};
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  llvm::LLVMContext C;
  llvm::Module M("cached-parameter-field", C);
  M.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(C);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt64Ty(), {B.getPtrTy(), B.getInt64Ty()},
                              false),
      llvm::GlobalValue::ExternalLinkage, "read_parameter_field", M);
  rewrite_source::setOriginalVA(*F, 0x1000);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
  B.CreateRet(
      B.CreateXor(B.CreateLoad(B.getInt64Ty(), F->getArg(0)), F->getArg(1)));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options, &Debug));
  const std::string Main = R"(
int main(void) {
  ParameterRecord values[] = {{0}, {1}, {UINT64_MAX}, {UINT64_C(0xfedcba9876543210)}};
  for (unsigned i = 0; i < 4; ++i)
    for (unsigned j = 0; j < 4; ++j)
      if (read_parameter_field(&values[i], values[j].value) !=
          (values[i].value ^ values[j].value)) return 1;
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndCheck("#include <stdint.h>\n"
                    "typedef struct ParameterRecord { uint64_t value; } "
                    "ParameterRecord;\n" +
                        Text + Main,
                    false, {}, Level);
}

void checkCPUArrays(bool XCR) {
  {
    SCOPED_TRACE(XCR);
    llvm::LLVMContext C;
    llvm::Module M("cpu-query-arrays", C);
    M.setDataLayout("e-p:64:64");
    M.setTargetTriple(llvm::Triple(llvm::sys::getDefaultTargetTriple()));
    llvm::IRBuilder<> B(C);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(
            B.getVoidTy(),
            {B.getInt32Ty(), B.getInt32Ty(), B.getPtrTy(), B.getInt32Ty()},
            false),
        llvm::GlobalValue::ExternalLinkage, "query_cpu", M);
    F->getArg(3)->setName(XCR ? "xcr" : "cpuInfo");
    auto *Entry = llvm::BasicBlock::Create(C, "entry", F);
    auto *First = llvm::BasicBlock::Create(C, "first", F);
    auto *Second = llvm::BasicBlock::Create(C, "second", F);
    auto *Join = llvm::BasicBlock::Create(C, "join", F);
    B.SetInsertPoint(Entry);
    auto *Initial = cpuQuery(B, XCR, F->getArg(0), F->getArg(1));
    B.CreateCondBr(B.CreateICmpEQ(F->getArg(3), B.getInt32(0)), First, Second);
    B.SetInsertPoint(First);
    auto *A =
        B.CreateExtractValue(cpuQuery(B, XCR, F->getArg(0), F->getArg(1)), 0);
    B.CreateBr(Join);
    B.SetInsertPoint(Second);
    auto *D = B.CreateExtractValue(cpuQuery(B, XCR, F->getArg(0), F->getArg(1)),
                                   XCR ? 1 : 3);
    B.CreateBr(Join);
    B.SetInsertPoint(Join);
    auto *Selected = B.CreatePHI(B.getInt32Ty(), 2);
    Selected->addIncoming(A, First);
    Selected->addIncoming(D, Second);
    const unsigned Fields = XCR ? 2 : 4;
    for (unsigned I = 0; I < Fields; ++I)
      B.CreateStore(B.CreateExtractValue(Initial, I),
                    B.CreateGEP(B.getInt32Ty(), F->getArg(2), B.getInt32(I)));
    B.CreateStore(Selected, B.CreateGEP(B.getInt32Ty(), F->getArg(2),
                                        B.getInt32(Fields)));
    B.CreateRetVoid();
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options));
    const std::string Main = XCR ? R"(
int main(void) {
  unsigned a,b,c,d;
  __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
  if (!(c & (1u << 27))) return 2; /* The host gate requires OSXSAVE. */
  __asm__ volatile("xgetbv" : "=a"(a), "=d"(d) : "c"(0));
  for (unsigned mode = 0; mode < 2; ++mode) {
    uint32_t actual[3] = {0};
    query_cpu(0, 0, actual, mode);
    if (actual[0] != a || actual[1] != d || actual[2] != (mode ? d : a)) return 1;
  }
  return 0;
}
)"
                                 : R"(
int main(void) {
  const unsigned queries[][2] = {{0,0}, {7,0}, {7,1}, {0x80000000,0}};
  for (unsigned i = 0; i < 4; ++i) {
    unsigned a,b,c,d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                     : "a"(queries[i][0]), "c"(queries[i][1]));
    for (unsigned mode = 0; mode < 2; ++mode) {
      uint32_t actual[5] = {0};
      query_cpu(queries[i][0], queries[i][1], actual, mode);
      if (actual[0] != a || actual[1] != b || actual[2] != c ||
          actual[3] != d || actual[4] != (mode ? d : a)) return 1;
    }
  }
  return 0;
}
)";
    for (const char *Level : {"-O0", "-O2"})
      compileAndCheck(Text + Main, false, {}, Level);
  }
}

TEST(LLVMCIntrinsicSemantics, CPUArraysKeepDistinctNamesAcrossBlocks) {
  if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() !=
      llvm::Triple::x86_64)
    GTEST_SKIP() << "Native CPU queries require an x64 host";
  checkCPUArrays(false);
}

TEST(LLVMCIntrinsicSemantics, XGETBVArraysKeepDistinctNamesAcrossBlocks) {
  if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() !=
      llvm::Triple::x86_64)
    GTEST_SKIP() << "Native CPU queries require an x64 host";
  const auto Features = llvm::sys::getHostCPUFeatures();
  if (!Features.lookup("xsave"))
    GTEST_SKIP() << "Native XGETBV requires host OSXSAVE support";
  checkCPUArrays(true);
}

TEST(LLVMCIntrinsicSemantics, CPUQueriesRejectChangedAssemblyContracts) {
  for (bool XCR : {false, true})
    for (unsigned Mutation = 0; Mutation < 9; ++Mutation) {
      SCOPED_TRACE(XCR);
      SCOPED_TRACE(Mutation);
      llvm::LLVMContext C;
      llvm::Module M("changed-cpu-query", C);
      M.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(C);
      const unsigned Words = XCR ? 2 : 4;
      llvm::SmallVector<llvm::Type *, 4> Fields(
          Mutation == 0 ? Words - 1 : Words,
          Mutation == 1 ? B.getInt64Ty() : B.getInt32Ty());
      llvm::Type *Result = llvm::StructType::get(C, Fields, Mutation == 2);
      if (Mutation == 0 && XCR)
        Result = B.getInt32Ty();
      llvm::SmallVector<llvm::Type *, 2> Inputs(
          XCR ? 1 : 2, Mutation == 3 ? B.getInt64Ty() : B.getInt32Ty());
      const std::string Mnemonic = XCR ? "xgetbv" : "cpuid";
      std::string Constraints =
          XCR ? "={eax},={edx},{ecx},~{memory}"
              : "={eax},={ebx},={ecx},={edx},{eax},{ecx},~{memory}";
      // The shortened register tuple is invalid for the CPU query, but must
      // remain valid LLVM assembly so construction reaches our recognizer.
      // Newer LLVM checks output-count/type consistency in InlineAsm::get;
      // a single remaining output also requires a scalar result above.
      if (Mutation == 0)
        Constraints = XCR ? "={eax},{ecx},~{memory}"
                          : "={eax},={ebx},={ecx},{eax},{ecx},~{memory}";
      if (Mutation == 4)
        Constraints += ",~{cc}";
      auto *IA = llvm::InlineAsm::get(
          llvm::FunctionType::get(Result, Inputs, false),
          Mutation == 5 ? Mnemonic + "\n\tnop" : Mnemonic, Constraints,
          Mutation != 6, Mutation == 7,
          Mutation == 8 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(B.getVoidTy(), Inputs, false),
          llvm::GlobalValue::ExternalLinkage, "query_cpu", M);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
      llvm::SmallVector<llvm::Value *, 2> Args;
      for (auto &Arg : F->args())
        Args.push_back(&Arg);
      B.CreateCall(IA, Args);
      B.CreateRetVoid();
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      EXPECT_THROW(LLVMCEmitter().emit(M, OS, Options), std::runtime_error);
    }
}

TEST(LLVMCIntrinsicSemantics,
     CPUQueryAggregateABIIsRefusedBeforeArrayProjection) {
  for (bool XCR : {false, true}) {
    llvm::LLVMContext C;
    llvm::Module M("cpu-aggregate-return", C);
    M.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(C);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getVoidTy(), {}, false),
        llvm::GlobalValue::ExternalLinkage, "query_cpu", M);
    B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
    auto *Query = cpuQuery(B, XCR, B.getInt32(0), B.getInt32(0));
    auto Consume = M.getOrInsertFunction("consume_cpu_aggregate", B.getVoidTy(),
                                         Query->getType());
    B.CreateCall(Consume, {Query});
    B.CreateRetVoid();
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_THROW(LLVMCEmitter().emit(M, OS, Options), std::runtime_error);
  }
}

TEST(LLVMCIntrinsicSemantics,
     HiddenResultAndThisNamesStayBoundToPhysicalArguments) {
  class ResultNames : public NullDebugContext {
  public:
    bool Member = false;
    TypeRef Record =
        NdType::makeStruct({NdType::makeInt(8), NdType::makeInt(8)});
    ResultNames() { Record->SourceName = "ResultRecord"; }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      FunctionSym F;
      F.Name = "write_result";
      F.Addr = Address;
      F.ReturnType = Record;
      if (Member)
        F.Params.emplace_back("this", NdType::makePtr(NdType::makeInt(8)));
      F.Params.emplace_back("result", NdType::makeInt(8));
      return F;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  for (bool Member : {false, true})
    for (bool Preserve : {false, true}) {
      SCOPED_TRACE(Member);
      SCOPED_TRACE(Preserve);
      Debug.Member = Member;
      llvm::LLVMContext C;
      llvm::Module M("hidden-result-names", C);
      M.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(C);
      llvm::SmallVector<llvm::Type *, 3> Inputs;
      if (Member)
        Inputs.push_back(B.getPtrTy());
      Inputs.append({B.getPtrTy(), B.getInt64Ty()});
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(B.getPtrTy(), Inputs, false),
          llvm::GlobalValue::ExternalLinkage, "write_result", M);
      rewrite_source::setOriginalVA(*F, 0x1000);
      B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
      auto *Output = F->getArg(Member ? 1 : 0);
      auto *Value = F->getArg(Member ? 2 : 1);
      B.CreateStore(Value, Output);
      B.CreateStore(B.CreateNot(Value),
                    B.CreateGEP(B.getInt64Ty(), Output, B.getInt64(1)));
      B.CreateRet(Output);
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.Format = BinaryFormat::COFF;
      Options.PreserveLLVMFunctionTypes = Preserve;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options, &Debug));
      std::string Main = R"(
int main(void) {
  const uint64_t values[] = {0, 1, UINT64_MAX, UINT64_C(0xfedcba9876543210)};
  for (unsigned i = 0; i < 4; ++i) {
    ResultRecord actual = {0, 0};
)";
      Main += "    if (write_result(" + std::string(Member ? "0, " : "") +
              "&actual, values[i]) != &actual || actual.first != values[i] || "
              "actual.second != ~values[i]) return 1;\n  }\n return 0;\n}\n";
      for (const char *Level : {"-O0", "-O2"})
        compileAndCheck("#include <stdint.h>\n"
                        "typedef struct ResultRecord { uint64_t first, second; "
                        "} ResultRecord;\n" +
                            Text + Main,
                        false, {}, Level);
    }
}

TEST(LLVMCIntrinsicSemantics, DeadCPUIDRetainsNativeQueryAndBreakpointOrder) {
  const llvm::Triple Host(llvm::sys::getDefaultTargetTriple());
  if (!Host.isOSWindows() || Host.getArch() != llvm::Triple::x86_64)
    GTEST_SKIP()
        << "This native event observer uses Windows x64 single stepping";
  llvm::LLVMContext C;
  llvm::Module M("ordered-cpu-query", C);
  M.setDataLayout("e-p:64:64");
  M.setTargetTriple(llvm::Triple("x86_64-pc-windows-msvc"));
  llvm::IRBuilder<> B(C);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(B.getInt32Ty(), {}, false),
      llvm::GlobalValue::ExternalLinkage, "query_with_breakpoint", M);
  B.SetInsertPoint(llvm::BasicBlock::Create(C, "entry", F));
  cpuQuery(B, false, B.getInt32(0), B.getInt32(0));
  auto *Break =
      llvm::InlineAsm::get(llvm::FunctionType::get(B.getVoidTy(), {}, false),
                           "int3", "~{memory}", true);
  B.CreateCall(Break);
  B.CreateRet(B.CreateExtractValue(
      cpuQuery(B, false, B.getInt32(7), B.getInt32(1)), 0));
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::COFF;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(M, OS, Options));
  const std::string Main = R"(
#include <windows.h>
static volatile unsigned queries, breaks, queries_at_break, bad, steps, active;
static unsigned leaves[8], subleaves[8];
static LONG CALLBACK observe(EXCEPTION_POINTERS *info) {
  CONTEXT *c = info->ContextRecord;
  DWORD code = info->ExceptionRecord->ExceptionCode;
  if (code == EXCEPTION_BREAKPOINT) {
    ++breaks; queries_at_break = queries;
    if (*(const unsigned char *)(uintptr_t)c->Rip == 0xcc) ++c->Rip;
  } else if (code != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
  if (!active) { c->EFlags &= ~256u; return EXCEPTION_CONTINUE_EXECUTION; }
  /* Windows clears TF when delivering an exception. Rearm each continuation. */
  if (++steps > 100000) { bad = 1; c->EFlags &= ~256u; }
  else c->EFlags |= 256u;
  const unsigned char *pc = (const unsigned char *)(uintptr_t)c->Rip;
  if (pc[0] == 0x0f && pc[1] == 0xa2) {
    if (queries < 8) { leaves[queries] = (unsigned)c->Rax;
                       subleaves[queries] = (unsigned)c->Rcx; }
    ++queries;
  }
  return EXCEPTION_CONTINUE_EXECUTION;
}
__attribute__((noinline)) static unsigned trace(unsigned (*fn)(void)) {
  active = 1;
  __asm__ volatile("pushfq; orq $256,(%%rsp); popfq" ::: "memory", "cc");
  unsigned result = fn();
  active = 0;
  __asm__ volatile("pushfq; andq $-257,(%%rsp); popfq" ::: "memory", "cc");
  return result;
}
int main(void) {
  /* push rbx; CPUID(0,0); INT3; CPUID(7,1); pop rbx; ret */
  const unsigned char bytes[] = {0x53,0x31,0xc0,0x31,0xc9,0x0f,0xa2,0xcc,
    0xb8,7,0,0,0,0xb9,1,0,0,0,0x0f,0xa2,0x5b,0xc3};
  void *native = VirtualAlloc(0, sizeof(bytes), MEM_COMMIT|MEM_RESERVE, PAGE_EXECUTE_READWRITE);
  if (!native) return 10;
  __builtin_memcpy(native, bytes, sizeof(bytes));
  FlushInstructionCache(GetCurrentProcess(), native, sizeof(bytes));
  void *handler = AddVectoredExceptionHandler(1, observe);
  if (!handler) return 11;
  unsigned reference = trace((unsigned (*)(void))native);
  if (bad || queries != 2 || breaks != 1 || queries_at_break != 1 ||
      leaves[0] != 0 || subleaves[0] != 0 || leaves[1] != 7 || subleaves[1] != 1) return 1;
  queries = breaks = queries_at_break = bad = steps = 0;
  unsigned actual = trace(query_with_breakpoint);
  RemoveVectoredExceptionHandler(handler);
  VirtualFree(native, 0, MEM_RELEASE);
  if (bad || queries != 2 || breaks != 1 || queries_at_break != 1 ||
      leaves[0] != 0 || subleaves[0] != 0 || leaves[1] != 7 || subleaves[1] != 1) return 2;
  return actual != reference;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndCheck(Text + Main, false, {}, Level);
}

static void checkNativeRmwMemory(NdOp Opcode) {
  if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() !=
      llvm::Triple::x86_64)
    GTEST_SKIP() << "Native x64 memory operations require an x64 host";
  llvm::LLVMContext Context;
  llvm::Module Module("native-rmw", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  std::string Driver, Declarations;
  for (unsigned Bytes : {1U, 2U, 4U, 8U})
    for (auto Space :
         {NdMemoryAddressSpace::Default, NdMemoryAddressSpace::X86FS,
          NdMemoryAddressSpace::X86GS})
      for (bool Live : {false, true}) {
        const auto Plan = x86AtomicRmwPlan(Arch::X64, Opcode, Bytes, Space);
        ASSERT_TRUE(Plan);
        const auto Name = "atomic_update_" + std::to_string(Bytes) + "_" +
                          std::to_string(static_cast<unsigned>(Space)) + "_" +
                          std::to_string(Live);
        auto *Word = B.getIntNTy(Bytes * 8);
        auto *Pointer = B.getPtrTy(llvmX86MemoryAddressSpace(Space));
        auto *Type = llvm::FunctionType::get(Word, {Pointer, Word}, false);
        auto *Fn = llvm::Function::Create(
            llvm::FunctionType::get(Live ? Word : B.getVoidTy(),
                                    {Pointer, Word}, false),
            llvm::GlobalValue::ExternalLinkage, Name, Module);
        Fn->getArg(0)->setName("neverd_atomic_value");
        B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
        auto *Assembly = llvm::InlineAsm::get(Type, Plan->assembly(),
                                              Plan->constraints(), true);
        auto *Old = B.CreateCall(Assembly, {Fn->getArg(0), Fn->getArg(1)});
        if (Live)
          B.CreateRet(Old);
        else
          B.CreateRetVoid();
        // Segment-relative functions are compiled but must not touch the
        // host's TLS. The default-space calls exercise live and dead results.
        if (Space != NdMemoryAddressSpace::Default)
          continue;
        const auto CWord = "uint" + std::to_string(Bytes * 8) + "_t";
        Declarations +=
            (Live ? CWord : "void") + " " + Name + "(void *, " + CWord + ");\n";
        Driver += "for (unsigned offset=8; offset<24; ++offset) {\n";
        Driver += CWord + " initial = (" + CWord +
                  ")UINT64_C(0x8877665544332211), desired = (" + CWord +
                  ")UINT64_C(0x123456789abcdef0), current;\n";
        Driver += "memset(storage, 0x5a, sizeof(storage));\n"
                  "memcpy(storage+offset, &initial, sizeof(initial));\n";
        Driver += Live ? CWord + " old = " : "";
        Driver += Name + "((void *)(storage+offset), desired);\n";
        if (Live)
          Driver += "if (old != initial) return 1;\n";
        const std::string Expected = Opcode == NdOp::ATOMIC_ADD
                                         ? "(" + CWord + ")(initial + desired)"
                                         : "desired";
        Driver += "memcpy(&current, storage+offset, sizeof(current));\n"
                  "if (current != " +
                  Expected +
                  ") return 2;\n"
                  "for (unsigned i=0; i<sizeof(storage); ++i)\n"
                  " if ((i<offset || i>=offset+sizeof(current)) && "
                  "storage[i]!=0x5a) return 3;\n}\n";
      }
  ASSERT_FALSE(llvm::verifyModule(Module, &llvm::errs()));
  llvm::SmallString<128> IRPath;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-native-rmw", "ll", IRPath));
  llvm::FileRemover RemoveIR(IRPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream IR(IRPath, EC);
    ASSERT_FALSE(EC);
    Module.print(IR, nullptr);
  }
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.PreserveLLVMFunctionTypes = true;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options));
  EXPECT_EQ(Text.find("__atomic_exchange_n"), std::string::npos) << Text;
  EXPECT_EQ(Text.find("__atomic_fetch_add"), std::string::npos) << Text;
  EXPECT_NE(Text.find(Opcode == NdOp::ATOMIC_ADD ? "lock xadd" : "xchg"),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find("%%fs:"), std::string::npos) << Text;
  EXPECT_NE(Text.find("%%gs:"), std::string::npos) << Text;
  const std::string Main = "\n#include <string.h>\nint main(void) {\n"
                           "_Alignas(64) unsigned char storage[64];\n" +
                           Driver + "return 0;\n}\n";
  for (const char *Level : {"-O0", "-O2"}) {
    compileAndCheck(Text + Main, false, {}, Level, true);
    // Compile the original LLVM assembly too: the C recognizer uses a
    // separate constraint spelling and cannot validate LLVM code generation.
    compileAndCheck("#include <stdint.h>\n" + Declarations + Main, false, {},
                    Level, true, IRPath);
  }
}

TEST(LLVMCIntrinsicSemantics, NativeExchangeKeepsDeadWritesAndUnalignedBytes) {
  checkNativeRmwMemory(NdOp::ATOMIC_XCHG);
}

TEST(LLVMCIntrinsicSemantics, NativeAdditionKeepsDeadWritesAndUnalignedBytes) {
  checkNativeRmwMemory(NdOp::ATOMIC_ADD);
}

TEST(LLVMCIntrinsicSemantics, AFreezeKeepsWhatALockedUpdateRead) {
  if (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch() !=
      llvm::Triple::x86_64)
    GTEST_SKIP() << "Native x64 memory operations require an x64 host";
  for (const NdOp Opcode : {NdOp::ATOMIC_ADD, NdOp::ATOMIC_XCHG}) {
    llvm::LLVMContext Context;
    llvm::Module Module("frozen-rmw", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    const auto Plan =
        x86AtomicRmwPlan(Arch::X64, Opcode, 8, NdMemoryAddressSpace::Default);
    ASSERT_TRUE(Plan);
    auto *Type = llvm::FunctionType::get(B.getInt64Ty(),
                                         {B.getPtrTy(), B.getInt64Ty()}, false);
    auto *Fn = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                      "update", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    auto *Old = B.CreateCall(
        llvm::InlineAsm::get(Type, Plan->assembly(), Plan->constraints(), true),
        {Fn->getArg(0), Fn->getArg(1)});
    B.CreateRet(B.CreateFreeze(B.CreateAdd(Old, B.getInt64(1))));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.PreserveLLVMFunctionTypes = true;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(Module, OS, Options));
    Text += std::string("\nint main(void) {\n  uint64_t word = 40;\n"
                        "  return update(&word, 2) != 41 || word != ") +
            (Opcode == NdOp::ATOMIC_ADD ? "42" : "2") + ";\n}\n";
    for (const char *Level : {"-O0", "-O2"})
      compileAndCheck(Text, false, {}, Level, true);
  }
}

static void checkNativeRmwContract(NdOp Opcode) {
  for (bool Live : {false, true})
    for (unsigned Mutation = 0; Mutation < 10; ++Mutation) {
      SCOPED_TRACE(Live);
      SCOPED_TRACE(Mutation);
      llvm::LLVMContext Context;
      llvm::Module Module("changed-exchange", Context);
      Module.setDataLayout("e-p:64:64");
      llvm::IRBuilder<> B(Context);
      const auto Plan =
          x86AtomicRmwPlan(Arch::X64, Opcode, 8, NdMemoryAddressSpace::Default);
      auto *Type = llvm::FunctionType::get(
          B.getInt64Ty(), {B.getPtrTy(Mutation == 8 ? 1 : 0), B.getInt64Ty()},
          false);
      auto *Fn = llvm::Function::Create(
          Type, llvm::GlobalValue::ExternalLinkage, "exchange", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
      auto *Assembly = llvm::InlineAsm::get(
          Type, Plan->assembly() + (Mutation == 0 ? "\n\tnop" : ""),
          Plan->constraints() + (Mutation == 1 ? ",~{cc}" : ""), Mutation != 2,
          Mutation == 3,
          Mutation == 4 ? llvm::InlineAsm::AD_Intel : llvm::InlineAsm::AD_ATT);
      auto *Call = B.CreateCall(Assembly, {Fn->getArg(0), Fn->getArg(1)});
      if (Mutation == 5)
        Call->addFnAttr(llvm::Attribute::NoSync);
      if (Mutation == 6)
        Call->setMemoryEffects(llvm::MemoryEffects::readOnly());
      if (Mutation == 7)
        Call->setCallingConv(llvm::CallingConv::Fast);
      B.CreateRet(Live ? static_cast<llvm::Value *>(Call) : B.getInt64(0));
      CEmitterOptions Options;
      Options.TheArch = Mutation == 9 ? Arch::X86 : Arch::X64;
      Options.PreserveLLVMFunctionTypes = true;
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      EXPECT_THROW(LLVMCEmitter().emit(Module, OS, Options),
                   std::invalid_argument);
    }
}

TEST(LLVMCIntrinsicSemantics, NativeExchangeRejectsChangedContracts) {
  checkNativeRmwContract(NdOp::ATOMIC_XCHG);
}

TEST(LLVMCIntrinsicSemantics, NativeAdditionRejectsChangedContracts) {
  checkNativeRmwContract(NdOp::ATOMIC_ADD);
}

/// The C of \p IR for \p Architecture as one unit that names what it leaves
/// out, with \p Refused taking those names.
std::string emitUnit(const char *IR, Arch Architecture, const char *Triple,
                     std::vector<CEmitterOptions::RefusedDefinition> &Refused,
                     bool Includes = false) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(IR, Error, Context);
  EXPECT_TRUE(Module) << Error.getMessage().str();
  if (!Module)
    return {};
  Module->setTargetTriple(llvm::Triple(Triple));
  CEmitterOptions Options;
  Options.TheArch = Architecture;
  Options.EmitIncludes = Includes;
  Options.RefusedDefinitions = &Refused;
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options));
  return Text;
}

/// Whether \p Compiler builds the C \p Source to an object with
/// \p Arguments, its diagnostics in \p Diagnostics when it does not.
bool buildsObject(llvm::StringRef Compiler,
                  llvm::ArrayRef<llvm::StringRef> Arguments,
                  llvm::StringRef Source, std::string &Diagnostics) {
  llvm::SmallString<128> Input, Output, Errors;
  if (llvm::sys::fs::createTemporaryFile("neverd-unit", "c", Input) ||
      llvm::sys::fs::createTemporaryFile("neverd-unit", "o", Output) ||
      llvm::sys::fs::createTemporaryFile("neverd-unit", "err", Errors))
    return false;
  llvm::FileRemover RemoveInput(Input), RemoveOutput(Output),
      RemoveErrors(Errors);
  {
    std::error_code EC;
    llvm::raw_fd_ostream OS(Input, EC);
    if (EC)
      return false;
    OS << Source;
  }
  std::vector<llvm::StringRef> Command = {Compiler};
  Command.insert(Command.end(), Arguments.begin(), Arguments.end());
  Command.insert(Command.end(), {"-w", "-c", Input, "-o", Output});
  const std::optional<llvm::StringRef> Redirects[] = {
      llvm::StringRef(), llvm::StringRef(), Errors.str()};
  const int Status =
      llvm::sys::ExecuteAndWait(Compiler, Command, std::nullopt, Redirects, 60);
  if (auto Log = llvm::MemoryBuffer::getFile(Errors))
    Diagnostics = (*Log)->getBuffer().str();
  return Status == 0;
}

TEST(LLVMCIntrinsicSemantics, HeaderScalarIntrinsicsNameTheirTargetFeature) {
  // The header defines PDEP, PEXT and the CRC32 steps inline, for a caller
  // that has the feature. The function that calls one names it, so the unit
  // builds with no option.
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  const std::string Text =
      emitUnit(R"ir(
declare i64 @llvm.x86.bmi.pdep.64(i64, i64)
declare i32 @llvm.x86.bmi.pext.32(i32, i32)
declare i32 @llvm.x86.sse42.crc32.32.8(i32, i8)
define i64 @deposit(i64 %value, i64 %mask) {
  %r = call i64 @llvm.x86.bmi.pdep.64(i64 %value, i64 %mask)
  ret i64 %r
}
define i32 @extract(i32 %value, i32 %mask) {
  %r = call i32 @llvm.x86.bmi.pext.32(i32 %value, i32 %mask)
  ret i32 %r
}
define i32 @checksum(i32 %sum, i8 %byte) {
  %r = call i32 @llvm.x86.sse42.crc32.32.8(i32 %sum, i8 %byte)
  ret i32 %r
}
define i32 @plain(i32 %a) {
  %r = add i32 %a, 1
  ret i32 %r
}
)ir",
               Arch::X64, "x86_64-linux-gnu", Refused, true);
  EXPECT_TRUE(Refused.empty()) << Refused.front().Reason;
  EXPECT_NE(Text.find("target(\"bmi2\")"), std::string::npos) << Text;
  EXPECT_NE(Text.find("target(\"crc32\")"), std::string::npos) << Text;
  const size_t Plain = Text.rfind("plain(");
  ASSERT_NE(Plain, std::string::npos) << Text;
  const size_t Line = Text.rfind('\n', Text.rfind('\n', Plain) - 1);
  EXPECT_EQ(Text.substr(Line, Plain - Line).find("target("), std::string::npos)
      << Text;
  const auto Compiler = llvm::sys::findProgramByName("clang");
  std::string Diagnostics;
  if (Compiler && neverd::test::hostRunsX86())
    EXPECT_TRUE(buildsObject(*Compiler, {}, Text, Diagnostics))
        << Diagnostics << "\n"
        << Text;
}

TEST(LLVMCIntrinsicSemantics, VectorOperationsPrintAsTheirHeaderIntrinsics) {
  // Scalarizing leaves a target vector intrinsic whole. It prints as the
  // header's intrinsic of its lane type, each vector operand converted to
  // the header's type and an immediate as the constant the header takes.
  struct Case {
    Arch Architecture;
    const char *Triple;
    std::vector<llvm::StringRef> Build;
    const char *IR;
    std::vector<const char *> Spellings;
  };
  const Case Cases[] = {
      {Arch::AArch64,
       "aarch64-linux-gnu",
       {"-target", "aarch64-linux-gnu",
        "-march=armv8.4-a+aes+sha2+sha3+sm4+fp16"},
       R"ir(
declare <4 x i32> @llvm.aarch64.neon.sqshl.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @llvm.aarch64.neon.uqrshl.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @llvm.aarch64.neon.sqshlu.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i16> @llvm.aarch64.neon.sqrshrn.v4i16(<4 x i32>, i32)
declare <8 x i8> @llvm.aarch64.neon.sqshrun.v8i8(<8 x i16>, i32)
declare <16 x i8> @llvm.aarch64.crypto.aese(<16 x i8>, <16 x i8>)
declare <4 x i32> @llvm.aarch64.crypto.sha1c(<4 x i32>, i32, <4 x i32>)
declare <4 x i32> @llvm.aarch64.crypto.sm3tt2a(<4 x i32>, <4 x i32>, <4 x i32>, i64)
declare <16 x i8> @llvm.aarch64.neon.pmull64(i64, i64)
declare <8 x i16> @llvm.aarch64.neon.pmull.v8i16(<8 x i8>, <8 x i8>)
declare <4 x float> @llvm.aarch64.neon.fmulx.v4f32(<4 x float>, <4 x float>)
declare <2 x float> @llvm.aarch64.neon.fcvtxn.v2f32.v2f64(<2 x double>)
declare <2 x i32> @llvm.aarch64.neon.urecpe.v2i32(<2 x i32>)
define <4 x i32> @shifts(<4 x i32> %a, <4 x i32> %b) {
  %s = call <4 x i32> @llvm.aarch64.neon.sqshl.v4i32(<4 x i32> %a, <4 x i32> %b)
  %u = call <4 x i32> @llvm.aarch64.neon.uqrshl.v4i32(<4 x i32> %s, <4 x i32> %b)
  %l = call <4 x i32> @llvm.aarch64.neon.sqshlu.v4i32(<4 x i32> %u, <4 x i32> splat (i32 3))
  ret <4 x i32> %l
}
define <4 x i16> @narrow(<4 x i32> %a) {
  %n = call <4 x i16> @llvm.aarch64.neon.sqrshrn.v4i16(<4 x i32> %a, i32 10)
  ret <4 x i16> %n
}
define <8 x i8> @narrow_unsigned(<8 x i16> %a) {
  %n = call <8 x i8> @llvm.aarch64.neon.sqshrun.v8i8(<8 x i16> %a, i32 3)
  ret <8 x i8> %n
}
define <16 x i8> @cipher(<16 x i8> %data, <16 x i8> %key) {
  %r = call <16 x i8> @llvm.aarch64.crypto.aese(<16 x i8> %data, <16 x i8> %key)
  ret <16 x i8> %r
}
define <4 x i32> @hash(<4 x i32> %a, i32 %e, <4 x i32> %w) {
  %c = call <4 x i32> @llvm.aarch64.crypto.sha1c(<4 x i32> %a, i32 %e, <4 x i32> %w)
  %t = call <4 x i32> @llvm.aarch64.crypto.sm3tt2a(<4 x i32> %c, <4 x i32> %a, <4 x i32> %w, i64 2)
  ret <4 x i32> %t
}
define <16 x i8> @carryless(i64 %a, i64 %b) {
  %p = call <16 x i8> @llvm.aarch64.neon.pmull64(i64 %a, i64 %b)
  ret <16 x i8> %p
}
define <8 x i16> @carryless_bytes(<8 x i8> %a, <8 x i8> %b) {
  %p = call <8 x i16> @llvm.aarch64.neon.pmull.v8i16(<8 x i8> %a, <8 x i8> %b)
  ret <8 x i16> %p
}
define <4 x i32> @extended(<4 x i32> %a, <4 x i32> %b) {
  %x = bitcast <4 x i32> %a to <4 x float>
  %y = bitcast <4 x i32> %b to <4 x float>
  %m = call <4 x float> @llvm.aarch64.neon.fmulx.v4f32(<4 x float> %x, <4 x float> %y)
  %r = bitcast <4 x float> %m to <4 x i32>
  ret <4 x i32> %r
}
define <2 x i32> @narrow_odd(<2 x i64> %a) {
  %d = bitcast <2 x i64> %a to <2 x double>
  %f = call <2 x float> @llvm.aarch64.neon.fcvtxn.v2f32.v2f64(<2 x double> %d)
  %r = bitcast <2 x float> %f to <2 x i32>
  %e = call <2 x i32> @llvm.aarch64.neon.urecpe.v2i32(<2 x i32> %r)
  ret <2 x i32> %e
}
)ir",
       {"vqshlq_s32((int32x4_t)(", "vqrshlq_u32((uint32x4_t)(",
        "vqshluq_n_s32((int32x4_t)(", ", 3)", "vqrshrn_n_s32((int32x4_t)(",
        ", 10)", "vqshrun_n_s16((int16x8_t)(", "vaeseq_u8((uint8x16_t)(",
        "vsha1cq_u32((uint32x4_t)(", "(uint32_t)(",
        "vsm3tt2aq_u32((uint32x4_t)(", ", 2)",
        "vreinterpretq_u8_p128(vmull_p64((poly64_t)(", "vmull_p8((poly8x8_t)(",
        "vmulxq_f32((float32x4_t)(", "vcvtx_f32_f64((float64x2_t)(",
        "vrecpe_u32((uint32x2_t)("}},
      {Arch::ARM,
       "armv8-linux-gnueabihf",
       {"-target", "armv8-linux-gnueabihf", "-mfpu=crypto-neon-fp-armv8"},
       R"ir(
declare <4 x i16> @llvm.arm.neon.vqshiftns.v4i16(<4 x i32>, <4 x i32>)
declare <4 x i32> @llvm.arm.neon.vqshiftu.v4i32(<4 x i32>, <4 x i32>)
declare <4 x i32> @llvm.arm.neon.vqdmull.v4i32(<4 x i16>, <4 x i16>)
declare <8 x i16> @llvm.arm.neon.vqrdmulh.v8i16(<8 x i16>, <8 x i16>)
declare <8 x i16> @llvm.arm.neon.vmullp.v8i16(<8 x i8>, <8 x i8>)
declare <16 x i8> @llvm.arm.neon.aesmc(<16 x i8>)
define <4 x i16> @narrow(<4 x i32> %a) {
  %n = call <4 x i16> @llvm.arm.neon.vqshiftns.v4i16(<4 x i32> %a, <4 x i32> splat (i32 -5))
  ret <4 x i16> %n
}
define <4 x i32> @shift(<4 x i32> %a, <4 x i32> %b) {
  %s = call <4 x i32> @llvm.arm.neon.vqshiftu.v4i32(<4 x i32> %a, <4 x i32> %b)
  ret <4 x i32> %s
}
define <4 x i32> @doubling(<4 x i16> %a, <4 x i16> %b) {
  %d = call <4 x i32> @llvm.arm.neon.vqdmull.v4i32(<4 x i16> %a, <4 x i16> %b)
  ret <4 x i32> %d
}
define <8 x i16> @rounding(<8 x i16> %a, <8 x i16> %b) {
  %d = call <8 x i16> @llvm.arm.neon.vqrdmulh.v8i16(<8 x i16> %a, <8 x i16> %b)
  ret <8 x i16> %d
}
define <8 x i16> @carryless(<8 x i8> %a, <8 x i8> %b) {
  %p = call <8 x i16> @llvm.arm.neon.vmullp.v8i16(<8 x i8> %a, <8 x i8> %b)
  ret <8 x i16> %p
}
define <16 x i8> @mix(<16 x i8> %a) {
  %m = call <16 x i8> @llvm.arm.neon.aesmc(<16 x i8> %a)
  ret <16 x i8> %m
}
)ir",
       {"vqshrn_n_s32((int32x4_t)(", ", 5)", "vqshlq_u32((uint32x4_t)(",
        "(int32x4_t)(", "vqdmull_s16((int16x4_t)(",
        "vqrdmulhq_s16((int16x8_t)(", "vmull_p8((poly8x8_t)(",
        "vaesmcq_u8((uint8x16_t)("}},
      {Arch::X64,
       "x86_64-linux-gnu",
       {},
       R"ir(
declare i32 @llvm.x86.sse42.pcmpistri128(<16 x i8>, <16 x i8>, i8)
declare i32 @llvm.x86.sse42.pcmpestric128(<16 x i8>, i32, <16 x i8>, i32, i8)
declare <16 x i8> @llvm.x86.sse42.pcmpistrm128(<16 x i8>, <16 x i8>, i8)
declare <8 x i16> @llvm.x86.sse41.mpsadbw(<16 x i8>, <16 x i8>, i8)
declare <2 x i64> @llvm.x86.pclmulqdq(<2 x i64>, <2 x i64>, i8)
declare <8 x i32> @llvm.x86.avx2.permd(<8 x i32>, <8 x i32>)
declare <4 x i32> @llvm.x86.sha1rnds4(<4 x i32>, <4 x i32>, i8)
declare <2 x i64> @llvm.x86.aesni.aesenc(<2 x i64>, <2 x i64>)
declare <2 x i64> @llvm.x86.aesni.aesenclast(<2 x i64>, <2 x i64>)
declare <2 x i64> @llvm.x86.aesni.aesdec(<2 x i64>, <2 x i64>)
declare <2 x i64> @llvm.x86.aesni.aesdeclast(<2 x i64>, <2 x i64>)
declare <2 x i64> @llvm.x86.aesni.aesimc(<2 x i64>)
declare <2 x i64> @llvm.x86.aesni.aeskeygenassist(<2 x i64>, i8)
define i32 @strings(<16 x i8> %a, <16 x i8> %b, i32 %la, i32 %lb) {
  %i = call i32 @llvm.x86.sse42.pcmpistri128(<16 x i8> %a, <16 x i8> %b, i8 12)
  %c = call i32 @llvm.x86.sse42.pcmpestric128(<16 x i8> %a, i32 %la, <16 x i8> %b, i32 %lb, i8 8)
  %r = add i32 %i, %c
  ret i32 %r
}
define <16 x i8> @mask(<16 x i8> %a, <16 x i8> %b) {
  %m = call <16 x i8> @llvm.x86.sse42.pcmpistrm128(<16 x i8> %a, <16 x i8> %b, i8 72)
  ret <16 x i8> %m
}
define <8 x i16> @sad(<16 x i8> %a, <16 x i8> %b) {
  %s = call <8 x i16> @llvm.x86.sse41.mpsadbw(<16 x i8> %a, <16 x i8> %b, i8 5)
  ret <8 x i16> %s
}
define <2 x i64> @carryless(<2 x i64> %a, <2 x i64> %b) {
  %p = call <2 x i64> @llvm.x86.pclmulqdq(<2 x i64> %a, <2 x i64> %b, i8 17)
  ret <2 x i64> %p
}
define <8 x i32> @permute(<8 x i32> %a, <8 x i32> %index) {
  %p = call <8 x i32> @llvm.x86.avx2.permd(<8 x i32> %a, <8 x i32> %index)
  ret <8 x i32> %p
}
define <4 x i32> @rounds(<4 x i32> %a, <4 x i32> %b) {
  %r = call <4 x i32> @llvm.x86.sha1rnds4(<4 x i32> %a, <4 x i32> %b, i8 6)
  ret <4 x i32> %r
}
define <2 x i64> @aes(<2 x i64> %state, <2 x i64> %key) {
  %e = call <2 x i64> @llvm.x86.aesni.aesenc(<2 x i64> %state, <2 x i64> %key)
  %el = call <2 x i64> @llvm.x86.aesni.aesenclast(<2 x i64> %e, <2 x i64> %key)
  %d = call <2 x i64> @llvm.x86.aesni.aesdec(<2 x i64> %el, <2 x i64> %key)
  %dl = call <2 x i64> @llvm.x86.aesni.aesdeclast(<2 x i64> %d, <2 x i64> %key)
  %m = call <2 x i64> @llvm.x86.aesni.aesimc(<2 x i64> %dl)
  %k = call <2 x i64> @llvm.x86.aesni.aeskeygenassist(<2 x i64> %m, i8 27)
  ret <2 x i64> %k
}
)ir",
       // The instruction reads two bits of SHA1RNDS4's immediate, and the
       // header takes no more.
       {"_mm_cmpistri((__m128i)(",
        ", 12)",
        "_mm_cmpestrc((__m128i)(",
        "(int)(",
        "_mm_cmpistrm((__m128i)(",
        ", 72)",
        "_mm_mpsadbw_epu8((__m128i)(",
        "_mm_clmulepi64_si128((__m128i)(",
        ", 17)",
        "_mm256_permutevar8x32_epi32((__m256i)(",
        "_mm_sha1rnds4_epu32((__m128i)(",
        ", 2)",
        "_mm_aesenc_si128((__m128i)(",
        "_mm_aesenclast_si128((__m128i)(",
        "_mm_aesdec_si128((__m128i)(",
        "_mm_aesdeclast_si128((__m128i)(",
        "_mm_aesimc_si128((__m128i)(",
        "_mm_aeskeygenassist_si128((__m128i)(",
        ", 27)",
        "sse4.2",
        "sse4.1",
        "pclmul",
        "avx2",
        "sha",
        "aes"}}};
  const auto Compiler = llvm::sys::findProgramByName("clang");
  for (const Case &Target : Cases) {
    SCOPED_TRACE(Target.Triple);
    std::vector<CEmitterOptions::RefusedDefinition> Refused;
    const std::string Text =
        emitUnit(Target.IR, Target.Architecture, Target.Triple, Refused, true);
    EXPECT_TRUE(Refused.empty()) << Refused.front().Reason;
    for (const char *Spelling : Target.Spellings)
      EXPECT_NE(Text.find(Spelling), std::string::npos) << Spelling << "\n"
                                                        << Text;
    EXPECT_EQ(Text.find("llvm_"), std::string::npos) << Text;
    // The x86 unit builds with no option: each function names the features
    // its header intrinsics need. The ARM units build for a processor that
    // has the instructions. A host without the target's headers, or of
    // another architecture for the x86 unit, cannot say whether the C builds.
    std::string Diagnostics;
    if (!Compiler || !buildsObject(*Compiler, Target.Build,
                                   Target.Architecture == Arch::X64
                                       ? "#include <immintrin.h>\n"
                                       : "#include <arm_neon.h>\n",
                                   Diagnostics))
      continue;
    EXPECT_TRUE(buildsObject(*Compiler, Target.Build, Text, Diagnostics))
        << Diagnostics << "\n"
        << Text;
  }
}

TEST(LLVMCIntrinsicSemantics, AnMSVCBlockTakesNoOperandAndSetsNoResult) {
  // x86 assembly the writer has no C for prints as an MSVC block, which
  // spells the instruction alone. An operand has no place there, nor a
  // result something reads: `rdpru` printed `__asm { rdpru selector }` and
  // left its result unset. A unit leaves such a definition out and names it.
  const char *IR = R"ir(
define i32 @reads_processor_register(i32 %selector) {
  %pair = call { i32, i32 } asm sideeffect "rdpru", "={eax},={edx},{ecx}"(i32 %selector)
  %low = extractvalue { i32, i32 } %pair, 0
  ret i32 %low
}
define void @serializes() {
  call void asm sideeffect "serialize", ""()
  ret void
}
define void @interrupts() {
  call void asm sideeffect "int $0", "i,~{memory}"(i32 44)
  ret void
}
)ir";
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  const std::string Text = emitUnit(IR, Arch::X64, "x86_64-linux-gnu", Refused);
  ASSERT_EQ(Refused.size(), 1u) << Text;
  EXPECT_EQ(Refused[0].Name, "reads_processor_register");
  EXPECT_EQ(Refused[0].Reason, "unsupported x86 inline assembly in C: rdpru");
  EXPECT_EQ(Text.find("__asm { rdpru"), std::string::npos) << Text;
  // An instruction without operands keeps its block, and so does one whose
  // one operand is an immediate, which the block spells as its integer.
  EXPECT_NE(Text.find(" serializes("), std::string::npos) << Text;
  EXPECT_NE(Text.find("serialize }"), std::string::npos) << Text;
  EXPECT_NE(Text.find("__asm { int 0x2C }"), std::string::npos) << Text;
}

TEST(LLVMCIntrinsicSemantics, RandomDrawsSetBothFieldsOfTheirRecord) {
  // RDRAND and RDSEED run as `rdrand $0; setc $1`: a value and its CF byte,
  // the two fields of the call's record. LLVM C printed each as an MSVC
  // block, `__asm { rdrand }`, and read both fields unset.
  const char *IR = R"ir(
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
define i64 @draw() {
  %random = call { i64, i8 } asm sideeffect "rdrand $0\0A\09setc $1", "=r,=q,~{flags}"()
  %value = extractvalue { i64, i8 } %random, 0
  %ok = extractvalue { i64, i8 } %random, 1
  %wide = zext i8 %ok to i64
  %r = xor i64 %value, %wide
  ret i64 %r
}
define void @discard() {
  %random = call { i16, i8 } asm sideeffect "rdseed $0\0A\09setc $1", "=r,=q,~{flags}"()
  ret void
}
)ir";
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  const std::string Text =
      emitUnit(IR, Arch::X64, "x86_64-linux-gnu", Refused, true);
  EXPECT_TRUE(Refused.empty()) << Refused.front().Reason;
  EXPECT_NE(Text.find("__asm__ volatile(\"rdrand %0\\n\\tsetc %1\" : \"=r\"("),
            std::string::npos)
      << Text;
  EXPECT_NE(Text.find(".field_1) : : \"cc\");"), std::string::npos) << Text;
  // A draw nothing reads still runs, at its own width.
  EXPECT_NE(Text.find("{ uint16_t neverd_value; uint8_t neverd_ok; "
                      "__asm__ volatile(\"rdseed %0\\n\\tsetc %1\""),
            std::string::npos)
      << Text;
  EXPECT_EQ(Text.find("__asm {"), std::string::npos) << Text;
  // Only an x86 host builds the assembly, as for the header intrinsics.
  const auto Compiler = llvm::sys::findProgramByName("clang");
  std::string Diagnostics;
  if (Compiler &&
      buildsObject(*Compiler, {}, "#include <immintrin.h>\n", Diagnostics))
    EXPECT_TRUE(buildsObject(*Compiler, {}, Text, Diagnostics))
        << Diagnostics << "\n"
        << Text;
}

TEST(LLVMCIntrinsicSemantics, AVectorOperationTheHeaderCannotTakeIsRefused) {
  // The header takes these counts as constants in a range. A count that is
  // not one, or lies outside it, has no header spelling, and neither has an
  // intrinsic of another architecture: the unit is refused, not guessed.
  struct Case {
    Arch Architecture;
    const char *Triple;
    const char *IR;
  };
  const Case Cases[] = {{Arch::AArch64, "aarch64-linux-gnu", R"ir(
declare <4 x i32> @llvm.aarch64.neon.sqshlu.v4i32(<4 x i32>, <4 x i32>)
define <4 x i32> @variable(<4 x i32> %a, <4 x i32> %count) {
  %l = call <4 x i32> @llvm.aarch64.neon.sqshlu.v4i32(<4 x i32> %a, <4 x i32> %count)
  ret <4 x i32> %l
}
)ir"},
                        {Arch::AArch64, "aarch64-linux-gnu", R"ir(
declare <4 x i32> @llvm.aarch64.neon.sqshlu.v4i32(<4 x i32>, <4 x i32>)
define <4 x i32> @too_far(<4 x i32> %a) {
  %l = call <4 x i32> @llvm.aarch64.neon.sqshlu.v4i32(<4 x i32> %a, <4 x i32> splat (i32 32))
  ret <4 x i32> %l
}
)ir"},
                        {Arch::ARM, "armv8-linux-gnueabihf", R"ir(
declare <4 x i16> @llvm.arm.neon.vqshiftns.v4i16(<4 x i32>, <4 x i32>)
define <4 x i16> @left(<4 x i32> %a) {
  %n = call <4 x i16> @llvm.arm.neon.vqshiftns.v4i16(<4 x i32> %a, <4 x i32> splat (i32 3))
  ret <4 x i16> %n
}
)ir"},
                        {Arch::X64, "x86_64-linux-gnu", R"ir(
declare <16 x i8> @llvm.aarch64.crypto.aese(<16 x i8>, <16 x i8>)
define <16 x i8> @foreign(<16 x i8> %data, <16 x i8> %key) {
  %r = call <16 x i8> @llvm.aarch64.crypto.aese(<16 x i8> %data, <16 x i8> %key)
  ret <16 x i8> %r
}
)ir"}};
  for (const Case &Target : Cases) {
    SCOPED_TRACE(Target.IR);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(Target.IR, Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    Module->setTargetTriple(llvm::Triple(Target.Triple));
    CEmitterOptions Options;
    Options.TheArch = Target.Architecture;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    try {
      (void)LLVMCEmitter().emit(*Module, OS, Options);
      FAIL() << "a vector operation with no header spelling printed: " << Text;
    } catch (const std::runtime_error &Refusal) {
      EXPECT_NE(std::string(Refusal.what())
                    .find("retains an unsupported vector instruction"),
                std::string::npos)
          << Refusal.what();
    }
  }
}

TEST(LLVMCIntrinsicSemantics, AUnitLeavesOutOnlyTheBodyItsVectorsRefuse) {
  // A body whose vector operation has no C refuses its definition, and a
  // unit that names what it leaves out keeps the others, which call it as a
  // declaration. It refused the whole unit: one runtime function's AES
  // rounds cost each amd64 Go program all its C.
  const char *IR = R"ir(
declare <16 x i8> @llvm.aarch64.crypto.aese(<16 x i8>, <16 x i8>)
define i64 @before_rounds(i64 %x) {
  %r = add i64 %x, 1
  ret i64 %r
}
define <16 x i8> @foreign(<16 x i8> %data, <16 x i8> %key) {
  %r = call <16 x i8> @llvm.aarch64.crypto.aese(<16 x i8> %data, <16 x i8> %key)
  ret <16 x i8> %r
}
define <16 x i8> @calls_foreign(<16 x i8> %data) {
  %r = call <16 x i8> @foreign(<16 x i8> %data, <16 x i8> %data)
  ret <16 x i8> %r
}
)ir";
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  const std::string Text = emitUnit(IR, Arch::X64, "x86_64-linux-gnu", Refused);
  ASSERT_EQ(Refused.size(), 1u) << Text;
  EXPECT_EQ(Refused.front().Name, "foreign");
  EXPECT_NE(Refused.front().Reason.find(
                "retains an unsupported vector instruction in foreign"),
            std::string::npos)
      << Refused.front().Reason;
  const auto Defines = [&](llvm::StringRef Name) {
    llvm::SmallVector<llvm::StringRef> Lines;
    llvm::StringRef(Text).split(Lines, '\n');
    return llvm::any_of(Lines, [&](llvm::StringRef Line) {
      return Line.contains((" " + Name + "(").str()) && Line.ends_with(") {");
    });
  };
  EXPECT_TRUE(Defines("before_rounds")) << Text;
  EXPECT_TRUE(Defines("calls_foreign")) << Text;
  EXPECT_FALSE(Defines("foreign")) << Text;
}

TEST(LLVMCIntrinsicSemantics, HalfPrecisionConversionsKeepEveryFractionBit) {
  // A half converts to float exactly, so a saturating conversion of one is
  // the float's. The fixed-point conversions take up to 64 fraction bits,
  // more than arm_fp16.h's intrinsics do, and print as the instruction.
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  const std::string Text =
      emitUnit(R"ir(
declare i32 @llvm.fptosi.sat.i32.f16(half)
declare i64 @llvm.fptoui.sat.i64.f16(half)
declare half @llvm.aarch64.scvtf.fixed.i64(i64, i32)
declare half @llvm.aarch64.ucvtf.fixed.i32(i32, i32)
declare i32 @llvm.aarch64.fcvtzs.fixed.i32(half, i32)
declare i64 @llvm.aarch64.fcvtzu.fixed.i64(half, i32)
declare half @llvm.aarch64.neon.fmulx.f16(half, half)
declare float @llvm.aarch64.neon.frecpx.f32(float)
declare float @llvm.aarch64.sisd.fcvtxn(double)
define i32 @saturated(half %h) {
  %r = call i32 @llvm.fptosi.sat.i32.f16(half %h)
  ret i32 %r
}
define i64 @saturated_unsigned(half %h) {
  %r = call i64 @llvm.fptoui.sat.i64.f16(half %h)
  ret i64 %r
}
define half @from_fixed(i64 %x, i32 %y) {
  %a = call half @llvm.aarch64.scvtf.fixed.i64(i64 %x, i32 64)
  %b = call half @llvm.aarch64.ucvtf.fixed.i32(i32 %y, i32 16)
  %m = call half @llvm.aarch64.neon.fmulx.f16(half %a, half %b)
  ret half %m
}
define i64 @to_fixed(half %h) {
  %a = call i32 @llvm.aarch64.fcvtzs.fixed.i32(half %h, i32 16)
  %b = call i64 @llvm.aarch64.fcvtzu.fixed.i64(half %h, i32 40)
  %w = zext i32 %a to i64
  %r = add i64 %w, %b
  ret i64 %r
}
define float @scalar_forms(float %f, double %d) {
  %x = call float @llvm.aarch64.neon.frecpx.f32(float %f)
  %n = call float @llvm.aarch64.sisd.fcvtxn(double %d)
  %r = fadd float %x, %n
  ret float %r
}
)ir",
               Arch::AArch64, "aarch64-linux-gnu", Refused, true);
  EXPECT_TRUE(Refused.empty()) << Refused.front().Reason;
  for (const char *Spelling :
       {"neverd_llvm_fptosi_sat_i32_f16(", "neverd_llvm_fptoui_sat_i64_f16(",
        "scvtf %h0, %x1, #64", "ucvtf %h0, %w1, #16", "fcvtzs %w0, %h1, #16",
        "fcvtzu %x0, %h1, #40", "vmulxh_f16(", "vrecpxs_f32(",
        "vcvtxd_f32_f64("})
    EXPECT_NE(Text.find(Spelling), std::string::npos) << Spelling << "\n"
                                                      << Text;
  const auto Compiler = llvm::sys::findProgramByName("clang");
  const std::vector<llvm::StringRef> Build = {"-target", "aarch64-linux-gnu",
                                              "-march=armv8.2-a+fp16"};
  std::string Diagnostics;
  if (Compiler &&
      buildsObject(*Compiler, Build, "#include <arm_fp16.h>\n", Diagnostics))
    EXPECT_TRUE(buildsObject(*Compiler, Build, Text, Diagnostics))
        << Diagnostics << "\n"
        << Text;
  // The instruction takes 1 to the integer's width of fraction bits.
  for (const char *Count : {"0", "33"}) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    const std::string IR =
        std::string("declare i32 @llvm.aarch64.fcvtzs.fixed.i32(half, i32)\n"
                    "define i32 @out_of_range(half %h) {\n"
                    "  %r = call i32 @llvm.aarch64.fcvtzs.fixed.i32(half %h, "
                    "i32 ") +
        Count + ")\n  ret i32 %r\n}\n";
    std::vector<CEmitterOptions::RefusedDefinition> Left;
    const std::string Out =
        emitUnit(IR.c_str(), Arch::AArch64, "aarch64-linux-gnu", Left);
    ASSERT_EQ(Left.size(), 1u) << Out;
    EXPECT_EQ(Left.front().Reason,
              "unsupported AArch64 half-precision fixed-point conversion");
  }
}

} // namespace
