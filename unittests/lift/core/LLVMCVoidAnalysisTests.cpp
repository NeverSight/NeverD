//===- LLVMCVoidAnalysisTests.cpp - LLVM C return inference tests -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/pass/LLVMC/LLVMCPasses.h"
#include "neverd/backend/llvm/WindowsEHMetadata.h"
#include "neverd/backend/llvm/X86/LLVMX86FPStateAsm.h"
#include "neverd/ir/intrinsics/AArch64/AArch64AddressMemory.h"
#include "neverd/ir/intrinsics/AArch64/AArch64LinuxAlternative.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsAArch64.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SourceMgr.h"

#include <iterator>
#include <stdexcept>

namespace {

void compileAndRun(const std::string &Source,
                   llvm::ArrayRef<llvm::StringRef> TargetFlags = {}) {
#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  auto Program = llvm::sys::findProgramByName("clang");
  ASSERT_TRUE(bool(Program)) << "clang is required for emitted C execution";
  const std::string Compiler = *Program;
#endif
  llvm::SmallString<128> SourcePath, BinaryPath, ErrorPath;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-freeze", "c",
                                                  SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-freeze", "exe",
                                                  BinaryPath));
  llvm::FileRemover RemoveBinary(BinaryPath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-llvmc-freeze", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(SourcePath, EC);
    ASSERT_FALSE(EC);
    OS << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  llvm::SmallVector<llvm::StringRef, 12> Arguments{Compiler,
                                                   "-std=c11",
                                                   "-O2",
                                                   "-Werror=uninitialized",
                                                   "-Werror=return-type",
                                                   SourcePath,
                                                   "-o",
                                                   BinaryPath};
  Arguments.append(TargetFlags.begin(), TargetFlags.end());
  std::string Error;
  int Result = llvm::sys::ExecuteAndWait(Compiler, Arguments, std::nullopt,
                                         Redirects, 30, 0, &Error);
  auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
  ASSERT_EQ(Result, 0) << Error << (Errors ? (*Errors)->getBuffer().str() : "")
                       << '\n'
                       << Source;
  Result = llvm::sys::ExecuteAndWait(BinaryPath, {BinaryPath}, std::nullopt,
                                     Redirects, 30, 0, &Error);
  ASSERT_EQ(Result, 0) << Error << '\n' << Source;
}

llvm::CallInst *emitReturnAddress(llvm::IRBuilder<> &Builder,
                                  bool IsSemanticProducer) {
  llvm::LLVMContext &Context = Builder.getContext();
  auto *PtrTy = llvm::PointerType::getUnqual(Context);
  llvm::CallInst *Call = Builder.CreateIntrinsic(
      llvm::Intrinsic::returnaddress, {PtrTy},
      {llvm::ConstantInt::get(llvm::Type::getInt32Ty(Context), 0)});
  if (IsSemanticProducer)
    neverd::llvm_value_provenance::markSemanticProducer(*Call);
  return Call;
}

llvm::Function *defineReturnedProducer(llvm::Module &Module) {
  llvm::LLVMContext &Context = Module.getContext();
  auto *I32Ty = llvm::Type::getInt32Ty(Context);
  auto *Type = llvm::FunctionType::get(I32Ty, false);
  llvm::Function *Function = llvm::Function::Create(
      Type, llvm::GlobalValue::ExternalLinkage, "returned_producer", Module);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  llvm::Value *Address =
      Builder.CreatePtrToInt(emitReturnAddress(Builder, true), I32Ty);
  Builder.CreateRet(Address);
  return Function;
}

llvm::Function *defineDiscardedProducer(llvm::Module &Module) {
  llvm::LLVMContext &Context = Module.getContext();
  auto *I32Ty = llvm::Type::getInt32Ty(Context);
  auto *Type = llvm::FunctionType::get(I32Ty, false);
  llvm::Function *Function = llvm::Function::Create(
      Type, llvm::GlobalValue::ExternalLinkage, "discarded_producer", Module);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  emitReturnAddress(Builder, true);
  Builder.CreateRet(llvm::ConstantInt::get(I32Ty, 0));
  return Function;
}

llvm::Function *defineUnmarkedCallResidual(llvm::Module &Module) {
  llvm::LLVMContext &Context = Module.getContext();
  auto *I32Ty = llvm::Type::getInt32Ty(Context);
  auto *Type = llvm::FunctionType::get(I32Ty, false);
  llvm::Function *Function =
      llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                             "unmarked_call_residual", Module);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto Callee = Module.getOrInsertFunction("ordinary_call", Type);
  Builder.CreateRet(Builder.CreateCall(Callee));
  return Function;
}

TEST(LLVMCVoidAnalysis, ReturnsNoValueOnlyWhereMedIRSettledIt) {
  // The IR folds the undefined register a function hands back to the same
  // constant as a deliberate zero, so whether a function returns a value is
  // settled on MedIR (settleReturnContracts) and read from its mark: a
  // returned call result or zero is a value unless the function is marked.
  llvm::LLVMContext Context;
  llvm::Module Module("value-producer-void-analysis", Context);
  llvm::Function *Returned = defineReturnedProducer(Module);
  llvm::Function *Discarded = defineDiscardedProducer(Module);
  llvm::Function *Unmarked = defineUnmarkedCallResidual(Module);
  neverd::LLVMCAnalysisState State;

  EXPECT_FALSE(neverd::analyzeVoidReturn(State, *Returned));
  EXPECT_FALSE(neverd::analyzeVoidReturn(State, *Discarded));
  EXPECT_FALSE(neverd::analyzeVoidReturn(State, *Unmarked));
  neverd::llvm_value_provenance::markReturnsNoValue(*Discarded);
  EXPECT_TRUE(neverd::analyzeVoidReturn(State, *Discarded));
}

TEST(LLVMCVoidAnalysis, ForwardedCallSurvivesAVoidReturn) {
  // The only IR user of the first call is a store that is folded into
  // the argument of consume. Its value must still be captured once.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare i64 @capture()
declare void @intervening()
declare void @consume(i64)
define i64 @forward() {
entry:
  %frame = alloca [16 x i8], align 8
  %saved = call i64 @capture()
  store i64 %saved, ptr %frame
  call void @intervening()
  %reload = load i64, ptr %frame
  call void @consume(i64 %reload)
  ret i64 %reload
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  auto &F = *Module->getFunction("forward");
  neverd::llvm_value_provenance::markReturnsNoValue(F);
  neverd::LLVMCAnalysisState State;
  neverd::analyzeStoreForwarding(State, F);
  const auto *Saved =
      llvm::cast<llvm::CallInst>(&*std::next(F.front().begin()));
  ASSERT_EQ(State.ForwardedLoads.size(), 1u);
  ASSERT_EQ(State.ForwardedLoads.begin()->second, Saved);
  EXPECT_TRUE(neverd::isCallResultLive(State, Saved));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source + R"(
static int stage;
static uint64_t observed;
uint64_t capture(void) { ++stage; return 0xabcdef0198765432ULL; }
void intervening(void) { stage *= 2; }
void consume(uint64_t value) { observed = value; }
int main(void) {
  forward();
  return stage != 2 || observed != 0xabcdef0198765432ULL;
}
)",
                  {Level});
}

TEST(LLVMCVoidAnalysis, PreservedSignaturesKeepNoValueContractsAndEffects) {
  for (bool PreserveTypes : {false, true}) {
    SCOPED_TRACE(PreserveTypes);
    llvm::LLVMContext Context;
    llvm::Module Module("unused-return-carrier", Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Pointer = llvm::PointerType::getUnqual(Context);
    auto *Type = llvm::FunctionType::get(I64, {Pointer}, false);
    auto Effect = Module.getOrInsertFunction("produce_effect", Type);
    auto *Function = llvm::Function::Create(
        Type, llvm::GlobalValue::ExternalLinkage, "no_value", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Call = Builder.CreateCall(Effect, {Function->getArg(0)});
    auto *Unknown = neverd::llvm_source_unknown::create(Builder, I64);
    Builder.CreateRet(Builder.CreateAdd(Call, Unknown));
    neverd::llvm_value_provenance::markReturnsNoValue(*Function);

    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = PreserveTypes;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    EXPECT_EQ(Source.find("unknown machine state"), std::string::npos)
        << Source;
    EXPECT_NE(
        Source.find(PreserveTypes ? "uint64_t no_value(" : "void no_value("),
        std::string::npos)
        << Source;
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Source + R"(
uint64_t produce_effect(void *address) {
  uint64_t *count = (uint64_t *)address;
  return ++*count;
}
int main(void) {
  uint64_t count = 0;
  no_value(&count);
  no_value(&count);
  return count != 2;
}
)",
                    {Level});

    // Removing the settled contract makes the same return an observation.
    // A preserved signature must not turn arbitrary unknown values into zero.
    Function->setMetadata(
        neverd::llvm_value_provenance::ReturnsNoValueAttachment, nullptr);
    std::string Demanded;
    llvm::raw_string_ostream DemandedOut(Demanded);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, DemandedOut, Options));
    EXPECT_NE(Demanded.find("no recovered machine state"), std::string::npos)
        << Demanded;
  }
}

TEST(LLVMCVoidAnalysis, NoValueContractsRetainMemoryEffects) {
  for (bool PreserveTypes : {false, true}) {
    SCOPED_TRACE(PreserveTypes);
    llvm::LLVMContext Context;
    llvm::Module Module("unused-return-memory-effects", Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Pointer = llvm::PointerType::getUnqual(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(I64, {Pointer}, false),
        llvm::GlobalValue::ExternalLinkage, "update", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Read = Builder.CreateLoad(I64, Function->getArg(0));
    Read->setVolatile(true);
    auto *Update =
        Builder.CreateAtomicRMW(llvm::AtomicRMWInst::Add, Function->getArg(0),
                                llvm::ConstantInt::get(I64, 1), llvm::Align(8),
                                llvm::AtomicOrdering::SequentiallyConsistent);
    Builder.CreateRet(Builder.CreateAdd(Read, Update));
    neverd::llvm_value_provenance::markReturnsNoValue(*Function);
    neverd::LLVMCAnalysisState State;
    neverd::analyzeVoidDeadChain(State, *Function);
    EXPECT_FALSE(State.DeadFrameStores.count(Read));
    EXPECT_FALSE(State.DeadFrameStores.count(Update));

    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = PreserveTypes;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    EXPECT_NE(Source.find("volatile"), std::string::npos) << Source;
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Source + R"(
int main(void) {
  uint64_t count = 17;
  update(&count);
  update(&count);
  return count != 19;
}
)",
                    {Level});
  }
}

TEST(LLVMCVoidAnalysis, FreezeMaterializesOneDefinedChoiceForEveryUseCount) {
  llvm::LLVMContext Context;
  llvm::Module Module("freeze-values", Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Type = llvm::FunctionType::get(I64, {I64, Pointer}, false);
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    const char *Names[] = {"freeze_single", "freeze_multiple", "freeze_undef",
                           "freeze_poison"};
    auto *Function = llvm::Function::Create(
        Type, llvm::GlobalValue::ExternalLinkage, Names[Variant], Module);
    Function->getArg(0)->addAttr(llvm::Attribute::NoUndef);
    Function->getArg(1)->addAttr(llvm::Attribute::NoUndef);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    llvm::Value *Input = Function->getArg(0);
    if (Variant == 2)
      Input = llvm::UndefValue::get(I64);
    if (Variant == 3)
      Input = llvm::PoisonValue::get(I64);
    auto *Frozen = Builder.CreateFreeze(Input, "chosen");
    if (Variant != 0)
      Builder.CreateStore(Frozen, Function->getArg(1));
    Builder.CreateRet(Frozen);
  }
  neverd::CEmitterOptions Options;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
  EXPECT_EQ(Source.find("unhandled:"), std::string::npos) << Source;
  EXPECT_NE(Source.find("chosen0 = arg0;"), std::string::npos) << Source;
  EXPECT_NE(Source.find("chosen0 = 0;"), std::string::npos) << Source;
  compileAndRun(Source + R"(
int main(void) {
  uint64_t stored = UINT64_C(17);
  uint64_t value = UINT64_C(0xfedcba9876543210);
  if (freeze_single(value, &stored) != value || stored != 17) return 1;
  if (freeze_multiple(value, &stored) != value || stored != value) return 2;
  stored = 17;
  if (freeze_undef(value, &stored) != 0 || stored != 0) return 3;
  stored = 17;
  if (freeze_poison(value, &stored) != 0 || stored != 0) return 4;
  return 0;
}
)");
}

TEST(LLVMCVoidAnalysis, ImmediateShiftCountsDoNotNeedWideModuloExpressions) {
  llvm::LLVMContext Context;
  llvm::Module Module("wide-shifts", Context);
  auto *Wide = llvm::Type::getInt128Ty(Context);
  auto *Type = llvm::FunctionType::get(Wide, {Wide}, false);
  auto Shift = [&](const char *Name, llvm::Instruction::BinaryOps Op,
                   unsigned Count) {
    auto *F = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                     Name, Module);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", F));
    B.CreateRet(B.CreateBinOp(Op, F->getArg(0), B.getIntN(128, Count)));
  };
  Shift("upper_word", llvm::Instruction::LShr, 96);
  Shift("top_bit", llvm::Instruction::Shl, 127);
  Shift("copy_sign", llvm::Instruction::AShr, 127);

  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  EXPECT_EQ(Source.find("% 128"), std::string::npos) << Source;
  EXPECT_NE(Source.find(" >> 96"), std::string::npos) << Source;
  EXPECT_NE(Source.find(" << 127"), std::string::npos) << Source;
  Source += R"(
int main(void) {
    __uint128_t high = (__uint128_t)0xa1728394u << 96;
    if (upper_word(high | 7) != 0xa1728394u ||
        top_bit(3) != ((__uint128_t)1 << 127) ||
        copy_sign(high) != ~(__uint128_t)0 || copy_sign(7) != 0)
        return 1;
    return 0;
}
)";
  compileAndRun(Source, {"-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeOfEveryShiftCountHasAStableDefinedProjection) {
  for (bool SingleUse : {false, true}) {
    for (unsigned Opcode : {llvm::Instruction::Shl, llvm::Instruction::LShr,
                            llvm::Instruction::AShr}) {
      llvm::LLVMContext Context;
      llvm::Module Module("shift-freeze", Context);
      auto *I64 = llvm::Type::getInt64Ty(Context);
      auto *Type = llvm::FunctionType::get(I64, {I64, I64}, false);
      auto *Function = llvm::Function::Create(
          Type, llvm::GlobalValue::ExternalLinkage, "frozen_shift", Module);
      llvm::IRBuilder<> Builder(
          llvm::BasicBlock::Create(Context, "entry", Function));
      auto *Shift =
          Builder.CreateBinOp(static_cast<llvm::Instruction::BinaryOps>(Opcode),
                              Function->getArg(0), Function->getArg(1));
      auto *Frozen = Builder.CreateFreeze(Shift);
      Builder.CreateRet(SingleUse ? Frozen : Builder.CreateAdd(Frozen, Frozen));
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
      Source += R"(
int main(void) {
  for (unsigned i = 0; i != 256; ++i) {
    uint64_t value = UINT64_C(0xe5ac367812346789) * (i + 1);
    uint64_t expected = )";
      Source += Opcode == llvm::Instruction::AShr
                    ? "(uint64_t)((int64_t)value >> (i % 64));\n"
                : Opcode == llvm::Instruction::LShr ? "value >> (i % 64);\n"
                                                    : "value << (i % 64);\n";
      if (!SingleUse)
        Source += "expected += expected;\n";
      Source +=
          "if (frozen_shift(value, i) != expected) return 1;\n} return 0; }\n";
      for (const char *Level : {"-O0", "-O2"})
        compileAndRun(Source,
                      {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfLoadedDigitRecurrenceHasTotalBitvectorC) {
  llvm::LLVMContext Context;
  llvm::Module Module("freeze-digit-loop", Context);
  Module.setDataLayout("e-p:64:64");
  auto *I8 = llvm::Type::getInt8Ty(Context);
  auto *I32 = llvm::Type::getInt32Ty(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(I32, {Pointer, I64}, false),
      llvm::GlobalValue::ExternalLinkage, "digits", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
  auto *Loop = llvm::BasicBlock::Create(Context, "loop", Function);
  auto *Exit = llvm::BasicBlock::Create(Context, "exit", Function);
  llvm::IRBuilder<> Builder(Entry);
  Builder.CreateBr(Loop);
  Builder.SetInsertPoint(Loop);
  auto *Index = Builder.CreatePHI(I64, 2);
  auto *Accumulator = Builder.CreatePHI(I32, 2);
  Index->addIncoming(Builder.getInt64(0), Entry);
  Accumulator->addIncoming(Builder.getInt32(0), Entry);
  auto *Digit = Builder.CreateZExt(
      Builder.CreateLoad(I8, Builder.CreateGEP(I8, Function->getArg(0), Index)),
      I64);
  auto *Product = Builder.CreateShl(
      Builder.CreateZExt(Builder.CreateMul(Accumulator, Builder.getInt32(5)),
                         I64),
      Builder.getInt64(1), "scaled", true, true);
  auto *Sum = Builder.CreateAdd(Digit, Product, "sum", true, true);
  auto *Next = Builder.CreateSub(
      Builder.CreateTrunc(Builder.CreateFreeze(Sum, "chosen"), I32),
      Builder.getInt32(48));
  auto *NextIndex = Builder.CreateAdd(Index, Builder.getInt64(1));
  Index->addIncoming(NextIndex, Loop);
  Accumulator->addIncoming(Next, Loop);
  Builder.CreateCondBr(Builder.CreateICmpULT(NextIndex, Function->getArg(1)),
                       Loop, Exit);
  Builder.SetInsertPoint(Exit);
  Builder.CreateRet(Next);
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  compileAndRun(Source + R"(
int main(void) {
  const unsigned char text[] = "429496729612345678901234567890123456789";
  uint32_t expected = 0;
  for (uint64_t n = 1; n < sizeof(text); ++n) {
    expected = expected * UINT32_C(10) + (uint32_t)(text[n - 1] - '0');
    if (digits((void *)text, n) != expected) return 1;
  }
  return 0;
}
)");
}

TEST(LLVMCVoidAnalysis, FreezeOfMinMaxRetainsLoadedValuesAndPoisonGuard) {
  for (bool PoisonOperand : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-minmax", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> Builder(Context);
    auto *I32 = Builder.getInt32Ty();
    auto *Pointer = Builder.getPtrTy();
    const llvm::Intrinsic::ID Kinds[] = {
        llvm::Intrinsic::umin, llvm::Intrinsic::umax, llvm::Intrinsic::smin,
        llvm::Intrinsic::smax};
    for (unsigned Kind = 0; Kind != 4; ++Kind) {
      auto *Function = llvm::Function::Create(
          llvm::FunctionType::get(I32, {Pointer, I32, I32}, false),
          llvm::GlobalValue::ExternalLinkage,
          "frozen_minmax_" + std::to_string(Kind), Module);
      Builder.SetInsertPoint(
          llvm::BasicBlock::Create(Context, "entry", Function));
      llvm::Value *Value = Builder.CreateLoad(I32, Function->getArg(0));
      // A dividend that may be poison over a divisor that may be -1: C's
      // quotient can overflow where LLVM's is only poison.
      if (PoisonOperand)
        Value = Builder.CreateSDiv(Builder.CreateAdd(Value, Builder.getInt32(1),
                                                     "dividend", false, true),
                                   Function->getArg(2));
      auto *Reduced = Builder.CreateBinaryIntrinsic(Kinds[Kind], Value,
                                                    Function->getArg(1));
      auto *Chosen = Builder.CreateFreeze(Reduced, "chosen");
      Builder.CreateStore(Chosen, Function->getArg(0));
      Builder.CreateRet(Chosen);
    }
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (PoisonOperand) {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                   std::runtime_error);
      continue;
    }
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
    Source += R"(
int main(void) {
  for (unsigned i = 0; i != 512; ++i) {
    uint32_t a = i * UINT32_C(0x91e10da5);
    uint32_t b = (i + 17) * UINT32_C(0x9e3779b9);
    uint32_t cell = a, expected = a < b ? a : b;
    if (frozen_minmax_0(&cell, b, 0) != expected || cell != expected) return 1;
    cell = a; expected = a > b ? a : b;
    if (frozen_minmax_1(&cell, b, 0) != expected || cell != expected) return 2;
    cell = a; expected = (int32_t)a < (int32_t)b ? a : b;
    if (frozen_minmax_2(&cell, b, 0) != expected || cell != expected) return 3;
    cell = a; expected = (int32_t)a > (int32_t)b ? a : b;
    if (frozen_minmax_3(&cell, b, 0) != expected || cell != expected) return 4;
  }
  return 0;
}
)";
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Source,
                    {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfIntegerCallAndLoadKeepsOneReturnedValue) {
  llvm::LLVMContext Context;
  llvm::Module Module("freeze-call-join", Context);
  Module.setDataLayout("e-p:64:64");
  auto *I32 = llvm::Type::getInt32Ty(Context);
  auto *I64 = llvm::Type::getInt64Ty(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Function = llvm::Function::Create(
      llvm::FunctionType::get(I32, {I64, Pointer, I32}, false),
      llvm::GlobalValue::ExternalLinkage, "call_or_load", Module);
  auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
  auto *Native = llvm::BasicBlock::Create(Context, "native", Function);
  auto *Memory = llvm::BasicBlock::Create(Context, "memory", Function);
  auto *Join = llvm::BasicBlock::Create(Context, "join", Function);
  llvm::IRBuilder<> Builder(Entry);
  Builder.CreateCondBr(
      Builder.CreateICmpNE(Function->getArg(2), Builder.getInt32(0)), Native,
      Memory);
  Builder.SetInsertPoint(Native);
  auto Callee = Module.getOrInsertFunction(
      "integer_service", llvm::FunctionType::get(I32, {I64}, false));
  auto *Returned = Builder.CreateCall(Callee, {Function->getArg(0)});
  Builder.CreateBr(Join);
  Builder.SetInsertPoint(Memory);
  auto *Loaded = Builder.CreateLoad(I32, Function->getArg(1));
  Builder.CreateBr(Join);
  Builder.SetInsertPoint(Join);
  auto *Merged = Builder.CreatePHI(I32, 2);
  Merged->addIncoming(Returned, Native);
  Merged->addIncoming(Loaded, Memory);
  auto *Chosen = Builder.CreateFreeze(Merged, "chosen");
  Builder.CreateStore(Chosen, Function->getArg(1));
  Builder.CreateRet(Builder.CreateXor(Chosen, Builder.getInt32(0x9713)));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
static unsigned service_calls;
uint32_t integer_service(uint64_t value) {
  ++service_calls;return (uint32_t)(value ^ (value >> 37));
}
int main(void) {
  for (unsigned use = 0; use != 2; ++use)
    for (uint64_t i = 0; i != 512; ++i) {
      uint64_t input = UINT64_C(0xf72385317ac45281) * (i + 1);
      uint32_t cell = (uint32_t)i * UINT32_C(0x953170e9);
      uint32_t expected = use ? (uint32_t)(input ^ (input >> 37)) : cell;
      service_calls = 0;
      if (call_or_load(input, &cell, use) != (expected ^ 0x9713) ||
          cell != expected || service_calls != use) return 1;
    }
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeKeepsCapturedMemoryAndBoundedShiftValues) {
  llvm::LLVMContext Context;
  llvm::Module Module("freeze-captured-values", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  for (unsigned Variant = 0; Variant != 5; ++Variant) {
    const unsigned Bits = Variant == 1 ? 128 : 64;
    auto *Integer = B.getIntNTy(Bits);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(Integer, {B.getPtrTy(), B.getInt64Ty()}, false),
        llvm::GlobalValue::ExternalLinkage,
        "frozen_capture_" + std::to_string(Variant), Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Load = B.CreateLoad(Integer, F->getArg(0));
    Load->setAlignment(llvm::Align(Bits / 8));
    if (Variant <= 1)
      Load->setVolatile(true);
    if (Variant == 2)
      Load->setAtomic(llvm::AtomicOrdering::SequentiallyConsistent);
    llvm::Value *Value = Load;
    if (Variant == 3) {
      Value = B.CreateShl(Value, B.CreateAnd(F->getArg(1), B.getInt64(63)));
    } else if (Variant == 4) {
      auto *Local = B.CreateAlloca(B.getInt64Ty());
      B.CreateStore(Value, Local);
      auto Service = Module.getOrInsertFunction(
          "pointer_service",
          llvm::FunctionType::get(Integer, {B.getPtrTy()}, false));
      Value = B.CreateCall(Service, {Local});
    }
    auto *Frozen = B.CreateFreeze(Value);
    B.CreateStore(Frozen, F->getArg(0));
    B.CreateRet(Frozen);
  }
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
static unsigned calls;
uint64_t pointer_service(void *pointer) {
  ++calls;
  return *(uint64_t *)pointer ^ UINT64_C(0x91e10da5971317ab);
}
int main(void) {
  for (unsigned i = 0; i != 256; ++i) {
    _Alignas(16) uint64_t value = UINT64_C(0xfedcba9876543210) * (i + 1);
    uint64_t cell = value;
    if (frozen_capture_0(&cell, i) != value || cell != value) return 1;
    _Alignas(16) unsigned __int128 wide =
        ((unsigned __int128)value << 64) | ~value;
    unsigned __int128 copy = wide;
    if (frozen_capture_1(&copy, i) != wide || copy != wide) return 2;
    if (frozen_capture_2(&cell, i) != value || cell != value) return 3;
    const uint64_t shifted = value << (i & 63);
    if (frozen_capture_3(&cell, i) != shifted || cell != shifted) return 4;
    calls = 0;
    const uint64_t expected = shifted ^ UINT64_C(0x91e10da5971317ab);
    if (frozen_capture_4(&cell, i) != expected || cell != expected || calls != 1)
      return 5;
  }
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeAfterBoundedFloatingPointAndSaturation) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare double @llvm.experimental.constrained.sitofp.f64.i32(i32, metadata, metadata)
declare i64 @llvm.fptosi.sat.i64.f64(double)
declare i32 @llvm.fptoui.sat.i32.f32(float)
define i64 @scaled_signed(ptr %p, i64 %factor) {
  %i = load volatile i32, ptr %p, align 4
  %x = call double @llvm.experimental.constrained.sitofp.f64.i32(i32 %i, metadata !"round.dynamic", metadata !"fpexcept.strict")
  %scaled = fmul nnan double %x, 8589934592.0
  %offset = fadd double %scaled, 1.25
  %high = fcmp uge double %offset, 0x43E0000000000000
  %sat = call i64 @llvm.fptosi.sat.i64.f64(double %offset)
  %value = select i1 %high, i64 -9223372036854775808, i64 %sat
  %product = mul i64 %value, %factor
  %stable = freeze i64 %product
  ret i64 %stable
}
define i32 @scaled_unsigned(ptr %p) {
  %i = load volatile i64, ptr %p, align 8
  %x = uitofp i64 %i to float
  %offset = fsub float %x, 2.0
  %sat = call i32 @llvm.fptoui.sat.i32.f32(float %offset)
  %stable = freeze i32 %sat
  ret i32 %stable
}
define i64 @saturated_ratio(double %x, double %y) {
  %ratio = fdiv double %x, %y
  %sat = call i64 @llvm.fptosi.sat.i64.f64(double %ratio)
  %stable = freeze i64 %sat
  ret i64 %stable
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  Source += R"(
int main(void) {
  int32_t a[] = {INT32_MIN, -1073741824, -3, 0, 9, 1073741824, INT32_MAX};
  for (unsigned i = 0; i < sizeof(a) / sizeof(*a); ++i) {
    double x = (double)a[i] * 0x1p33 + 1.25;
    uint64_t expected = x >= 0x1p63 || x <= -0x1p63
                            ? (UINT64_C(1) << 63) : (uint64_t)(int64_t)x;
    if (scaled_signed(&a[i], 7) != expected * 7) return 1;
  }
  uint64_t b[] = {0, 1, 3, 9, UINT32_MAX, UINT64_MAX};
  for (unsigned i = 0; i < sizeof(b) / sizeof(*b); ++i) {
    float x = (float)b[i] - 2.0f;
    uint32_t expected = x <= 0 ? 0 : x >= 0x1p32f ? UINT32_MAX : (uint32_t)x;
    if (scaled_unsigned(&b[i]) != expected) return 2;
  }
  if (saturated_ratio(1.0, 0.0) != INT64_MAX ||
      saturated_ratio(-1.0, 0.0) != (UINT64_C(1) << 63) ||
      saturated_ratio(0.0, 0.0) != 0) return 3;
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeRejectsUnprovedInputsToSaturation) {
  // A saturating outer conversion cannot fix an earlier unchecked cast.
  for (const char *Expression :
       {"%arg = sitofp i64 poison to double",
        "%arg = uitofp i64 undef to double",
        "%n = fptosi double %x to i64\n  %arg = sitofp i64 %n to double",
        "%n = fptoui double %x to i64\n  %arg = uitofp i64 %n to double"}) {
    SCOPED_TRACE(Expression);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Error;
    auto Module = llvm::parseAssemblyString(std::string(R"ir(
declare i64 @llvm.fptosi.sat.i64.f64(double)
define i64 @unproved_sat(ptr %p) {
  %i = load volatile i64, ptr %p, align 8
  %x = bitcast i64 %i to double
  )ir") + Expression + R"ir(
  %sat = call i64 @llvm.fptosi.sat.i64.f64(double %arg)
  %stable = freeze i64 %sat
  ret i64 %stable
}
)ir",
                                            Error, Context);
    ASSERT_TRUE(Module) << Error.getMessage().str();
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(*Module, Out, {}),
                 std::runtime_error);
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfIntegerCallRejectsUnprovedOperands) {
  for (unsigned Case = 0; Case != 3; ++Case) {
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-call-operand", Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(I64, {I64, I64}, false),
        llvm::GlobalValue::ExternalLinkage, "unproved_call", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    // An out-of-range conversion is poison in LLVM and undefined in C.
    llvm::Value *Operand = Builder.CreateFPToUI(
        Builder.CreateBitCast(Function->getArg(0), Builder.getDoubleTy()), I64);
    if (Case == 1)
      Operand = llvm::UndefValue::get(I64);
    if (Case == 2)
      Operand = llvm::PoisonValue::get(I64);
    auto Callee = Module.getOrInsertFunction(
        "integer_service", llvm::FunctionType::get(I64, {I64}, false));
    Builder.CreateRet(
        Builder.CreateFreeze(Builder.CreateCall(Callee, {Operand})));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                 std::runtime_error);
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfModeledSupervisorCallsKeepsOneRegisterResult) {
  for (auto Architecture : {neverd::Arch::AArch64, neverd::Arch::ARM})
    for (unsigned Case = 0; Case < 4; ++Case) {
      SCOPED_TRACE(Case);
      const bool A64 = Architecture == neverd::Arch::AArch64;
      llvm::LLVMContext Context;
      llvm::Module Module("freeze-supervisor", Context);
      Module.setDataLayout(A64 ? "e-p:64:64" : "e-p:32:32");
      llvm::IRBuilder<> B(Context);
      auto *Word = B.getIntNTy(A64 ? 64 : 32);
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(Word, {Word, B.getPtrTy()}, false),
          llvm::GlobalValue::ExternalLinkage, "freeze_supervisor", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
      llvm::SmallVector<llvm::Value *, 8> Args(A64 ? 7 : 8,
                                               llvm::ConstantInt::get(Word, 0));
      Args[0] = llvm::ConstantInt::get(Word, A64 ? 64 : 4);
      Args[1] = Fn->getArg(0);
      if (Case == 2)
        Args[1] = llvm::UndefValue::get(Word);
      else if (Case == 3)
        Args[1] = llvm::PoisonValue::get(Word);
      llvm::SmallVector<llvm::Type *, 8> Types(Args.size(), Word);
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(Word, Types, false),
          Case == 1 ? "svc #0\n\tnop" : "svc #0",
          A64 ? "={x0},{x8},0,{x1},{x2},{x3},{x4},{x5},~{memory}"
              : "={r0},{r7},0,{r1},{r2},{r3},{r4},{r5},{r6},~{memory}",
          true);
      auto *Frozen = B.CreateFreeze(B.CreateCall(Asm, Args), "captured");
      B.CreateStore(Frozen, Fn->getArg(1));
      B.CreateRet(Frozen);
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      neverd::CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = neverd::BinaryFormat::ELF;
      if (Case) {
        EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, OS, Options),
                     std::runtime_error);
      } else {
        ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
        const auto Name =
            A64 ? "neverd_a64_linux_syscall(" : "neverd_arm_linux_syscall(";
        // One declaration and one invocation; the store and return reuse it.
        EXPECT_EQ(llvm::StringRef(Text).count(Name), 2u) << Text;
        EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
      }
    }
}

TEST(LLVMCVoidAnalysis, APerCPUAlternativeCapturesExactlyOneRegister) {
  enum Case { Direct, NoEffect, WrongWidth, Callback, Variable, ExtraInput };
  for (Case K :
       {Direct, NoEffect, WrongWidth, Callback, Variable, ExtraInput}) {
    SCOPED_TRACE(K);
    llvm::LLVMContext Context;
    llvm::Module Module("percpu", Context);
    llvm::IRBuilder<> B(Context);
    auto *Ty = K == WrongWidth ? B.getInt32Ty() : B.getInt64Ty();
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(Ty, {B.getInt32Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "offset", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    llvm::SmallVector<llvm::Type *, 2> Inputs{B.getInt32Ty()};
    llvm::SmallVector<llvm::Value *, 2> Args{
        B.getInt32(K == Callback ? 0x8001 : 37)};
    if (K == Variable)
      Args[0] = Fn->getArg(0);
    if (K == ExtraInput) {
      Inputs.push_back(B.getInt32Ty());
      Args.push_back(B.getInt32(37));
    }
    auto *Asm = llvm::InlineAsm::get(llvm::FunctionType::get(Ty, Inputs, false),
                                     neverd::aarch64LinuxPerCPULLVMAsm(),
                                     neverd::AArch64LinuxPerCPUConstraints,
                                     K != NoEffect);
    B.CreateRet(B.CreateFreeze(B.CreateCall(Asm, Args), "snapshot"));
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::AArch64;
    Options.Format = neverd::BinaryFormat::ELF;
    if (K != Direct) {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, OS, Options),
                   std::invalid_argument);
      continue;
    }
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
    EXPECT_EQ(llvm::StringRef(Text).count("661: mrs %x0, tpidr_el1"), 1u)
        << Text;
    EXPECT_EQ(llvm::StringRef(Text).count("663: mrs %x0, tpidr_el2"), 1u)
        << Text;
    EXPECT_EQ(llvm::StringRef(Text).count(".altinstructions"), 1u) << Text;
    EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfLinuxAlternativeLoadCapturesOneRead) {
  // Loop rotation can freeze the load itself, or a comparison of it.
  // Neither form may duplicate the access or erase the patch record.
  enum Kind { Direct, Compared, UndefAddress, WrongWidth, Callback, NoEffect };
  for (const auto &Form : neverd::aarch64LinuxLoadForms())
    for (auto K :
         {Direct, Compared, UndefAddress, WrongWidth, Callback, NoEffect}) {
      SCOPED_TRACE(Form.LLVMAssembly);
      SCOPED_TRACE(K);
      llvm::LLVMContext Context;
      llvm::Module Module("freeze-alt-load", Context);
      llvm::IRBuilder<> B(Context);
      auto *I64 = B.getInt64Ty();
      unsigned Bits = Form.Bytes * 8;
      if (K == WrongWidth)
        Bits = Bits == 64 ? 32 : 64;
      auto *Ty = B.getIntNTy(Bits);
      auto *Fn = llvm::Function::Create(
          llvm::FunctionType::get(K == Compared ? B.getInt1Ty() : Ty, {I64},
                                  false),
          llvm::GlobalValue::ExternalLinkage, "observe", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
      auto *Asm = llvm::InlineAsm::get(
          llvm::FunctionType::get(Ty, {I64, B.getInt32Ty()}, false),
          Form.LLVMAssembly, neverd::AArch64LinuxLoadConstraints,
          K != NoEffect);
      llvm::Value *Address = Fn->getArg(0);
      if (K == UndefAddress)
        Address = llvm::UndefValue::get(I64);
      llvm::Value *Value = B.CreateCall(
          Asm, {Address, B.getInt32(K == Callback ? 0x8001 : 3)}, "read");
      if (K == Compared)
        Value = B.CreateICmpNE(Value, llvm::ConstantInt::get(Ty, 0));
      B.CreateRet(B.CreateFreeze(Value, "snapshot"));
      std::string Text;
      llvm::raw_string_ostream OS(Text);
      neverd::CEmitterOptions Options;
      Options.TheArch = neverd::Arch::AArch64;
      Options.Format = neverd::BinaryFormat::ELF;
      if (K == UndefAddress) {
        EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, OS, Options),
                     std::runtime_error);
      } else if (K == WrongWidth || K == Callback || K == NoEffect) {
        EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, OS, Options),
                     std::invalid_argument);
      } else {
        ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
        EXPECT_EQ(llvm::StringRef(Text).count("661: ld"), 1u) << Text;
        EXPECT_EQ(llvm::StringRef(Text).count("663: ld"), 1u) << Text;
        EXPECT_EQ(llvm::StringRef(Text).count(".altinstructions"), 1u) << Text;
        EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
      }
    }
}

TEST(LLVMCVoidAnalysis, FreezeOfAnAddressModeLoadKeepsTheBytesItLoaded) {
  // An AArch64 address-mode load writes its result register with the bytes
  // it loads, as a load instruction does: a test of them that freeze makes
  // stable reads them, and an undefined address still needs its own proof.
  for (unsigned Case = 0; Case < 2; ++Case) {
    SCOPED_TRACE(Case);
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-address-load", Context);
    Module.setDataLayout("e-m:e-i8:8:32-i16:16:32-i64:64-i128:128-n32:64-"
                         "S128");
    llvm::IRBuilder<> B(Context);
    auto *I64 = B.getInt64Ty();
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt1Ty(), {I64, I64}, false),
        llvm::GlobalValue::ExternalLinkage, "printable_byte", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
    auto *Asm = llvm::InlineAsm::get(
        llvm::FunctionType::get(I64, {I64, I64, B.getInt32Ty()}, false),
        neverd::kAddressLoadAsm, neverd::kAddressLoadConstraints, true);
    // ldrb w17, [x16, x15]
    llvm::Value *Base =
        Case ? static_cast<llvm::Value *>(llvm::UndefValue::get(I64))
             : Fn->getArg(0);
    auto *Loaded = B.CreateCall(
        Asm, {Base, Fn->getArg(1), B.getInt32(0x386F6A11)}, "address.load");
    auto *Byte = B.CreateAnd(B.CreateTrunc(Loaded, B.getInt32Ty()), 0xFF);
    auto *Test = B.CreateICmpUGE(B.CreateNSWAdd(Byte, B.getInt32(-32)),
                                 B.CreateNSWAdd(Byte, B.getInt32(-127)));
    B.CreateRet(B.CreateFreeze(Test, "printable"));
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::AArch64;
    Options.Format = neverd::BinaryFormat::ELF;
    if (Case) {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, OS, Options),
                   std::runtime_error);
      continue;
    }
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
    // The frozen test, under the name it takes (`printable1`).
    const size_t At = Text.find(" = ((uint32_t)((uint8_t)");
    ASSERT_NE(At, std::string::npos) << Text;
    const size_t Line = Text.rfind('\n', At) + 1;
    EXPECT_EQ(llvm::StringRef(Text).slice(Line, At).trim().rtrim("0123456789"),
              "printable")
        << Text;
    EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
  }
}

TEST(LLVMCVoidAnalysis, FreezeChecksCountedAllocationBounds) {
  for (unsigned Bits : {32u, 64u})
    for (int64_t Offset : {-1, 8, 16, 17}) {
      SCOPED_TRACE(Bits);
      SCOPED_TRACE(Offset);
      llvm::LLVMContext Context;
      llvm::Module Module("freeze-counted-allocation", Context);
      Module.setDataLayout(Bits == 64 ? "e-p:64:64" : "e-p:32:32");
      llvm::IRBuilder<> B(Context);
      auto *Word = B.getIntNTy(Bits);
      auto *Fn = llvm::Function::Create(llvm::FunctionType::get(Word, false),
                                        llvm::GlobalValue::ExternalLinkage,
                                        "allocation_distance", Module);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Fn));
      auto *Base = B.CreateAlloca(B.getInt8Ty(), B.getInt32(16));
      auto *At = B.CreateInBoundsGEP(
          B.getInt8Ty(), Base, llvm::ConstantInt::getSigned(Word, Offset));
      B.CreateRet(B.CreateSub(B.CreatePtrToInt(B.CreateFreeze(At), Word),
                              B.CreatePtrToInt(Base, Word)));
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      neverd::CEmitterOptions Options;
      Options.TheArch = Bits == 64 ? neverd::Arch::X64 : neverd::Arch::X86;
      if (Offset < 0 || Offset > 16) {
        EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, OS, Options),
                     std::runtime_error);
      } else {
        ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
        if (Bits == 64) {
          Source += "\nint main(void) { return allocation_distance() != " +
                    std::to_string(Offset) + "; }\n";
          for (const char *Level : {"-O0", "-O2"})
            compileAndRun(Source, {Level, "-fsanitize=address,undefined",
                                   "-fsanitize-trap=undefined"});
        }
      }
    }
}

TEST(LLVMCVoidAnalysis, FreezeCapturesIndirectCallsAndAtomicUpdatesOnce) {
  llvm::LLVMContext Context;
  llvm::Module Module("freeze-observable-effects", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  auto *CallType =
      llvm::FunctionType::get(B.getInt64Ty(), {B.getInt64Ty()}, false);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(
          B.getInt64Ty(), {B.getPtrTy(), B.getPtrTy(), B.getInt64Ty()}, false),
      llvm::GlobalValue::ExternalLinkage, "capture_effects", Module);
  B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
  auto *Returned =
      B.CreateFreeze(B.CreateCall(CallType, F->getArg(0), {F->getArg(2)}));
  auto *Previous = B.CreateFreeze(B.CreateAtomicRMW(
      llvm::AtomicRMWInst::Add, F->getArg(1), Returned, llvm::MaybeAlign(8),
      llvm::AtomicOrdering::SequentiallyConsistent));
  B.CreateRet(B.CreateXor(Previous, Returned));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
static unsigned called;
static uint64_t service(uint64_t value) { ++called; return value * 19 + 7; }
int main(void) {
  for (uint64_t i = 0; i != 256; ++i) {
    uint64_t cell = i * UINT64_C(0xfedcba9876543211);
    const uint64_t old = cell, value = service(i);
    called = 0;
    const uint64_t result = capture_effects((void *)service, &cell, i);
    if (called != 1 || cell != old + value || result != (old ^ value)) return 1;
  }
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FrozenCompareExchangeReusesExclusiveValueOnce) {
  for (auto ID :
       {llvm::Intrinsic::aarch64_ldxr, llvm::Intrinsic::aarch64_ldaxr})
    for (bool Undefined : {false, true}) {
      llvm::LLVMContext Context;
      llvm::Module M("exclusive-cmpxchg", Context);
      M.setDataLayout("e-p:64:64-i64:64");
      llvm::IRBuilder<> B(Context);
      auto *Ptr = B.getPtrTy();
      auto *I64 = B.getInt64Ty();
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(I64, {Ptr, Ptr}, false),
          llvm::GlobalValue::ExternalLinkage, "exchange", M);
      B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
      auto *Load = llvm::Intrinsic::getOrInsertDeclaration(&M, ID, {Ptr});
      llvm::Value *Address = F->getArg(1);
      if (Undefined)
        Address = llvm::UndefValue::get(Ptr);
      auto *Old = B.CreateCall(Load, {Address});
      Old->addParamAttr(
          0, llvm::Attribute::get(Context, llvm::Attribute::ElementType, I64));
      auto *Pair = B.CreateAtomicCmpXchg(
          F->getArg(0), B.getInt64(0), B.CreateAdd(Old, B.getInt64(1)),
          llvm::MaybeAlign(8), llvm::AtomicOrdering::Monotonic,
          llvm::AtomicOrdering::Monotonic);
      auto *Frozen = B.CreateFreeze(Pair);
      B.CreateRet(
          B.CreateAdd(B.CreateExtractValue(Frozen, 0),
                      B.CreateZExt(B.CreateExtractValue(Frozen, 1), I64)));
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      neverd::CEmitterOptions Options;
      Options.TheArch = neverd::Arch::AArch64;
      Options.Format = neverd::BinaryFormat::ELF;
      if (Undefined) {
        EXPECT_THROW(neverd::LLVMCEmitter().emit(M, Out, Options),
                     std::runtime_error);
        continue;
      }
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(M, Out, Options));
      EXPECT_EQ(
          llvm::StringRef(Source).count(ID == llvm::Intrinsic::aarch64_ldxr
                                            ? "__builtin_arm_ldrex("
                                            : "__builtin_arm_ldaex("),
          1u);
      EXPECT_EQ(llvm::StringRef(Source).count("__atomic_compare_exchange_n("),
                1u);
    }
}

TEST(LLVMCVoidAnalysis, FreezeCapturesOneCompareExchangeAndBothFields) {
  for (bool FreezePair : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module Module("frozen-cmpxchg", Context);
    Module.setDataLayout("e-p:64:64-i64:64");
    llvm::IRBuilder<> B(Context);
    auto *I64 = B.getInt64Ty();
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(I64, {B.getPtrTy(), I64, I64}, false),
        llvm::GlobalValue::ExternalLinkage, "capture_cas", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    llvm::Value *Pair = B.CreateAtomicCmpXchg(
        F->getArg(0), F->getArg(1), F->getArg(2), llvm::MaybeAlign(8),
        llvm::AtomicOrdering::AcquireRelease, llvm::AtomicOrdering::Acquire);
    if (FreezePair)
      Pair = B.CreateFreeze(Pair);
    auto *Old = B.CreateExtractValue(Pair, 0);
    auto *OK = B.CreateExtractValue(Pair, 1);
    if (!FreezePair) {
      Old = B.CreateFreeze(Old);
      OK = B.CreateFreeze(OK);
    }
    B.CreateRet(B.CreateAdd(Old, B.CreateZExt(OK, I64)));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
    EXPECT_EQ(llvm::StringRef(Source).count("__atomic_compare_exchange_n("),
              1u);
    Source += R"(
int main(void) {
  uint64_t cell = 37;
  if (capture_cas(&cell, 37, 80) != 38 || cell != 80) return 1;
  if (capture_cas(&cell, 37, 96) != 80 || cell != 80) return 2;
  return 0;
}
)";
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Source, {Level});
  }
}

TEST(LLVMCVoidAnalysis, FreezeReusesOnlyARecognizedSystemRegisterRead) {
  for (const char *Text : {"mrs $0, tcr_el1", "mrs $0, tcr_el1; nop"}) {
    llvm::LLVMContext Context;
    llvm::Module Module("frozen-system-register", Context);
    llvm::IRBuilder<> B(Context);
    auto *Type = llvm::FunctionType::get(B.getInt64Ty(), false);
    auto *F = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage,
                                     "capture_register", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Read = llvm::InlineAsm::get(Type, Text, "=r,~{memory}", true);
    B.CreateRet(B.CreateFreeze(B.CreateCall(Read)));
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::AArch64;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (llvm::StringRef(Text).contains(';')) {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, Options),
                   std::runtime_error);
    } else {
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
      EXPECT_EQ(llvm::StringRef(Source).count("__arm_rsr64(\"tcr_el1\")"), 1u);
    }
  }
}

TEST(LLVMCVoidAnalysis, FrozenOddWidthShiftsKeepAllDefinedResults) {
  llvm::LLVMContext Context;
  llvm::Module Module("frozen-odd-shifts", Context);
  Module.setDataLayout("e-p:64:64");
  llvm::IRBuilder<> B(Context);
  for (unsigned Op = 0; Op != 3; ++Op) {
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(),
                                {B.getInt64Ty(), B.getInt64Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "odd_shift_" + std::to_string(Op),
        Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Value = B.CreateTrunc(F->getArg(0), B.getIntNTy(7));
    auto *Count = B.CreateTrunc(F->getArg(1), B.getIntNTy(7));
    auto *Shifted = Op == 0   ? B.CreateShl(Value, Count)
                    : Op == 1 ? B.CreateLShr(Value, Count)
                              : B.CreateAShr(Value, Count);
    B.CreateRet(B.CreateZExt(B.CreateFreeze(Shifted), B.getInt64Ty()));
  }
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
  Source += R"(
int main(void) {
  for (unsigned x = 0; x != 128; ++x)
    for (unsigned n = 0; n != 128; ++n) {
      const unsigned shift = n % 7;
      const int signed_x = x >= 64 ? (int)x - 128 : (int)x;
      const unsigned arithmetic = (unsigned)(signed_x >> shift) & 127;
      if (odd_shift_0(x,n) != ((x << shift) & 127)) return 1;
      if (odd_shift_1(x,n) != (x >> shift)) return 2;
      if (odd_shift_2(x,n) != arithmetic) return 3;
    }
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeRejectsPossibleSignedDivisionOverflow) {
  for (bool Remainder : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-signed-division", Context);
    llvm::IRBuilder<> B(Context);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt32Ty(), {B.getInt32Ty()}, false),
        llvm::GlobalValue::ExternalLinkage, "signed_division", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    auto *Numerator = B.CreateAdd(F->getArg(0), B.getInt32(1), "", false, true);
    auto *Denominator = B.getInt32(UINT32_MAX);
    auto *Result = Remainder ? B.CreateSRem(Numerator, Denominator)
                             : B.CreateSDiv(Numerator, Denominator);
    B.CreateRet(B.CreateFreeze(Result));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                 std::runtime_error);
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfDivisionRecurrenceHasASafeConstantDenominator) {
  for (bool FreezeInputs : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-division-loop", Context);
    Module.setDataLayout("e-p:64:64");
    auto *I32 = llvm::Type::getInt32Ty(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(I32, {I32, I32}, false),
        llvm::GlobalValue::ExternalLinkage, "division_loop", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
    auto *Loop = llvm::BasicBlock::Create(Context, "loop", Function);
    auto *Exit = llvm::BasicBlock::Create(Context, "exit", Function);
    llvm::IRBuilder<> Builder(Entry);
    Builder.CreateBr(Loop);
    Builder.SetInsertPoint(Loop);
    auto *Index = Builder.CreatePHI(I32, 2);
    auto *Value = Builder.CreatePHI(I32, 2);
    Index->addIncoming(Builder.getInt32(0), Entry);
    Value->addIncoming(Function->getArg(0), Entry);
    llvm::Value *Input =
        Builder.CreateMul(Value, Builder.getInt32(3), "input", false, true);
    if (FreezeInputs)
      Input = Builder.CreateFreeze(Input);
    auto *Quotient = Builder.CreateSDiv(Input, Builder.getInt32(10));
    auto *Next = Builder.CreateAdd(Quotient, Builder.getInt32(5));
    auto *Chosen = Builder.CreateFreeze(Next);
    auto *NextIndex = Builder.CreateAdd(Index, Builder.getInt32(1));
    Index->addIncoming(NextIndex, Loop);
    Value->addIncoming(Chosen, Loop);
    Builder.CreateCondBr(Builder.CreateICmpULT(NextIndex, Function->getArg(1)),
                         Loop, Exit);
    Builder.SetInsertPoint(Exit);
    Builder.CreateRet(Chosen);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
    compileAndRun(Source + R"(
int main(void) {
  const uint32_t values[] = {0, 1, 0x80000000U, 0x7fffffffU, 0xffffffffU};
  for (unsigned i = 0; i < 5; ++i) {
    uint32_t value = values[i];
    for (unsigned n = 1; n < 20; ++n) {
      value = (uint32_t)((int32_t)(value * 3U) / 10) + 5U;
      if ((uint32_t)division_loop(values[i], n) != value) return 1;
    }
  }
  return 0;
}
)");
  }
}

TEST(LLVMCVoidAnalysis,
     FreezeThroughComparisonKeepsDefinedChoiceAndRejectsPoison) {
  for (bool MayBePoison : {false, true}) {
    SCOPED_TRACE(MayBePoison);
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-comparison", Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Type = llvm::FunctionType::get(llvm::Type::getInt1Ty(Context),
                                         {I64, I64}, false);
    auto *Function = llvm::Function::Create(
        Type, llvm::GlobalValue::ExternalLinkage, "freeze_compare", Module);
    for (auto &Argument : Function->args())
      Argument.addAttr(llvm::Attribute::NoUndef);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    llvm::Value *Input = Function->getArg(0);
    if (MayBePoison)
      Input = Builder.CreateFPToUI(
          Builder.CreateBitCast(Input, Builder.getDoubleTy()), I64);
    auto *Frozen = Builder.CreateFreeze(Input, "chosen");
    Builder.CreateRet(Builder.CreateICmpEQ(Frozen, Builder.getInt64(0)));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (MayBePoison) {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                   std::runtime_error);
    } else {
      ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
      compileAndRun(Source + R"(
int main(void) {
  if (!freeze_compare(0, 0)) return 1;
  if (freeze_compare(UINT64_C(0xfedcba9876543210), 0)) return 2;
  return 0;
}
)");
    }
  }
}

TEST(LLVMCVoidAnalysis, NoreturnContractsTerminateEveryCPath) {
  for (unsigned Contract = 0; Contract != 3; ++Contract) {
    SCOPED_TRACE(Contract);
    llvm::LLVMContext Context;
    llvm::Module Module("noreturn-source-path", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *ServiceType = llvm::FunctionType::get(B.getVoidTy(), false);
    auto *Service = llvm::Function::Create(
        ServiceType, llvm::GlobalValue::ExternalLinkage, "finish_path", Module);
    if (Contract == 0)
      Service->addFnAttr(llvm::Attribute::NoReturn);
    auto *Fn = llvm::Function::Create(
        llvm::FunctionType::get(B.getInt64Ty(), {B.getInt1Ty(), B.getPtrTy()},
                                false),
        llvm::GlobalValue::ExternalLinkage, "choose_path", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Fn);
    auto *Return = llvm::BasicBlock::Create(Context, "return", Fn);
    auto *Exit = llvm::BasicBlock::Create(Context, "exit", Fn);
    B.SetInsertPoint(Entry);
    B.CreateCondBr(Fn->getArg(0), Exit, Return);
    B.SetInsertPoint(Return);
    B.CreateRet(B.getInt64(17));
    B.SetInsertPoint(Exit);
    llvm::Value *Target =
        Contract == 2 ? static_cast<llvm::Value *>(Fn->getArg(1)) : Service;
    auto *Call = B.CreateCall(ServiceType, Target);
    if (Contract != 0)
      Call->addFnAttr(llvm::Attribute::NoReturn);
    B.CreateUnreachable();
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    neverd::CEmitterOptions Options;
    Options.PreserveLLVMFunctionTypes = true;
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, OS, Options));
    EXPECT_NE(Source.find("__builtin_unreachable();"), std::string::npos)
        << Source;
    Source += R"(
#include <setjmp.h>
static jmp_buf destination;
static unsigned calls;
void finish_path(void) { ++calls; longjmp(destination, 1); }
int main(void) {
  if (choose_path(0, (void *)finish_path) != 17 || calls) return 1;
  if (!setjmp(destination)) {
    choose_path(1, (void *)finish_path);
    return 2;
  }
  return calls != 1;
}
)";
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Source,
                    {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

TEST(LLVMCVoidAnalysis, WholeModuleCollectsFPHelpersFromWindowsMetadataBodies) {
  using namespace neverd;
  llvm::LLVMContext Context;
  llvm::Module Module("windows-fp-helpers", Context);
  Module.setDataLayout("e-p:64:64");
  auto *Double = llvm::Type::getDoubleTy(Context);
  auto *Pointer = llvm::PointerType::getUnqual(Context);
  auto *Type =
      llvm::FunctionType::get(Double, {Double, Double, Pointer}, false);
  auto *Function = llvm::Function::Create(
      Type, llvm::GlobalValue::ExternalLinkage, "fp_body", Module);
  llvm::IRBuilder<> Builder(
      llvm::BasicBlock::Create(Context, "entry", Function));
  auto *Assembly = llvm::InlineAsm::get(
      Type, x86FPStateBinaryAsm(Intrinsic::X86FPAddState, 8),
      X86FPStateBinaryConstraints, true);
  auto *Call =
      Builder.CreateCall(Assembly, {Function->getArg(0), Function->getArg(1),
                                    Function->getArg(2)});
  Call->setMetadata(X86FPStateAsmMetadata, llvm::MDNode::get(Context, {}));
  Builder.CreateRet(Call);
  Function->setMetadata(
      windows_eh_md::NativeAttachment,
      llvm::MDNode::get(Context,
                        {llvm::ConstantAsMetadata::get(Builder.getInt1(true)),
                         llvm::MDString::get(Context, "seh-x64-native")}));
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(LLVMCEmitter().emit(Module, Out, Options));
  llvm::SmallVector<llvm::StringRef, 2> TargetFlags;
#if defined(__APPLE__) && defined(__aarch64__)
  // Apple Silicon runs this masked SSE control through Rosetta. Native Intel
  // and unmasked SSE exception behavior remain unverified.
  TargetFlags = {"-arch", "x86_64"};
#endif
  compileAndRun(Source + R"(
int main(void) {
  uint32_t initial, state = 0x1f80;
  __asm__ volatile("stmxcsr %0" : "=m"(initial));
  double value = fp_body(1.5, 2.25, &state);
  __asm__ volatile("ldmxcsr %0" :: "m"(initial));
  return value != 3.75 || state != 0x1f80;
}
)",
                TargetFlags);
}

TEST(LLVMCVoidAnalysis, FreezeOfARemainderNeedsNoProofOfItsDivisor) {
  // A poison or zero divisor is immediate undefined behavior in LLVM as in
  // C, so on a defined execution the divisor is the value C computes too.
  // Only the dividend can be the poison a later freeze defines, and here it
  // has a total projection: the recurrence prints, for a divisor nothing is
  // known about.
  for (bool Signed : {false, true}) {
    SCOPED_TRACE(Signed);
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-remainder-loop", Context);
    Module.setDataLayout("e-p:64:64");
    auto *I32 = llvm::Type::getInt32Ty(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(I32, {I32, I32, I32}, false),
        llvm::GlobalValue::ExternalLinkage, "remainder_loop", Module);
    auto *Entry = llvm::BasicBlock::Create(Context, "entry", Function);
    auto *Loop = llvm::BasicBlock::Create(Context, "loop", Function);
    auto *Exit = llvm::BasicBlock::Create(Context, "exit", Function);
    llvm::IRBuilder<> Builder(Entry);
    Builder.CreateBr(Loop);
    Builder.SetInsertPoint(Loop);
    auto *Index = Builder.CreatePHI(I32, 2);
    auto *Value = Builder.CreatePHI(I32, 2);
    Index->addIncoming(Builder.getInt32(0), Entry);
    Value->addIncoming(Function->getArg(0), Entry);
    // The step may overflow its flag; the freeze makes it the dividend's
    // own value before the division.
    auto *Stepped = Builder.CreateFreeze(
        Builder.CreateAdd(Value, Builder.getInt32(7), "stepped", true, true),
        "dividend");
    auto *Remainder = Signed ? Builder.CreateSRem(Stepped, Function->getArg(1))
                             : Builder.CreateURem(Stepped, Function->getArg(1));
    auto *Chosen = Builder.CreateFreeze(
        Builder.CreateAdd(Remainder, Builder.getInt32(3), "next", true, true),
        "chosen");
    auto *NextIndex = Builder.CreateAdd(Index, Builder.getInt32(1));
    Index->addIncoming(NextIndex, Loop);
    Value->addIncoming(Chosen, Loop);
    Builder.CreateCondBr(Builder.CreateICmpULT(NextIndex, Function->getArg(2)),
                         Loop, Exit);
    Builder.SetInsertPoint(Exit);
    Builder.CreateRet(Chosen);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
    compileAndRun(Source + (Signed ? R"(
int main(void) {
  const uint32_t divisors[] = {1, 3, 10, 0x7fffffffU, 0xfffffffdU};
  for (unsigned d = 0; d < 5; ++d) {
    uint32_t value = 12345;
    for (unsigned n = 1; n < 24; ++n) {
      value = (uint32_t)((int32_t)(value + 7U) % (int32_t)divisors[d]) + 3U;
      if ((uint32_t)remainder_loop(12345, divisors[d], n) != value) return 1;
    }
  }
  return 0;
}
)"
                                   : R"(
int main(void) {
  const uint32_t divisors[] = {1, 3, 10, 0x80000000U, 0xffffffffU};
  for (unsigned d = 0; d < 5; ++d) {
    uint32_t value = 0xfffffff0U;
    for (unsigned n = 1; n < 24; ++n) {
      value = (value + 7U) % divisors[d] + 3U;
      if ((uint32_t)remainder_loop(0xfffffff0U, divisors[d], n) != value)
        return 1;
    }
  }
  return 0;
}
)"));
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfASignedQuotientNeedsItsDividendOrDivisor) {
  // C's quotient of the least integer by -1 overflows. LLVM agrees when the
  // dividend is its own value, but not when the dividend is poison and the
  // least integer is merely C's choice for it: a possibly poison dividend
  // over a divisor that may be -1 stays refused, through a call as well.
  for (bool ThroughCall : {false, true}) {
    SCOPED_TRACE(ThroughCall);
    llvm::LLVMContext Context;
    llvm::Module Module("freeze-signed-quotient", Context);
    auto *I64 = llvm::Type::getInt64Ty(Context);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(I64, {I64, I64}, false),
        llvm::GlobalValue::ExternalLinkage, "unproved_quotient", Module);
    llvm::IRBuilder<> Builder(
        llvm::BasicBlock::Create(Context, "entry", Function));
    llvm::Value *Quotient = Builder.CreateSDiv(
        Builder.CreateAdd(Function->getArg(0), Builder.getInt64(1), "dividend",
                          false, true),
        Function->getArg(1));
    if (ThroughCall) {
      auto Callee = Module.getOrInsertFunction(
          "integer_service", llvm::FunctionType::get(I64, {I64}, false));
      Quotient = Builder.CreateCall(Callee, {Quotient});
    }
    Builder.CreateRet(Builder.CreateFreeze(Quotient));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                 std::runtime_error);
  }
}

TEST(LLVMCVoidAnalysis, FreezeOfGuardedDivisionAcrossLoopBackedges) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
define i32 @sum_quotients(ptr %p, i32 %raw, i32 %n) {
entry:
  %zero = icmp eq i32 %raw, 0
  %d = select i1 %zero, i32 1, i32 %raw
  br label %loop
loop:
  %index = phi i32 [ 0, %entry ], [ %inc, %loop ]
  %sum = phi i32 [ 0, %entry ], [ %next, %loop ]
  %value = freeze i32 %sum
  %slot = getelementptr i32, ptr %p, i32 %index
  %x = load i32, ptr %slot
  %min = icmp eq i32 %x, -2147483648
  %negative = icmp eq i32 -1, %d
  %overflow = and i1 %negative, %min
  %safe = select i1 %overflow, i32 1, i32 %d
  %q = sdiv i32 %x, %safe
  %part = select i1 %zero, i32 0, i32 %q
  %next = add i32 %value, %part
  %inc = add i32 %index, 1
  %again = icmp ult i32 %inc, %n
  br i1 %again, label %loop, label %exit
exit:
  ret i32 %next
}
define i64 @guarded_remainder(i64 %x, i64 %d) {
  %min = icmp eq i64 %x, -9223372036854775808
  %negative = icmp eq i64 %d, -1
  %zero = icmp eq i64 %d, 0
  %overflow = and i1 %min, %negative
  %guard = or i1 %zero, %overflow
  %safe = select i1 %guard, i64 1, i64 %d
  %r = srem i64 %x, %safe
  %value = freeze i64 %r
  ret i64 %value
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module);
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  compileAndRun(Source + R"(
int main(void) {
  int32_t x[] = {INT32_MIN, -17, 0, INT32_MAX, 31};
  for (int d = -4; d <= 4; ++d) {
    uint32_t acc = 0;
    for (unsigned i = 0; i < 5; ++i) {
      if (d) acc += (uint32_t)((int64_t)x[i] / d);
      if ((uint32_t)sum_quotients(x, d, i + 1) != acc) return 1;
    }
    int64_t expected = (d == 0 || d == -1) ? 0 : INT64_MIN % d;
    if ((int64_t)guarded_remainder(INT64_MIN, d) != expected) return 2;
  }
  return 0;
}
)");
}

TEST(LLVMCVoidAnalysis, FreezeRequiresTheGuardToCoverBothDivisionOperands) {
  // Keep a positive control with the same potentially poison dividend.
  for (unsigned Mutation = 0; Mutation <= 5; ++Mutation) {
    SCOPED_TRACE(Mutation);
    llvm::LLVMContext Context;
    llvm::Module Module("mismatched-division-guard", Context);
    auto *I32 = llvm::Type::getInt32Ty(Context);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(I32, {I32, I32, I32}, false),
        llvm::GlobalValue::ExternalLinkage, "wrong_guard", Module);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(Context, "entry", F));
    auto *X = B.CreateNSWAdd(F->getArg(0), B.getInt32(1));
    auto *D = F->getArg(1);
    auto *Min = B.CreateICmpEQ(Mutation == 0 ? F->getArg(0) : X,
                               B.getInt32(0x80000000));
    auto *Neg = B.CreateICmpEQ(Mutation == 1 ? F->getArg(2) : D,
                               B.getInt32(Mutation == 2 ? -2 : -1));
    auto *Guard = B.CreateAnd(Min, Neg);
    auto *One = B.getInt32(Mutation == 3 ? -1 : 1);
    auto *Den = Mutation == 4 ? B.CreateSelect(Guard, D, One)
                              : B.CreateSelect(Guard, One, D);
    B.CreateRet(B.CreateFreeze(B.CreateSDiv(X, Den)));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (Mutation == 5) {
      EXPECT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, {}));
      continue;
    }
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                 std::runtime_error);
  }
}

TEST(LLVMCVoidAnalysis, FreezeReadsRotationsCallMembersAndLinkerAddresses) {
  // Each of these has one bit pattern in C whatever its operands are: a
  // funnel shift, whose helper reduces the count; a member of the record or
  // vector a call returned; the result of assembly; an address the linker
  // computes. A freeze of an expression over them prints as the expression.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
@table = internal constant [4 x i32] [i32 3, i32 5, i32 7, i32 11]
declare i32 @llvm.fshl.i32(i32, i32, i32)
declare i32 @llvm.bswap.i32(i32)
declare { i64, i64 } @pair_service(i64)
declare { i32, i1 } @llvm.uadd.with.overflow.i32(i32, i32)
define i32 @rotated(i32 %seed, i32 %count, i32 %rounds) {
entry:
  br label %loop
loop:
  %index = phi i32 [ 0, %entry ], [ %next.index, %loop ]
  %value = phi i32 [ %seed, %entry ], [ %chosen, %loop ]
  %turned = call i32 @llvm.fshl.i32(i32 %value, i32 %value, i32 %count)
  %swapped = call i32 @llvm.bswap.i32(i32 %turned)
  %sum = add nsw i32 %swapped, 12345
  %chosen = freeze i32 %sum
  %next.index = add i32 %index, 1
  %again = icmp ult i32 %next.index, %rounds
  br i1 %again, label %loop, label %exit
exit:
  ret i32 %chosen
}
define i64 @member(i64 %x) {
  %pair = call { i64, i64 } @pair_service(i64 %x)
  %low = extractvalue { i64, i64 } %pair, 0
  %high = extractvalue { i64, i64 } %pair, 1
  %sum = add nuw i64 %low, %high
  %chosen = freeze i64 %sum
  ret i64 %chosen
}
define i32 @carried(i32 %a, i32 %b) {
  %pair = call { i32, i1 } @llvm.uadd.with.overflow.i32(i32 %a, i32 %b)
  %sum = extractvalue { i32, i1 } %pair, 0
  %next = add nsw i32 %sum, 1
  %chosen = freeze i32 %next
  ret i32 %chosen
}
define i64 @linked(i64 %x) {
  %sum = add nuw i64 %x, ptrtoint (ptr getelementptr inbounds (i8, ptr @table, i64 8) to i64)
  %chosen = freeze i64 %sum
  %same = sub i64 %chosen, ptrtoint (ptr @table to i64)
  ret i64 %same
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  Source += R"(
__typeof__(pair_service(0)) pair_service(uint64_t x) {
  __typeof__(pair_service(0)) result = {x * 3, x >> 7};
  return result;
}
static uint32_t rotl(uint32_t v, uint32_t n) {
  n %= 32;
  return n ? (v << n) | (v >> (32 - n)) : v;
}
int main(void) {
  for (uint32_t count = 0; count < 70; count += 3) {
    uint32_t value = 0x9e3779b9U;
    for (unsigned n = 1; n < 12; ++n) {
      value = __builtin_bswap32(rotl(value, count)) + 12345U;
      if ((uint32_t)rotated(0x9e3779b9U, count, n) != value) return 1;
    }
  }
  if (member(1000) != 1000 * 3 + (1000 >> 7)) return 2;
  if ((uint32_t)carried(0xfffffff0U, 0x20U) != 0x11U) return 3;
  if (linked(40) != 48) return 4;
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeChecksTheLanesPassedToAVectorCall) {
  // The callee reads a complete vector. Neither the overwritten poison seed
  // nor any intermediate insert is the argument the C expression evaluates.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare <2 x i64> @exchange_lanes(<2 x i64>)
define i64 @read_lane(i64 %x, i64 %y, ptr %save) {
  %second = insertelement <2 x i64> poison, i64 %y, i32 1
  %both = insertelement <2 x i64> %second, i64 %x, i32 0
  %pair = call <2 x i64> @exchange_lanes(<2 x i64> %both)
  %item = extractelement <2 x i64> %pair, i32 1
  %chosen = freeze i64 %item
  store i64 %chosen, ptr %save
  ret i64 %chosen
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  Source += R"(
typedef uint64_t words __attribute__((vector_size(16)));
static unsigned calls;
words exchange_lanes(words input) {
  ++calls;
  return (words){input[1], input[0] * 7 + input[1]};
}
int main(void) {
  uint64_t saved;
  for (uint64_t x = 1; x <= 64; ++x) {
    uint64_t y = UINT64_MAX - x * 2;
    if (read_lane(x, y, &saved) != x * 7 + y ||
        calls != x || saved != x * 7 + y) return 1;
  }
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeOfACallRequiresEveryVectorLane) {
  for (unsigned Case = 0; Case != 3; ++Case) {
    SCOPED_TRACE(Case);
    llvm::LLVMContext Context;
    llvm::Module Module("missing-lane", Context);
    llvm::IRBuilder<> B(Context);
    auto *Word = B.getInt64Ty();
    auto *Pair = llvm::FixedVectorType::get(Word, 2);
    auto *Function = llvm::Function::Create(
        llvm::FunctionType::get(Word, {Word, B.getDoubleTy()}, false),
        llvm::GlobalValue::ExternalLinkage, "missing_lane", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
    auto *Args = B.CreateInsertElement(llvm::PoisonValue::get(Pair),
                                       Function->getArg(0), B.getInt32(0));
    if (Case != 0) {
      // A present lane can itself be poison or a conversion unsafe in C.
      llvm::Value *Last = llvm::PoisonValue::get(Word);
      if (Case == 2)
        Last = B.CreateFPToUI(Function->getArg(1), Word);
      Args = B.CreateInsertElement(Args, Last, B.getInt32(1));
    }
    auto Callee = Module.getOrInsertFunction(
        "combine_lanes", llvm::FunctionType::get(Word, {Pair}, false));
    B.CreateRet(B.CreateFreeze(B.CreateCall(Callee, {Args})));
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, {}),
                 std::runtime_error);
  }
}

TEST(LLVMCVoidAnalysis, FreezeDoesNotReadOutsideAVectorResult) {
  // Normalization reduces the out-of-range extraction to poison. Freeze
  // may pick any stable word, without subscripting the vector in C.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare <2 x i64> @two_words(i64)
define i64 @bad_subscript(i64 %x, ptr %saved) {
  %pair = call <2 x i64> @two_words(i64 %x)
  %outside = extractelement <2 x i64> %pair, i32 2
  %chosen = freeze i64 %outside
  store i64 %chosen, ptr %saved
  ret i64 %chosen
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  Source += R"(
typedef uint64_t words __attribute__((vector_size(16)));
static unsigned calls;
words two_words(uint64_t x) { ++calls; return (words){x, x}; }
int main(void) {
  uint64_t saved;
  uint64_t result = bad_subscript(23, &saved);
  return result != saved || calls != 1;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source,
                  {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, FreezeReadsAWin64CallOnceAndChecksItsArgument) {
  for (bool Missing : {false, true}) {
    llvm::LLVMContext Context;
    llvm::Module Module("frozen-call", Context);
    Module.setDataLayout("e-p:64:64");
    llvm::IRBuilder<> B(Context);
    auto *Real = B.getDoubleTy();
    auto *Signature = llvm::FunctionType::get(Real, {Real}, false);
    auto *Callee = llvm::Function::Create(
        Signature, llvm::GlobalValue::ExternalLinkage, "adjust", Module);
    Callee->setCallingConv(llvm::CallingConv::Win64);
    auto *F = llvm::Function::Create(
        llvm::FunctionType::get(Real, {Real, B.getPtrTy()}, false),
        llvm::GlobalValue::ExternalLinkage, "measured", Module);
    B.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", F));
    llvm::Value *Arg = F->getArg(0);
    if (Missing)
      Arg = llvm::PoisonValue::get(Real);
    auto *Call = B.CreateCall(Callee, {Arg});
    Call->setCallingConv(llvm::CallingConv::Win64);
    auto *Chosen = B.CreateFreeze(Call);
    B.CreateStore(Chosen, F->getArg(1));
    B.CreateRet(Chosen);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    neverd::CEmitterOptions Options;
    Options.TheArch = neverd::Arch::X64;
    Options.Format = neverd::BinaryFormat::COFF;
    if (Missing) {
      EXPECT_THROW(neverd::LLVMCEmitter().emit(Module, Out, Options),
                   std::runtime_error);
      continue;
    }
    ASSERT_TRUE(neverd::LLVMCEmitter().emit(Module, Out, Options));
    Source += R"(
static unsigned calls;
double adjust(double x) { ++calls; return x * 2.0 + 0.5; }
int main(void) {
  double saved;
  double result = measured(-12.0, &saved);
  return result != -23.5 || saved != result || calls != 1;
}
)";
    for (const char *Level : {"-O0", "-O2"})
      compileAndRun(Source,
                    {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
  }
}

TEST(LLVMCVoidAnalysis, FreezeReadsFloatingValues) {
  // A float or a double has a value in C under every comparison, operation
  // and conversion here, a NaN and an infinity among them: a freeze of an
  // expression over them prints as the expression. An integer that need not
  // hold the number is the one conversion without a value.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
declare double @llvm.experimental.constrained.sitofp.f64.i64(i64, metadata, metadata)
declare i64 @llvm.fptosi.sat.i64.f64(double)
declare double @llvm.fabs.f64(double)
declare double @llvm.sqrt.f64(double)
declare double @number_service(double)
define i32 @ordered(i64 %a, i64 %b) strictfp {
  %x = call double @llvm.experimental.constrained.sitofp.f64.i64(i64 %a, metadata !"round.dynamic", metadata !"fpexcept.strict") strictfp
  %y = call double @llvm.experimental.constrained.sitofp.f64.i64(i64 %b, metadata !"round.dynamic", metadata !"fpexcept.strict") strictfp
  %less = fcmp olt double %x, %y
  %chosen = freeze i1 %less
  %result = zext i1 %chosen to i32
  ret i32 %result
}
define i64 @walked(ptr %p, i64 %bits, i32 %rounds) {
entry:
  %first = bitcast i64 %bits to double
  br label %loop
loop:
  %index = phi i32 [ 0, %entry ], [ %next.index, %loop ]
  %value = phi double [ %first, %entry ], [ %next, %loop ]
  %loaded = load double, ptr %p, align 1
  %sum = fadd double %value, %loaded
  %root = call double @llvm.sqrt.f64(double %sum)
  %next = call double @number_service(double %root)
  %image = bitcast double %next to i64
  %stepped = add nsw i64 %image, 1
  %chosen = freeze i64 %stepped
  %next.index = add i32 %index, 1
  %again = icmp ult i32 %next.index, %rounds
  br i1 %again, label %loop, label %exit
exit:
  ret i64 %chosen
}
define i64 @clamped(double %x, i32 %n) {
  %size = call double @llvm.fabs.f64(double %x)
  %count = sitofp i32 %n to double
  %ratio = fdiv double %size, %count
  %whole = call i64 @llvm.fptosi.sat.i64.f64(double %ratio)
  %next = add nsw i64 %whole, 1
  %chosen = freeze i64 %next
  ret i64 %chosen
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  Source += R"(
double number_service(double x) { return x * 0.5 + 3; }
static uint64_t image(double x) {
  uint64_t bits;
  __builtin_memcpy(&bits, &x, sizeof(bits));
  return bits;
}
int main(void) {
  const int64_t numbers[] = {0, 1, -1, 5, INT64_MIN, INT64_MAX, INT64_MAX - 1};
  for (unsigned i = 0; i < 7; ++i)
    for (unsigned j = 0; j < 7; ++j)
      if (ordered(numbers[i], numbers[j]) !=
          ((double)numbers[i] < (double)numbers[j]))
        return 1;
  double step = 2.25;
  const double starts[] = {0.0, 4.0, -1000.0, __builtin_inf()};
  for (unsigned i = 0; i < 4; ++i)
    for (unsigned rounds = 1; rounds < 6; ++rounds) {
      double value = starts[i];
      for (unsigned n = 0; n < rounds; ++n)
        value = number_service(__builtin_sqrt(value + step));
      const uint64_t got = walked(&step, image(starts[i]), rounds);
      if (value != value) {
        const uint64_t before = got - 1;
        double held;
        __builtin_memcpy(&held, &before, sizeof(held));
        if (held == held) return 2;
      } else if (got != image(value) + 1)
        return 3;
    }
  if (clamped(-7.5, 2) != 4 || clamped(0.0, 0) != 1 ||
      clamped(9.0, -4) != UINT64_MAX)
    return 4;
  return 0;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    compileAndRun(Source, {Level, "-fno-math-errno", "-fsanitize=undefined",
                           "-fsanitize-trap=all"});
}

TEST(LLVMCVoidAnalysis, ASelectStatementConvertsAPointerSpelledArm) {
  // A select of integers whose arm is a frame address: the address prints
  // as a pointer, and C's conditional takes no pointer beside an integer.
  // The select has two readers, so it is a statement of its own.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Error;
  auto Module = llvm::parseAssemblyString(R"ir(
target datalayout = "e-p:64:64"
define i64 @pick(i1 %take, i64 %value) {
entry:
  %frame = alloca [16 x i8], align 8
  %slot = getelementptr inbounds i8, ptr %frame, i64 8
  %address = ptrtoint ptr %slot to i64
  %base = ptrtoint ptr %frame to i64
  %chosen = select i1 %take, i64 %value, i64 %address
  store volatile i64 %chosen, ptr %frame, align 8
  %distance = sub i64 %chosen, %base
  ret i64 %distance
}
)ir",
                                          Error, Context);
  ASSERT_TRUE(Module) << Error.getMessage().str();
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(neverd::LLVMCEmitter().emit(*Module, Out, {}));
  compileAndRun(Source + R"(
int main(void) {
  /* The frame's own slot is eight bytes above its base. */
  return pick(0, 5) == 8 ? 0 : 1;
}
)");
}

} // namespace
