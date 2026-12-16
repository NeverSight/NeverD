//===- SymSimplifyGuardTests.cpp - Obfuscation guard for SymSimplify -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Pins the contract SymSimplifyPass owes the rest of the optimizer.
///
/// Three things are held here.  The one-way barrier that keeps an
/// obfuscate-then-patch run from undoing itself: the pass measures mixed
/// boolean-arithmetic back to its shortest form -- exactly what the MBA
/// obfuscator injects -- so a stamped function must be left untouched while an
/// unstamped one is still simplified.  The promise that a rewrite never costs
/// the reader more than it saves, on inputs where the shortest measured form is
/// not the shortest instruction sequence.  And the joint fixed point with
/// InstCombine, checked through the real default pipeline rather than through a
/// pass list assembled for the test.
///
//===----------------------------------------------------------------------===//

#include "../../../lib/pass/ir/simplify/common/SymSimplifyDetail.h"
#include "SemanticConvergence.h"
#include "gtest/gtest.h"

#include "neverd/Common.h"
#include "neverd/backend/ExceptionRewriteContract.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/pass/ir/simplify/SymSimplifyPass.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/Analysis/ConstantFolding.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DIBuilder.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Type.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <limits>
#include <map>
#include <string>
#include <vector>

using namespace neverd;

namespace {

unsigned instructionCount(const llvm::Function &F) {
  unsigned N = 0;
  for (const llvm::BasicBlock &BB : F)
    N += static_cast<unsigned>(BB.size());
  return N;
}

std::string printFunction(const llvm::Function &F) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  F.print(OS);
  return Text;
}

std::string printModule(const llvm::Module &M) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  M.print(OS, nullptr);
  return Text;
}

// `@f(i32 %x, i32 %y)` whose body is the carry-save spelling of `x + y`,
//   (x ^ y) + 2*(x & y),
// the canonical MBA rewriting of an addition.  It is at once what the
// simplifier is meant to recover and what the obfuscator emits, so it doubles
// as the thing that has to survive untouched once the function is stamped.
llvm::Function *buildCarrySaveAdd(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, "f", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Xor = B.CreateXor(X, Y);
  llvm::Value *And = B.CreateAnd(X, Y);
  llvm::Value *Two = B.CreateMul(And, llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateAdd(Xor, Two));
  return F;
}

/// x + y as twice the OR less the XOR: a sum the source views' word
/// identities do not read, so only the symbolic optimizer shortens it.
llvm::Function *buildTwiceOrLessXor(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, "f", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Twice =
      B.CreateMul(B.CreateOr(X, Y), llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateSub(Twice, B.CreateXor(X, Y)));
  return F;
}

llvm::Function *buildCarrySaveAddShift(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I64 = llvm::Type::getInt64Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(I64, {Ptr, I64}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "shift_f", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = B.CreateLoad(I64, F->getArg(0));
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Xor = B.CreateXor(X, Y);
  llvm::Value *And = B.CreateAnd(X, Y);
  llvm::Value *Two = B.CreateShl(And, llvm::ConstantInt::get(I64, 1));
  B.CreateRet(B.CreateAdd(Xor, Two));
  return F;
}

llvm::Function *buildSplitWordCarrySave(llvm::Module &M, bool SignedNoWrap) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *I64 = llvm::Type::getInt64Ty(C);
  auto *FT = llvm::FunctionType::get(I64, {I32, I32, I32, I32}, false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                             SignedNoWrap ? "packed_nsw" : "packed_nuw", &M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  auto It = F->arg_begin();
  llvm::Value *AL = &*It++;
  llvm::Value *AH = &*It++;
  llvm::Value *BL = &*It++;
  llvm::Value *BH = &*It++;
  llvm::Value *Parity = B.CreateXor(AL, BL);
  llvm::Value *Both = B.CreateAnd(AL, BL);
  llvm::Value *HighParity = B.CreateXor(AH, BH);
  llvm::Value *HighBoth = B.CreateAnd(AH, BH);
  auto *Funnel =
      llvm::Intrinsic::getOrInsertDeclaration(&M, llvm::Intrinsic::fshl, {I32});
  llvm::Value *Shifted = B.CreateCall(Funnel, {HighBoth, Both, B.getInt32(1)});
  llvm::Value *Low = B.CreateAdd(AL, BL);
  llvm::Value *Carry = B.CreateICmpULT(Low, Parity);
  llvm::Value *High =
      B.CreateAdd(B.CreateAdd(HighParity, Shifted), B.CreateZExt(Carry, I32));
  llvm::Value *Upper =
      B.CreateShl(B.CreateZExt(High, I64), B.getInt64(32), "",
                  /*HasNUW=*/!SignedNoWrap, /*HasNSW=*/SignedNoWrap);
  B.CreateRet(B.CreateDisjointOr(Upper, B.CreateZExt(Low, I64)));
  return F;
}

/// Two 128-bit words assembled from 64-bit halves, as a lifted vector
/// instruction's operands are: the widened \p A is the low half of the first
/// and, shifted up, the high half of the second.  Each word feeds a store, so
/// each is its own root, and the widening they share is opaque to both.
llvm::Function *buildSharedHalfWords(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I64 = llvm::Type::getInt64Ty(C);
  auto *I128 = llvm::Type::getInt128Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(llvm::Type::getVoidTy(C),
                                     {I64, I64, Ptr, Ptr}, false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "shared_half_words", &M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  llvm::Value *A = F->getArg(0);
  llvm::Value *Bv = F->getArg(1);
  llvm::Value *WideA = B.CreateZExt(A, I128);
  llvm::Value *HighB = B.CreateShl(B.CreateZExt(Bv, I128), B.getIntN(128, 64),
                                   "", /*HasNUW=*/true);
  B.CreateStore(B.CreateDisjointOr(HighB, WideA), F->getArg(2));
  llvm::Value *HighA = B.CreateShl(WideA, B.getIntN(128, 64), "",
                                   /*HasNUW=*/true);
  llvm::Value *LowX = B.CreateZExt(B.CreateXor(Bv, B.getInt64(85)), I128);
  B.CreateStore(B.CreateDisjointOr(HighA, LowX), F->getArg(3));
  B.CreateRetVoid();
  return F;
}

/// The smallest expression for which semantic measurement can improve on the
/// canonical builders: `~x + 1 == -x`.
llvm::Function *buildComplementPlusOne(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "complement_plus_one", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  B.CreateRet(B.CreateAdd(B.CreateNot(X), llvm::ConstantInt::get(I32, 1)));
  return F;
}

/// A carry-save spelling whose left input is supplied by \p MakeLeft.  It gives
/// the poison-domain tests below a shape the solver would otherwise shorten
/// from `(left ^ y) + 2*(left & y)` to `left + y`.
llvm::Function *buildCarrySaveWithLeft(
    llvm::Module &M, llvm::StringRef Name,
    llvm::function_ref<llvm::Value *(llvm::IRBuilder<> &, llvm::Value *)>
        MakeLeft) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *Left = MakeLeft(B, F->getArg(0));
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Xor = B.CreateXor(Left, Y);
  llvm::Value *And = B.CreateAnd(Left, Y);
  llvm::Value *Two = B.CreateMul(And, llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateAdd(Xor, Two));
  return F;
}

/// The repeated counterpart to buildCarrySaveWithLeft.  Each equivalent left
/// instruction has one use, so the eligibility matrix exercises translation
/// of that instruction instead of the opaque-leaf path.
llvm::Function *buildCarrySaveWithRepeatedLeft(
    llvm::Module &M, llvm::StringRef Name,
    llvm::function_ref<llvm::Value *(llvm::IRBuilder<> &, llvm::Value *)>
        MakeLeft) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *LeftForXor = MakeLeft(B, X);
  llvm::Value *LeftForAnd = MakeLeft(B, X);
  llvm::Value *Xor = B.CreateXor(LeftForXor, Y);
  llvm::Value *And = B.CreateAnd(LeftForAnd, Y);
  llvm::Value *Two = B.CreateMul(And, llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateAdd(Xor, Two));
  return F;
}

/// Two structurally equal, separately built values whose xor is zero.  This is
/// the direct eligibility probe for safe operators: translating the two
/// one-use definitions makes them the same symbolic node, while leaving either
/// definition opaque gives two unrelated inputs and cannot prove the result.
llvm::Function *buildCancellationWithRepeatedLeft(
    llvm::Module &M, llvm::StringRef Name,
    llvm::function_ref<llvm::Value *(llvm::IRBuilder<> &, llvm::Value *)>
        MakeLeft) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  B.CreateRet(B.CreateXor(MakeLeft(B, X), MakeLeft(B, X)));
  return F;
}

/// A carry-save spelling whose two left inputs are separate instances of the
/// same binary operation.  Giving each instance one use makes the translator
/// inspect the operation itself instead of treating a shared instruction as an
/// opaque leaf.
llvm::Function *
buildCarrySaveWithRepeatedBinaryLeft(llvm::Module &M, llvm::StringRef Name,
                                     llvm::Instruction::BinaryOps Opcode) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Divisor = F->getArg(1);
  llvm::Value *Y = F->getArg(2);
  llvm::Value *LeftForXor = B.CreateBinOp(Opcode, X, Divisor);
  llvm::Value *LeftForAnd = B.CreateBinOp(Opcode, X, Divisor);
  llvm::Value *Xor = B.CreateXor(LeftForXor, Y);
  llvm::Value *And = B.CreateAnd(LeftForAnd, Y);
  llvm::Value *Two = B.CreateMul(And, llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateAdd(Xor, Two));
  return F;
}

/// Put one unsafe value behind a shared PHI.  The PHI itself remains opaque to
/// the symbolic engine, so rejecting this root demonstrates that the
/// definedness walk crosses control-flow leaves without trying to translate
/// them.
llvm::Function *buildCarrySaveWithPhiLeft(
    llvm::Module &M, llvm::StringRef Name,
    llvm::function_ref<llvm::Value *(llvm::IRBuilder<> &, llvm::Value *)>
        MakeUnsafe) {
  llvm::LLVMContext &C = M.getContext();
  auto *I1 = llvm::Type::getInt1Ty(C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I1, I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);

  auto *Entry = llvm::BasicBlock::Create(C, "entry", F);
  auto *UnsafeBB = llvm::BasicBlock::Create(C, "unsafe", F);
  auto *SafeBB = llvm::BasicBlock::Create(C, "safe", F);
  auto *MergeBB = llvm::BasicBlock::Create(C, "merge", F);
  llvm::IRBuilder<> B(Entry);
  B.CreateCondBr(F->getArg(0), UnsafeBB, SafeBB);

  B.SetInsertPoint(UnsafeBB);
  llvm::Value *Unsafe = MakeUnsafe(B, F->getArg(1));
  B.CreateBr(MergeBB);
  B.SetInsertPoint(SafeBB);
  B.CreateBr(MergeBB);

  B.SetInsertPoint(MergeBB);
  auto *Left = B.CreatePHI(I32, 2);
  Left->addIncoming(Unsafe, UnsafeBB);
  Left->addIncoming(F->getArg(1), SafeBB);
  llvm::Value *Y = F->getArg(2);
  llvm::Value *Xor = B.CreateXor(Left, Y);
  llvm::Value *And = B.CreateAnd(Left, Y);
  llvm::Value *Two = B.CreateMul(And, llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateAdd(Xor, Two));
  return F;
}

// Without the stamp the pass sees straight through the carry-save form; pinning
// this on its own is what makes the skip test below meaningful rather than
// vacuous (a pass that never fires would also "leave a stamped function
// alone").
TEST(SymSimplifyGuard, RewritesMixedBooleanArithmeticWhenUnstamped) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildCarrySaveAdd(M);

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, GeneratedVariableShiftsRequireCompleteValueBounds) {
  namespace sym = neverd::symbolic;
  for (unsigned Width : {8u, 16u, 32u, 64u, 65u, 128u, 257u}) {
    SCOPED_TRACE(Width);
    const bool Supported = Width <= sym::SymKnownBits::MaxWidth;
    sym::SymContext Ctx;
    Translator Xlat(Ctx);
    auto X = Ctx.mkVar("x", Width);
    auto Count = Ctx.mkVar("count", Width);
    for (auto Op : {sym::SymOp::Shl, sym::SymOp::LShr, sym::SymOp::AShr}) {
      auto Shift = [&](sym::SymRef N) {
        return Op == sym::SymOp::Shl    ? Ctx.mkShl(X, N)
               : Op == sym::SymOp::LShr ? Ctx.mkLShr(X, N)
                                        : Ctx.mkAShr(X, N);
      };
      auto Bounded = Ctx.mkAnd(Count, Ctx.mkConst(Width, Width - 1));
      EXPECT_EQ(Xlat.hasCompatibleResultSemantics(Shift(Bounded)), Supported);
      EXPECT_FALSE(Xlat.hasCompatibleResultSemantics(Shift(Count)));
      EXPECT_FALSE(Xlat.hasCompatibleResultSemantics(
          Shift(Ctx.mkAnd(Count, Ctx.mkConst(Width, Width)))));
      EXPECT_FALSE(Xlat.hasCompatibleResultSemantics(
          Shift(Ctx.mkAdd(Bounded, Ctx.mkConst(Width, 1)))));
      for (uint64_t I = 0; I < 2 * Width; ++I)
        EXPECT_LT(
            Ctx.eval(Bounded, {llvm::APInt(Width, 0), llvm::APInt(Width, I)})
                .getLimitedValue(),
            Width);
    }
    auto Small = Ctx.mkVar("small", 8);
    auto Extended = Ctx.mkZExt(Ctx.mkAnd(Small, Ctx.mkConst(8, 7)), Width);
    EXPECT_EQ(Xlat.hasCompatibleResultSemantics(Ctx.mkLShr(X, Extended)),
              Supported);
  }
}

TEST(SymSimplifyGuard, LeafRootsDoNotCountAsRemovableInstructions) {
  llvm::LLVMContext C;
  llvm::Module M("leaf-roots", C);
  auto *Ty = llvm::Type::getInt32Ty(C);
  auto *F = llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  auto Callee =
      M.getOrInsertFunction("read_word", llvm::FunctionType::get(Ty, false));
  auto *Arg = F->getArg(0);
  auto *Literal = B.getInt32(3);
  auto *Call = B.CreateCall(Callee);
  auto *Sum = B.CreateAdd(Arg, Literal);
  B.CreateRet(Sum);
  sym::SymContext Ctx;
  Translator Xlat(Ctx);
  ASSERT_TRUE(Xlat.in(Sum));
  ASSERT_EQ(Xlat.descendedInsts(), 1u);
  llvm::Value *Leaves[] = {Arg, Literal, Call};
  for (auto *Leaf : Leaves) {
    EXPECT_TRUE(Xlat.in(Leaf));
    EXPECT_EQ(Xlat.descendedInsts(), 1u);
  }
}

TEST(SymSimplifyGuard, TranslatesRotationsAndPreservesBothFunnelInputs) {
  namespace sym = neverd::symbolic;
  llvm::LLVMContext C;
  llvm::Module M("rotations", C);
  auto *Ty = llvm::IntegerType::get(C, 17);
  auto *FT = llvm::FunctionType::get(Ty, {Ty, Ty, Ty}, false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage, "f", M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  auto *X = F->getArg(0), *Y = F->getArg(1), *Count = F->getArg(2);
  for (const auto ID : {llvm::Intrinsic::fshl, llvm::Intrinsic::fshr}) {
    SCOPED_TRACE(ID);
    auto *Rotate = B.CreateIntrinsic(ID, {Ty}, {X, X, Count});
    auto *At = B.CreateRet(Rotate);
    sym::SymContext Ctx;
    Translator Xlat(Ctx);
    auto R = Xlat.in(Rotate);
    ASSERT_TRUE(R);
    EXPECT_EQ(Ctx.op(R),
              ID == llvm::Intrinsic::fshl ? sym::SymOp::Rol : sym::SymOp::Ror);
    ASSERT_TRUE(Xlat.hasCompatibleResultSemantics(R));
    llvm::SmallVector<llvm::Instruction *, 4> Generated;
    auto *Out =
        llvm::dyn_cast_or_null<llvm::IntrinsicInst>(Xlat.out(R, At, Generated));
    ASSERT_NE(Out, nullptr);
    EXPECT_EQ(Out->getIntrinsicID(), ID);
    EXPECT_EQ(Out->getArgOperand(0), X);
    EXPECT_EQ(Out->getArgOperand(1), X);
    EXPECT_EQ(Out->getArgOperand(2), Count);
    EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    At->eraseFromParent();
    // At zero (including a multiple of the width) a right funnel reads
    // its second word. Different-word variable funnels remain opaque.
    auto *Zero =
        B.CreateIntrinsic(ID, {Ty}, {X, Y, llvm::ConstantInt::get(Ty, 34)});
    Translator Funnel(Ctx);
    EXPECT_EQ(Funnel.in(Zero), Funnel.in(ID == llvm::Intrinsic::fshl ? X : Y));
    auto *Variable = B.CreateIntrinsic(ID, {Ty}, {X, Y, Count});
    EXPECT_FALSE(isTranslatable(Variable, false));
    auto *Splice =
        B.CreateIntrinsic(ID, {Ty}, {X, Y, llvm::ConstantInt::get(Ty, 23)});
    const auto Translated = Funnel.in(Splice);
    ASSERT_TRUE(Translated);
    const unsigned Left = ID == llvm::Intrinsic::fshl ? 6 : 11;
    EXPECT_EQ(Translated,
              Ctx.mkOr(Ctx.mkShl(Funnel.in(X), Ctx.mkConst(17, Left)),
                       Ctx.mkLShr(Funnel.in(Y), Ctx.mkConst(17, 17 - Left))));
  }
  B.CreateRet(X);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, RewritesCarrySaveAdditionWithAConstantLeftShift) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildCarrySaveAddShift(M);

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  for (const llvm::Instruction &I : llvm::instructions(*F))
    EXPECT_NE(I.getOpcode(), llvm::Instruction::Xor) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, DisjointShiftWindowsRequireEveryOutputBitToBeSeparate) {
  llvm::LLVMContext C;
  llvm::Module M("shift-windows", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  auto *F = llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  auto *X = F->getArg(0), *Y = F->getArg(1);
  for (unsigned L = 1; L < 8; ++L) {
    for (unsigned R = 1; R < 8; ++R) {
      auto *Join = B.CreateDisjointOr(B.CreateShl(X, L), B.CreateLShr(Y, R));
      symbolic::SymContext Ctx;
      Translator Xlat(Ctx);
      const auto Expr = Xlat.in(Join);
      const bool Disjoint = ((0xffu << L) & (0xffu >> R)) == 0;
      ASSERT_EQ(Expr.isValid(), Disjoint) << L << "," << R;
      if (Disjoint) {
        symbolic::SymEvalPlan Plan(Ctx, Expr);
        for (unsigned A : {0u, 1u, 127u, 128u, 255u})
          for (unsigned D : {0u, 1u, 127u, 128u, 255u})
            EXPECT_EQ(Plan.evalU64({A, D}), ((A << L) | (D >> R)) & 255u);
      }
    }
  }
  // Matching lane widths alone cannot justify sign fill or a poison child.
  symbolic::SymContext Ctx;
  Translator Xlat(Ctx);
  auto *High = B.CreateShl(X, 4);
  EXPECT_FALSE(Xlat.in(B.CreateDisjointOr(High, B.CreateAShr(Y, 4))));
  auto *Exact = llvm::cast<llvm::BinaryOperator>(B.CreateLShr(Y, 4));
  Exact->setIsExact(true);
  EXPECT_FALSE(Xlat.in(B.CreateDisjointOr(High, Exact)));
  B.CreateRet(X);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, ProvesPackedDisjointOrAndUnsignedWidenedShift) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSplitWordCarrySave(M, /*SignedNoWrap=*/false);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  const SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F);
  EXPECT_GT(Result.Rewrites, 0u) << printFunction(*F);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Equivalent);
  const std::string After = printFunction(*F);
  EXPECT_NE(After.find("add i64"), std::string::npos) << After;
  EXPECT_EQ(After.find("@llvm.fshl"), std::string::npos) << After;
  EXPECT_EQ(After.find("or disjoint"), std::string::npos) << After;
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SynthesisProofBudgetDoesNotLimitSplitWordRecovery) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSplitWordCarrySave(M, /*SignedNoWrap=*/false);
  SymSimplifyOptions Options;
  Options.EnableSynthesis = true;
  Options.SynthesisSolver = solver::SolverOptions::sourceView();
  Options.SynthesisSolver->Blast.MaxWidth = 8;
  const auto Result = SymSimplifyPass::simplifyWithResult(*F, Options);
  EXPECT_GT(Result.Rewrites, 0u) << printFunction(*F);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Equivalent);
  EXPECT_EQ(printFunction(*F).find("@llvm.fshl"), std::string::npos);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SplitWordBehindASharedWideningStaysAnOrdinaryOr) {
  // Neither word can see the 64-bit value inside the widening it shares with
  // the other, so it must be read as an OR of that opaque leaf, not as a
  // concatenation of a half it has no reading for.
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSharedHalfWords(M);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  const SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F);
  EXPECT_NE(Result.Proof, solver::ProofStatus::Different);
  const std::string After = printFunction(*F);
  EXPECT_EQ(llvm::StringRef(After).count("store i128"), 2u) << After;
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, RetainsSignedNoWrapShiftWithUnprovedDomain) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSplitWordCarrySave(M, /*SignedNoWrap=*/true);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  SymSimplifyPass::simplify(*F);
  const std::string After = printFunction(*F);
  EXPECT_NE(After.find("shl nsw i64"), std::string::npos) << After;
  EXPECT_NE(After.find("or disjoint i64"), std::string::npos) << After;
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, RewritesTheSmallestNontrivialIdentity) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildComplementPlusOne(M);
  unsigned Before = instructionCount(*F);

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u);
  EXPECT_LT(instructionCount(*F), Before);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// A builder can apply the identity a region spells before derivation runs.
// With t = x | y, zext((t - x) | t) builds as zext(x | y): neither an operand
// of the zext nor anything derivation still changes. The region qualified for
// measurement, so what construction made of it is the rewrite.
TEST(SymSimplifyGuard, RewritesARegionItsBuildersAlreadyFolded) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I8 = llvm::Type::getInt8Ty(C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I8, I8}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "absorbed", &M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  llvm::Value *X = F->getArg(0);
  llvm::Value *T = B.CreateOr(F->getArg(1), X);
  B.CreateRet(B.CreateZExt(B.CreateOr(B.CreateSub(T, X), T), I32));
  const unsigned Before = instructionCount(*F);

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u);
  EXPECT_LT(instructionCount(*F), Before);
  for (const llvm::Instruction &I : llvm::instructions(*F))
    EXPECT_NE(I.getOpcode(), llvm::Instruction::Sub) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// A rewrite must not leave the expression it replaced behind.  The pipeline
// runs InstCombine after this pass and would sweep it, but the C ABI, the CLI
// and the plugins call `simplify` on its own, so the entry point has to return
// clean IR by itself -- the carry-save spelling's `xor` and `and` are gone once
// the addition they encoded has been recovered.
TEST(SymSimplifyGuard, SweepsTheExpressionItRewroteAway) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildCarrySaveAdd(M);

  ASSERT_GT(SymSimplifyPass::simplify(*F), 0u);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  unsigned Leftover = 0;
  for (llvm::Instruction &I : llvm::instructions(*F))
    if (I.getOpcode() == llvm::Instruction::Xor ||
        I.getOpcode() == llvm::Instruction::And)
      ++Leftover;
  EXPECT_EQ(Leftover, 0u);
}

// `@g(i32 %x, i32 %y, i32 %z)` spelling
//   (x | y | z) - (x & y & z) - ((x ^ y) & (y ^ z)),
// a three-input linear MBA whose value is `x ^ z`.  The point of it is that the
// answer does not mention `y` at all: a measurement discovers the result cannot
// depend on it, whereas nothing InstCombine can state ever drops an input that
// appears on both sides of a subtraction.  So a run that leaves `%y` unused is
// evidence the measurement fired, not the peephole simplifier.
llvm::Function *buildVanishingVariable(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, "g", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Z = F->getArg(2);
  llvm::Value *Or = B.CreateOr(B.CreateOr(X, Y), Z);
  llvm::Value *And = B.CreateAnd(B.CreateAnd(X, Y), Z);
  llvm::Value *Cross = B.CreateAnd(B.CreateXor(X, Y), B.CreateXor(Y, Z));
  B.CreateRet(B.CreateSub(B.CreateSub(Or, And), Cross));
  return F;
}

// The rewrite is judged as instructions, not as the measured tree, so it can
// never hand a reader more than it was given.  Pinning it on the carry-save add
// keeps the guarantee observable: the recovered `add` is strictly fewer
// instructions than the xor/and/mul/add it replaced, and a plain arithmetic
// function -- nothing to measure -- is returned untouched rather than churned.
TEST(SymSimplifyGuard, NeverGrowsTheInstructionCount) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);

  llvm::Function *Mba = buildCarrySaveAdd(M);
  unsigned Before = instructionCount(*Mba);
  ASSERT_GT(SymSimplifyPass::simplify(*Mba), 0u);
  EXPECT_LT(instructionCount(*Mba), Before);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32}, /*isVarArg=*/false);
  auto *Plain =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, "h", &M);
  auto *BB = llvm::BasicBlock::Create(C, "entry", Plain);
  llvm::IRBuilder<> B(BB);
  llvm::Value *Prod = B.CreateMul(Plain->getArg(0), Plain->getArg(1));
  B.CreateRet(B.CreateAdd(Prod, llvm::ConstantInt::get(I32, 3)));
  unsigned PlainBefore = instructionCount(*Plain);
  EXPECT_EQ(SymSimplifyPass::simplify(*Plain), 0u);
  EXPECT_EQ(instructionCount(*Plain), PlainBefore);
}

// Undef and poison are not ordinary symbolic inputs.  Undef may choose a
// different value at each use, while poison lies outside the engine's total
// bitvector domain.  Turning either into one stable placeholder would make the
// carry-save identity look applicable when LLVM does not grant that premise.
TEST(SymSimplifyGuard, LeavesExplicitUndefAndPoisonOpaque) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);

  llvm::Function *WithUndef = buildCarrySaveWithLeft(
      M, "with_undef", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateXor(X, llvm::UndefValue::get(X->getType()));
      });
  llvm::Function *WithPoison = buildCarrySaveWithLeft(
      M, "with_poison", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateXor(X, llvm::PoisonValue::get(X->getType()));
      });
  llvm::Function *WithUndefSelect = buildCarrySaveWithLeft(
      M, "with_undef_select", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        llvm::Value *Cond =
            B.CreateICmpEQ(X, llvm::ConstantInt::get(X->getType(), 0));
        return B.CreateSelect(Cond, llvm::UndefValue::get(X->getType()), X);
      });

  EXPECT_EQ(SymSimplifyPass::simplify(*WithUndef), 0u);
  EXPECT_EQ(SymSimplifyPass::simplify(*WithPoison), 0u);
  EXPECT_EQ(SymSimplifyPass::simplify(*WithUndefSelect), 0u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// A total bitvector shift and an LLVM shift have different domains: the latter
// produces poison when the amount is out of range.  Poison-generating flags
// similarly narrow the domain of otherwise wrapping arithmetic.  Until those
// preconditions are represented explicitly, the pass must not reason through
// either operation or cancel it as an opaque placeholder.
TEST(SymSimplifyGuard, LeavesPoisonGeneratingOperationsOpaque) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);

  llvm::Function *WithOvershift = buildCarrySaveWithLeft(
      M, "with_overshift", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateShl(
            X, llvm::ConstantInt::get(X->getType(),
                                      X->getType()->getIntegerBitWidth()));
      });
  llvm::Function *WithNSW = buildCarrySaveWithLeft(
      M, "with_nsw", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateNSWAdd(X, llvm::ConstantInt::get(X->getType(), 1));
      });

  EXPECT_EQ(SymSimplifyPass::simplify(*WithOvershift), 0u);
  EXPECT_EQ(SymSimplifyPass::simplify(*WithNSW), 0u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, MaskedNoWrapAdmissionMatchesExhaustiveByteDomains) {
  llvm::LLVMContext C;
  llvm::Module M("masked_add_domains", C);
  auto *I8 = llvm::Type::getInt8Ty(C);
  for (unsigned A : {0x35u, 0x7fu, 0x80u, 0x93u, 0xffu}) {
    for (unsigned B : {0u, 1u, 0x11u, 0x80u, 0xffu}) {
      for (unsigned Flags : {1u, 2u, 3u}) {
        SCOPED_TRACE(::testing::Message() << A << "," << B << "," << Flags);
        auto *F =
            llvm::Function::Create(llvm::FunctionType::get(I8, {I8, I8}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
        llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
        auto make = [&] {
          auto *L = IR.CreateAnd(F->getArg(0), IR.getInt8(A));
          auto *R = IR.CreateAnd(F->getArg(1), IR.getInt8(B));
          return IR.CreateAdd(L, R, "", Flags & 1, Flags & 2);
        };
        auto *Root = IR.CreateXor(make(), make());
        IR.CreateRet(Root);
        bool Defined = true;
        // Independent integer arithmetic checks every pair, including each
        // sign/unsigned overflow boundary; flags are never evidence here.
        for (unsigned X = 0; X != 256; ++X)
          for (unsigned Y = 0; Y != 256; ++Y) {
            unsigned L = X & A, R = Y & B;
            int SL = L < 128 ? int(L) : int(L) - 256;
            int SR = R < 128 ? int(R) : int(R) - 256;
            Defined &= (!(Flags & 1) || L + R < 256) &&
                       (!(Flags & 2) || (SL + SR >= -128 && SL + SR <= 127));
          }
        auto Result = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Result.has_value(), Defined) << printFunction(*F);
        if (Result)
          EXPECT_TRUE(Result->isZero());
      }
    }
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, FlaggedLeftShiftsRequireTheCompleteInputRangeToFit) {
  llvm::LLVMContext C;
  llvm::Module M("masked_left_shift", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  auto *F = llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
  llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
  for (unsigned Mask : {7u, 15u, 31u, 63u, 127u}) {
    for (unsigned K : {0u, 1u, 2u, 3u, 7u, 8u}) {
      for (unsigned Flags : {1u, 2u, 3u}) {
        auto *Left = IR.CreateAnd(F->getArg(0), IR.getInt8(Mask));
        auto *Right = IR.CreateAnd(F->getArg(1), IR.getInt8(1));
        auto *Sum = IR.CreateAdd(Left, Right);
        auto *Shift = IR.CreateShl(Sum, K, "", Flags & 1, Flags & 2);
        bool Defined = K < 8;
        for (unsigned X = 0; X < 256 && Defined; ++X) {
          for (unsigned Y : {0u, 1u}) {
            const unsigned U = (X & Mask) + Y;
            const int S = U < 128 ? int(U) : int(U) - 256;
            const int Product = S * int(1u << K);
            Defined &= (!(Flags & 1) || (U << K) < 256) &&
                       (!(Flags & 2) || (Product >= -128 && Product <= 127));
          }
        }
        symbolic::SymContext Ctx;
        Translator Xlat(Ctx);
        EXPECT_EQ(Xlat.in(Shift).isValid(), Defined)
            << Mask << ',' << K << ',' << Flags;
      }
    }
  }
  IR.CreateRet(F->getArg(0));
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, ExactMaskedFieldShiftsRejectEveryLiveDiscardedBit) {
  llvm::LLVMContext C;
  llvm::Module M("overlapping_mask_shifts", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  auto *F = llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
  llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
  for (bool UseXor : {false, true})
    for (bool Signed : {false, true})
      for (unsigned Mask : {0x14u, 0x15u, 0x16u, 0x54u, 0x94u}) {
        const auto Make = [&] {
          auto *L = IR.CreateAnd(F->getArg(0), IR.getInt8(0x34));
          auto *R = IR.CreateAnd(F->getArg(1), IR.getInt8(Mask));
          auto *Joined = UseXor ? IR.CreateXor(L, R) : IR.CreateOr(L, R);
          if (!Signed)
            return IR.CreateLShr(Joined, IR.getInt8(2), "", true);
          auto *Left = IR.CreateShl(Joined, IR.getInt8(1), "", true, false);
          return IR.CreateAShr(Left, IR.getInt8(3), "", true);
        };
        auto *Root = IR.CreateXor(Make(), Make());
        bool Defined = true;
        for (unsigned X = 0; X < 256; ++X)
          for (unsigned Y = 0; Y < 256; ++Y) {
            const auto L = X & 0x34, R = Y & Mask;
            const auto V = UseXor ? L ^ R : L | R;
            Defined &= !(V & 3) && (!Signed || V < 128);
          }
        auto Result = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Result.has_value(), Defined) << UseXor << Signed << Mask;
        if (Result)
          EXPECT_TRUE(Result->isZero());
      }
  IR.CreateRet(IR.getInt8(0));
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, LogicalShiftBoundsMatchDefinedByteAdditions) {
  llvm::LLVMContext C;
  llvm::Module M("shifted_add_domains", C);
  auto *I8 = llvm::Type::getInt8Ty(C);
  for (unsigned Shift : {0u, 1u, 4u, 7u, 8u})
    for (unsigned Mask : {1u, 0x7fu, 0x80u, 0xffu})
      for (unsigned Flags : {1u, 2u, 3u})
        for (bool Exact : {false, true}) {
          SCOPED_TRACE(::testing::Message()
                       << Shift << "," << Mask << "," << Flags << "," << Exact);
          auto *F = llvm::Function::Create(
              llvm::FunctionType::get(I8, {I8, I8}, false),
              llvm::Function::ExternalLinkage, "f", &M);
          llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
          auto make = [&] {
            auto *L = IR.CreateLShr(F->getArg(0), IR.getInt8(Shift), "", Exact);
            auto *R = IR.CreateAnd(F->getArg(1), IR.getInt8(Mask));
            return IR.CreateAdd(L, R, "", Flags & 1, Flags & 2);
          };
          auto *Root = IR.CreateXor(make(), make());
          IR.CreateRet(Root);
          bool Defined = Shift < 8;
          auto Signed = [](unsigned V) { return int(V) - (V < 128 ? 0 : 256); };
          for (unsigned X = 0; X < 256 && Defined; ++X) {
            if (Exact && (X & ((1u << Shift) - 1))) {
              Defined = false;
              break;
            }
            for (unsigned Y = 0; Y < 256 && Defined; ++Y) {
              unsigned L = X >> Shift, R = Y & Mask;
              int Sum = Signed(L) + Signed(R);
              Defined = (!(Flags & 1) || L + R < 256) &&
                        (!(Flags & 2) || (Sum >= -128 && Sum <= 127));
            }
          }
          auto Result = SymSimplifyPass::constantValueOf(Root);
          EXPECT_EQ(Result.has_value(), Defined);
          if (Result)
            EXPECT_TRUE(Result->isZero());
        }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, NestedMaskedBoundsPreserveHiddenPoisonAndWideDomains) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u}) {
    for (bool Poisoned : {false, true}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Poisoned);
      llvm::LLVMContext C;
      llvm::Module M("nested_mask_bounds", C);
      auto *Ty = llvm::IntegerType::get(C, Width);
      auto *F =
          llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty}, false),
                                 llvm::Function::ExternalLinkage, "f", &M);
      llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
      auto make = [&] {
        llvm::Value *X = F->getArg(0);
        if (Poisoned)
          X = IR.CreateNSWAdd(X, llvm::ConstantInt::get(Ty, 1));
        auto mask = [&](unsigned Value) {
          return IR.CreateAnd(X, llvm::ConstantInt::get(Ty, Value));
        };
        auto *Inner = IR.CreateAdd(mask(0x35), mask(0x46), "", true, true);
        return IR.CreateAdd(Inner, mask(3), "", true, true);
      };
      auto *Root = IR.CreateXor(make(), make());
      IR.CreateRet(Root);
      auto Result = SymSimplifyPass::constantValueOf(Root);
      EXPECT_EQ(Result.has_value(), !Poisoned) << printFunction(*F);
      if (Result)
        EXPECT_TRUE(Result->isZero());
      EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    }
  }
}

TEST(SymSimplifyGuard, ExactRightShiftsCanOnlyDiscardInsertedZeros) {
  llvm::LLVMContext C;
  llvm::Module M("exact_shift_chain", C);
  auto *Ty = llvm::IntegerType::get(C, 8);
  auto *F = llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", M);
  llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
  auto *X = F->getArg(0);
  for (unsigned Padding : {2u, 5u, 7u}) {
    for (unsigned First : {1u, 3u}) {
      for (unsigned Second : {1u, 2u, 4u}) {
        for (bool Arithmetic : {false, true}) {
          auto *Left = IR.CreateShl(X, Padding);
          auto *Middle = Arithmetic ? IR.CreateAShr(Left, First, "", true)
                                    : IR.CreateLShr(Left, First, "", true);
          auto *Last = Arithmetic ? IR.CreateLShr(Middle, Second, "", true)
                                  : IR.CreateAShr(Middle, Second, "", true);
          symbolic::SymContext Ctx;
          Translator Xlat(Ctx);
          EXPECT_EQ(Xlat.in(Last).isValid(), First + Second <= Padding)
              << Padding << ',' << First << ',' << Second << ',' << Arithmetic;
        }
      }
    }
  }
  auto *Flagged = IR.CreateShl(X, 5, "", /*HasNUW=*/false, /*HasNSW=*/true);
  auto *Last = IR.CreateLShr(Flagged, 4, "", true);
  symbolic::SymContext Ctx;
  Translator Xlat(Ctx);
  EXPECT_FALSE(Xlat.in(Last));
  IR.CreateRet(X);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SignedShiftBoundsRespectOverflowAndExactness) {
  llvm::LLVMContext C;
  llvm::Module M("shift_bounds", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (unsigned Shift : {1u, 3u, 7u}) {
    for (int Offset : {-114, -64, 1, 64, 114}) {
      for (bool Exact : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Shift << ',' << Offset << ',' << Exact);
        auto *F =
            llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
        llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
        auto Sum = [&] {
          auto *Shifted =
              IR.CreateAShr(F->getArg(0), IR.getInt8(Shift), "", Exact);
          return IR.CreateNSWAdd(Shifted, IR.getInt8(Offset));
        };
        auto *Root = IR.CreateXor(Sum(), Sum());
        IR.CreateRet(Root);
        bool Defined = true;
        for (unsigned X = 0; X < 256; ++X) {
          llvm::APInt Word(8, X);
          const int Result = Word.ashr(Shift).getSExtValue() + Offset;
          Defined &= (!Exact || Word.countr_zero() >= Shift) &&
                     Result >= -128 && Result <= 127;
        }
        auto Value = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Value.has_value(), Defined) << printFunction(*F);
        if (Value)
          EXPECT_TRUE(Value->isZero());
      }
    }
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, MaskedMultiplyAdmissionMatchesExhaustiveByteDomains) {
  llvm::LLVMContext C;
  llvm::Module M("masked_mul_domains", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (unsigned A : {1u, 6u, 15u, 0x7fu, 0x80u, 0x93u, 0xffu})
    for (unsigned B : {1u, 6u, 15u, 0x80u, 0xffu})
      for (unsigned Flags : {1u, 2u, 3u}) {
        SCOPED_TRACE(::testing::Message() << A << ',' << B << ',' << Flags);
        auto *F =
            llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
        llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
        auto make = [&] {
          return IR.CreateMul(IR.CreateAnd(F->getArg(0), IR.getInt8(A)),
                              IR.CreateAnd(F->getArg(1), IR.getInt8(B)), "",
                              Flags & 1, Flags & 2);
        };
        auto *Root = IR.CreateXor(make(), make());
        IR.CreateRet(Root);
        bool Defined = true;
        for (unsigned X = 0; X < 256; ++X)
          for (unsigned Y = 0; Y < 256; ++Y) {
            const unsigned L = X & A, R = Y & B;
            const int SL = L < 128 ? int(L) : int(L) - 256;
            const int SR = R < 128 ? int(R) : int(R) - 256;
            Defined &= (!(Flags & 1) || L * R < 256) &&
                       (!(Flags & 2) || (SL * SR >= -128 && SL * SR <= 127));
          }
        auto Result = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Result.has_value(), Defined) << printFunction(*F);
        if (Result)
          EXPECT_TRUE(Result->isZero());
      }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SubtractionProvesEveryRequestedNoWrapFlag) {
  llvm::LLVMContext C;
  llvm::Module M("subtraction_bounds", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (unsigned Flags : {1u, 2u, 3u}) {
    for (auto [LBase, LMask, RBase, RMask] : {std::array{32u, 7u, 0u, 15u},
                                              {0u, 7u, 0u, 15u},
                                              {128u, 7u, 127u, 0u},
                                              {127u, 0u, 128u, 7u},
                                              {192u, 7u, 192u, 3u},
                                              {64u, 3u, 32u, 15u}}) {
      auto *F =
          llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                 llvm::Function::ExternalLinkage, "f", &M);
      llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
      auto difference = [&] {
        auto word = [&](unsigned Arg, unsigned Mask, unsigned Base) {
          return IR.CreateOr(IR.CreateAnd(F->getArg(Arg), IR.getInt8(Mask)),
                             IR.getInt8(Base));
        };
        return IR.CreateSub(word(0, LMask, LBase), word(1, RMask, RBase), "",
                            Flags & 1, Flags & 2);
      };
      auto *Root = IR.CreateXor(difference(), difference());
      IR.CreateRet(Root);
      bool Defined = true;
      for (unsigned X = 0; X < 256; ++X)
        for (unsigned Y = 0; Y < 256; ++Y) {
          const unsigned L = LBase | (X & LMask), R = RBase | (Y & RMask);
          const int D =
              int(L) - (L >= 128 ? 256 : 0) - int(R) + (R >= 128 ? 256 : 0);
          Defined &= (!(Flags & 1) || L >= R) &&
                     (!(Flags & 2) || (D >= -128 && D <= 127));
        }
      const auto Result = SymSimplifyPass::constantValueOf(Root);
      EXPECT_EQ(Result.has_value(), Defined) << printFunction(*F);
      if (Result)
        EXPECT_TRUE(Result->isZero());
    }
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, MaskedMultiplyPreservesPoisonAndBoundedAdmission) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u, 512u, 513u})
    for (unsigned Mode : {0u, 1u, 2u, 3u}) {
      SCOPED_TRACE(::testing::Message() << Width << ':' << Mode);
      llvm::LLVMContext C;
      llvm::Module M("masked_mul_bounds", C);
      auto *Ty = llvm::IntegerType::get(C, Width);
      auto *F =
          llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                 llvm::Function::ExternalLinkage, "f", &M);
      llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
      auto make = [&] {
        llvm::Value *X = F->getArg(0);
        if (Mode == 1)
          X = IR.CreateNSWAdd(X, llvm::ConstantInt::get(Ty, 1));
        auto mask = [&](llvm::Value *V, unsigned Bits) {
          return IR.CreateAnd(V, llvm::ConstantInt::get(Ty, Bits));
        };
        llvm::Value *L = mask(X, 3);
        if (Mode == 2)
          for (unsigned I = 0; I < 32; ++I)
            L = IR.CreateAdd(L, mask(X, 1));
        else
          L = IR.CreateAdd(L, mask(X, 3));
        auto *Product = IR.CreateMul(L, mask(F->getArg(1), 7), "", true, true);
        if (Mode == 3)
          llvm::cast<llvm::Instruction>(Product)->setMetadata(
              llvm::LLVMContext::MD_range,
              llvm::MDNode::get(C, {llvm::ConstantAsMetadata::get(
                                        llvm::ConstantInt::get(Ty, 0)),
                                    llvm::ConstantAsMetadata::get(
                                        llvm::ConstantInt::get(Ty, 1))}));
        return Product;
      };
      auto *Root = IR.CreateXor(make(), make());
      IR.CreateRet(Root);
      auto Result = SymSimplifyPass::constantValueOf(Root);
      EXPECT_EQ(Result.has_value(), Mode == 0 && Width <= 512);
      if (Result)
        EXPECT_TRUE(Result->isZero());
      // Range metadata on mul is deliberately malformed; admission must
      // refuse it before the symbolic result could erase that annotation.
      if (Mode != 3)
        EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    }
}

TEST(SymSimplifyGuard, ScaledNarrowSignedWordsRequireProvenFlags) {
  for (unsigned Mode = 0; Mode < 7; ++Mode) {
    SCOPED_TRACE(Mode);
    llvm::LLVMContext C;
    llvm::Module M("narrow_signed_product", C);
    auto *Ty = llvm::Type::getInt8Ty(C);
    auto *F = llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty}, false),
                                     llvm::Function::ExternalLinkage, "f", &M);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
    auto make = [&] {
      auto *Left =
          B.CreateShl(F->getArg(0), B.getInt8(4), "", false, Mode == 4);
      auto *Part = B.CreateAShr(Left, B.getInt8(Mode == 1 ? 5 : 4), "", true);
      auto *Product =
          B.CreateMul(Part, B.getInt8(Mode == 2 ? 17 : 8), "", Mode == 5, true);
      return B.CreateAdd(Product, B.getInt8(Mode == 3 ? 76 : 3), "", Mode == 6,
                         true);
    };
    auto *Root = B.CreateXor(make(), make());
    B.CreateRet(Root);
    // At i8 the signed nibble is [-8, 7]. Each rejected variant has an
    // input violating exactness, the left shift, or a no-wrap condition.
    auto Result = SymSimplifyPass::constantValueOf(Root);
    EXPECT_EQ(Result.has_value(), Mode == 0) << printFunction(*F);
    if (Result)
      EXPECT_TRUE(Result->isZero());
    EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  }
}

TEST(SymSimplifyGuard, SignedFieldScaleOnlyFreesTheInsertedLowBits) {
  llvm::LLVMContext C;
  llvm::Module M("scaled_signed_field", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (unsigned Right : {1u, 2u, 4u, 5u}) {
    for (unsigned Offset : {1u, 3u, 7u, 8u}) {
      for (bool NoWrap : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Right << "," << Offset << "," << NoWrap);
        auto *F =
            llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
        llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
        auto *L = B.CreateShl(F->getArg(0), B.getInt8(4), "", NoWrap);
        auto *Field = B.CreateAShr(L, B.getInt8(Right), "", true);
        auto *Root = B.CreateSub(B.CreateDisjointOr(Field, B.getInt8(Offset)),
                                 B.CreateAdd(Field, B.getInt8(Offset)));
        B.CreateRet(Root);
        bool Defined = true;
        for (unsigned X = 0; X < 256; ++X) {
          llvm::APInt V(8, X);
          const auto Shifted = V.shl(4);
          Defined &= (!NoWrap || V.getActiveBits() <= 4) &&
                     Shifted.countr_zero() >= Right &&
                     (Shifted.ashr(Right).getZExtValue() & Offset) == 0;
        }
        const auto Result = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Result.has_value(), Defined);
        if (Result)
          EXPECT_TRUE(Result->isZero());
        EXPECT_FALSE(llvm::verifyFunction(*F, &llvm::errs()));
      }
    }
  }
}

TEST(SymSimplifyGuard, ExtendedIntegerBoundsPreserveEveryNoWrapCondition) {
  llvm::LLVMContext C;
  llvm::Module M("extended_range", C);
  const auto Byte = llvm::Type::getInt8Ty(C);
  auto *Type =
      llvm::FunctionType::get(Byte, {llvm::Type::getIntNTy(C, 4)}, false);
  for (const bool SignedField : {false, true})
    for (const bool SignedFlag : {false, true})
      for (const unsigned Offset : {1u, 112u, 120u, 127u, 128u, 241u, 255u}) {
        SCOPED_TRACE(::testing::Message()
                     << SignedField << '/' << SignedFlag << '/' << Offset);
        auto *F = llvm::Function::Create(Type, llvm::Function::ExternalLinkage,
                                         "extended_add", &M);
        llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
        auto *Field = SignedField ? B.CreateSExt(F->getArg(0), Byte)
                                  : B.CreateZExt(F->getArg(0), Byte);
        auto *Bias = B.getInt8(Offset);
        auto *Sum = B.CreateAdd(Field, Bias, "", !SignedFlag, SignedFlag);
        auto *Root = B.CreateSub(Sum, B.CreateAdd(Field, Bias));
        B.CreateRet(Root);
        bool Defined = true;
        for (unsigned I = 0; I < 16; ++I) {
          const llvm::APInt Narrow(4, I);
          const auto Value = SignedField ? Narrow.sext(8) : Narrow.zext(8);
          bool Overflow;
          (void)(SignedFlag ? Value.sadd_ov(Bias->getValue(), Overflow)
                            : Value.uadd_ov(Bias->getValue(), Overflow));
          Defined &= !Overflow;
        }
        const auto Value = SymSimplifyPass::constantValueOf(Root);
        ASSERT_EQ(Value.has_value(), Defined);
        if (Value)
          EXPECT_TRUE(Value->isZero());
        EXPECT_FALSE(llvm::verifyFunction(*F, &llvm::errs()));
      }
}

TEST(SymSimplifyGuard, ProductOffsetsRequireTheCombinedZeroSuffix) {
  llvm::LLVMContext C;
  llvm::Module M("product_low_bits", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (bool Dynamic : {false, true})
    for (unsigned Offset : {3u, 7u, 8u})
      for (bool NoWrap : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Dynamic << "," << Offset << "," << NoWrap);
        auto *F =
            llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
        llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
        auto *L = B.CreateShl(F->getArg(0), B.getInt8(4), "", NoWrap);
        auto *Field = B.CreateAShr(L, B.getInt8(2), "", true);
        llvm::Value *Scale = B.getInt8(6);
        if (Dynamic)
          Scale = B.CreateAdd(Scale, B.CreateMul(F->getArg(1), B.getInt8(8)));
        auto *Product = B.CreateMul(Field, Scale);
        auto *K = B.getInt8(Offset);
        auto *Root = B.CreateSub(B.CreateDisjointOr(Product, K),
                                 B.CreateAdd(Product, K));
        B.CreateRet(Root);
        bool Defined = true;
        for (unsigned X = 0; X != 256; ++X) {
          const llvm::APInt V(8, X);
          const auto SignedField = V.shl(4).ashr(2);
          for (unsigned Y = 0; Y != (Dynamic ? 256u : 1u); ++Y) {
            const auto Value = SignedField * (6 + 8 * Y);
            Defined &= (!NoWrap || V.getActiveBits() <= 4) &&
                       (Value & Offset).isZero();
          }
        }
        const auto Result = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Result.has_value(), Defined) << printFunction(*F);
        if (Result)
          EXPECT_TRUE(Result->isZero());
        EXPECT_FALSE(llvm::verifyFunction(*F, &llvm::errs()));
      }
}

TEST(SymSimplifyGuard, MaskedDisjointOrMatchesExhaustiveByteDomains) {
  llvm::LLVMContext C;
  llvm::Module M("masked_or_domains", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (unsigned A : {0u, 1u, 0x35u, 0x80u, 0xffu}) {
    for (unsigned B : {0u, 1u, 0x4au, 0x80u, 0xffu}) {
      for (bool Flagged : {false, true}) {
        SCOPED_TRACE(::testing::Message() << A << "," << B << "," << Flagged);
        auto *F =
            llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
        llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
        auto *L = IR.CreateAnd(F->getArg(0), IR.getInt8(A));
        auto *R = IR.CreateAnd(F->getArg(1), IR.getInt8(B));
        auto *Combined =
            Flagged ? IR.CreateDisjointOr(L, R) : IR.CreateOr(L, R);
        auto *Root = IR.CreateSub(Combined, IR.CreateAdd(L, R));
        IR.CreateRet(Root);
        bool DefinedAndEqual = true;
        for (unsigned X = 0; X != 256; ++X)
          for (unsigned Y = 0; Y != 256; ++Y) {
            const unsigned Left = X & A, Right = Y & B;
            DefinedAndEqual &= (Left | Right) == ((Left + Right) & 255);
          }
        auto Result = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Result.has_value(), DefinedAndEqual) << printFunction(*F);
        if (Result)
          EXPECT_TRUE(Result->isZero());
      }
    }
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, ScaledOffsetsKeepOverlappingBitsAndPoison) {
  llvm::LLVMContext C;
  llvm::Module M("scaled_offsets", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (bool Shift : {false, true}) {
    for (bool NoWrap : {false, true}) {
      for (unsigned Offset : {7u, 8u}) {
        SCOPED_TRACE(::testing::Message()
                     << Shift << "," << NoWrap << "," << Offset);
        auto *F =
            llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty}, false),
                                   llvm::Function::ExternalLinkage, "f", &M);
        llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
        auto high = [&] {
          return Shift ? B.CreateShl(F->getArg(0), B.getInt8(3), "", NoWrap)
                       : B.CreateMul(F->getArg(0), B.getInt8(24), "", NoWrap);
        };
        auto *K = B.getInt8(Offset);
        auto *Root =
            B.CreateSub(B.CreateDisjointOr(high(), K), B.CreateAdd(high(), K));
        B.CreateRet(Root);
        bool Defined = true;
        for (unsigned X = 0; X < 256; ++X) {
          const auto Scaled = X * (Shift ? 8 : 24);
          Defined &= !(Scaled & Offset) && (!NoWrap || Scaled <= 255);
        }
        const auto Result = SymSimplifyPass::constantValueOf(Root);
        EXPECT_EQ(Result.has_value(), Defined) << printFunction(*F);
        if (Result)
          EXPECT_TRUE(Result->isZero());
      }
    }
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, NestedOrAdmissionPreservesPoisonAndBounds) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u, 257u, 512u, 513u}) {
    for (unsigned Mode : {0u, 1u, 2u, 3u}) {
      SCOPED_TRACE(Width);
      SCOPED_TRACE(Mode);
      llvm::LLVMContext C;
      llvm::Module M("nested_or_bounds", C);
      auto *Ty = llvm::IntegerType::get(C, Width);
      auto *F =
          llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                                 llvm::Function::ExternalLinkage, "f", &M);
      llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
      auto make = [&] {
        llvm::Value *X = F->getArg(0);
        if (Mode == 1)
          X = IR.CreateNSWAdd(X, llvm::ConstantInt::get(Ty, 1));
        auto mask = [&](llvm::Value *V, unsigned Mask) {
          return IR.CreateAnd(V, llvm::ConstantInt::get(Ty, Mask));
        };
        llvm::Value *Low =
            IR.CreateAdd(mask(X, 0x35), mask(F->getArg(1), 0x46));
        if (Mode == 2)
          for (unsigned I = 0; I != 32; ++I)
            Low = IR.CreateAdd(Low, mask(X, 1));
        auto *High =
            IR.CreateAnd(X, llvm::ConstantInt::get(C, llvm::APInt::getOneBitSet(
                                                          Width, Width - 1)));
        if (Mode == 3)
          Low = IR.CreateOr(Low, High);
        return IR.CreateDisjointOr(Low, High);
      };
      auto *Root = IR.CreateXor(make(), make());
      IR.CreateRet(Root);
      auto Result = SymSimplifyPass::constantValueOf(Root);
      EXPECT_EQ(Result.has_value(), Mode == 0 && Width <= 512)
          << printFunction(*F);
      if (Result)
        EXPECT_TRUE(Result->isZero());
      EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    }
  }
}

TEST(SymSimplifyGuard, NestedOrAdmissionDoesNotIgnoreArithmeticCarries) {
  llvm::LLVMContext C;
  llvm::Module M("or_carries", C);
  auto *Ty = llvm::Type::getInt8Ty(C);
  for (unsigned Mask : {0x08u, 0x10u, 0x20u, 0x40u, 0x80u}) {
    auto *F =
        llvm::Function::Create(llvm::FunctionType::get(Ty, {Ty, Ty}, false),
                               llvm::Function::ExternalLinkage, "f", &M);
    llvm::IRBuilder<> IR(llvm::BasicBlock::Create(C, "entry", F));
    auto make = [&] {
      auto *Low =
          IR.CreateDisjointOr(IR.CreateAnd(F->getArg(0), IR.getInt8(0x10)),
                              IR.CreateAnd(F->getArg(1), IR.getInt8(0x20)));
      auto *Sum =
          IR.CreateAdd(Low, IR.CreateAnd(F->getArg(1), IR.getInt8(0x20)));
      return IR.CreateDisjointOr(Sum,
                                 IR.CreateAnd(F->getArg(0), IR.getInt8(Mask)));
    };
    auto *Root = IR.CreateXor(make(), make());
    IR.CreateRet(Root);
    bool Defined = true;
    for (unsigned X = 0; X != 256; ++X)
      for (unsigned Y = 0; Y != 256; ++Y) {
        const unsigned Sum = ((X & 0x10) | (Y & 0x20)) + (Y & 0x20);
        Defined &= !(Sum & (X & Mask));
      }
    auto Result = SymSimplifyPass::constantValueOf(Root);
    // Independent operands may prove fewer facts than their correlations.
    // Every admitted case must nevertheless be defined over every byte pair.
    if (Result) {
      EXPECT_TRUE(Defined);
      EXPECT_TRUE(Result->isZero());
    }
    if (Mask == 0x08 || Mask == 0x80)
      EXPECT_TRUE(Result.has_value()) << printFunction(*F);
    if (Mask == 0x10 || Mask == 0x40)
      EXPECT_FALSE(Result.has_value()) << printFunction(*F);
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// A same-sign comparison is poison when its operands do not have the same
// sign.  Comparisons are opaque to the ordinary expression rewrite, so this
// also pins the hidden-leaf path: standing one symbolic input in front of the
// select must not authorize reasoning across a boundary whose value is outside
// the engine's total algebra on some inputs.
TEST(SymSimplifyGuard, HiddenSameSignComparisonRejectsTheCandidate) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildCarrySaveWithLeft(
      M, "hidden_samesign", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *Cmp = llvm::cast<llvm::ICmpInst>(
            B.CreateICmpULT(X, llvm::ConstantInt::get(X->getType(), 0)));
        Cmp->setSameSign();
        llvm::Value *Wide = B.CreateZExt(Cmp, X->getType());
        llvm::Value *ChooseWide =
            B.CreateICmpSLT(X, llvm::ConstantInt::get(X->getType(), 0));
        return B.CreateSelect(ChooseWide, Wide, X);
      });

  EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// The symbolic algebra totalises division and remainder, while LLVM gives all
// four instructions a smaller domain.  Until that precondition is represented
// in the proof, none may authorize a production rewrite -- even when two
// identical operations make the shorter total-algebra form obvious.
TEST(SymSimplifyGuard,
     EligibilityRejectsDivisionAndRemainderUntilDefinednessIsModeled) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  struct {
    llvm::Instruction::BinaryOps Opcode;
    const char *Name;
  } Cases[] = {
      {llvm::Instruction::UDiv, "udiv_domain"},
      {llvm::Instruction::SDiv, "sdiv_domain"},
      {llvm::Instruction::URem, "urem_domain"},
      {llvm::Instruction::SRem, "srem_domain"},
  };

  for (const auto &Case : Cases) {
    llvm::Function *F =
        buildCarrySaveWithRepeatedBinaryLeft(M, Case.Name, Case.Opcode);
    const std::string Before = printFunction(*F);
    EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
    EXPECT_EQ(printFunction(*F), Before);
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// This is the production value-and-definedness table, expressed through the
// public pass rather than a private classifier.  Accepted rows either shorten
// or make a repeated safe value provably constant.  Rejected rows are compared
// byte for byte so standing an unsafe instruction in as an opaque value cannot
// accidentally count as success.
TEST(SymSimplifyGuard, EligibilityMatchesTheValueAndDefinednessMatrix) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto C32 = [](llvm::Value *X, uint64_t V) {
    return llvm::ConstantInt::get(X->getType(), V);
  };
  auto ExpectRewritten = [&](llvm::Function *F) {
    const std::string Before = printFunction(*F);
    EXPECT_GT(SymSimplifyPass::simplify(*F), 0u) << F->getName().str() << ":\n"
                                                 << printFunction(*F);
    EXPECT_NE(printFunction(*F), Before) << F->getName().str();
  };
  auto ExpectUnchanged = [&](llvm::Function *F) {
    const std::string Before = printFunction(*F);
    EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << F->getName().str() << ":\n"
                                                 << printFunction(*F);
    EXPECT_EQ(printFunction(*F), Before) << F->getName().str();
  };
  auto ExpectConstantZero = [&](llvm::Function *F) {
    auto *Ret =
        llvm::cast<llvm::ReturnInst>(F->getEntryBlock().getTerminator());
    auto *Root = llvm::cast<llvm::Instruction>(Ret->getReturnValue());
    std::optional<llvm::APInt> Value = SymSimplifyPass::constantValueOf(Root);
    ASSERT_TRUE(Value.has_value()) << F->getName().str();
    EXPECT_TRUE(Value->isZero()) << F->getName().str();
  };

  ExpectRewritten(buildCarrySaveAdd(M));
  ExpectConstantZero(buildCancellationWithRepeatedLeft(
      M, "plain_sub", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateSub(X, C32(X, 3));
      }));
  ExpectConstantZero(buildCancellationWithRepeatedLeft(
      M, "plain_or", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateOr(X, C32(X, 3));
      }));
  ExpectRewritten(buildCarrySaveWithRepeatedLeft(
      M, "plain_shl", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateShl(X, C32(X, 3));
      }));
  ExpectRewritten(buildCarrySaveWithRepeatedLeft(
      M, "plain_lshr", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateLShr(X, C32(X, 3));
      }));
  ExpectRewritten(buildCarrySaveWithRepeatedLeft(
      M, "plain_ashr", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateAShr(X, C32(X, 3));
      }));
  ExpectRewritten(buildCarrySaveWithRepeatedLeft(
      M, "plain_trunc", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I64 = llvm::Type::getInt64Ty(B.getContext());
        return B.CreateTrunc(B.CreateZExt(X, I64), X->getType());
      }));
  ExpectRewritten(buildCarrySaveWithRepeatedLeft(
      M, "plain_zext", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I16 = llvm::Type::getInt16Ty(B.getContext());
        return B.CreateZExt(B.CreateTrunc(X, I16), X->getType());
      }));
  ExpectRewritten(buildCarrySaveWithRepeatedLeft(
      M, "plain_sext", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I16 = llvm::Type::getInt16Ty(B.getContext());
        return B.CreateSExt(B.CreateTrunc(X, I16), X->getType());
      }));

  auto *I1 = llvm::Type::getInt1Ty(C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *CmpTy = llvm::FunctionType::get(I1, {I32}, /*isVarArg=*/false);
  auto *CmpF = llvm::Function::Create(CmpTy, llvm::Function::ExternalLinkage,
                                      "plain_icmp", &M);
  auto *CmpBB = llvm::BasicBlock::Create(C, "entry", CmpF);
  llvm::IRBuilder<> CmpBuilder(CmpBB);
  auto *PlainCmp = llvm::cast<llvm::ICmpInst>(
      CmpBuilder.CreateICmpEQ(CmpF->getArg(0), CmpF->getArg(0)));
  CmpBuilder.CreateRet(PlainCmp);
  std::optional<llvm::APInt> CmpValue =
      SymSimplifyPass::constantValueOf(PlainCmp);
  ASSERT_TRUE(CmpValue.has_value());
  EXPECT_TRUE(CmpValue->getBoolValue());

  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "add_nsw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateNSWAdd(X, C32(X, 1));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "add_nuw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateNUWAdd(X, C32(X, 1));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "sub_nsw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateNSWSub(X, C32(X, 1));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "sub_nuw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateNUWSub(X, C32(X, 1));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "mul_nsw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateNSWMul(X, C32(X, 3));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "mul_nuw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateNUWMul(X, C32(X, 3));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "shl_nsw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateShl(X, C32(X, 3), "", /*HasNUW=*/false,
                           /*HasNSW=*/true);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "shl_nuw", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateShl(X, C32(X, 3), "", /*HasNUW=*/true,
                           /*HasNSW=*/false);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "lshr_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateLShr(X, C32(X, 3), "", /*isExact=*/true);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "ashr_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateAShr(X, C32(X, 3), "", /*isExact=*/true);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "or_disjoint", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateDisjointOr(X, C32(X, 1));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "trunc_nsw", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I64 = llvm::Type::getInt64Ty(B.getContext());
        llvm::Value *Wide = B.CreateZExt(X, I64);
        return B.CreateTrunc(Wide, X->getType(), "", /*IsNUW=*/false,
                             /*IsNSW=*/true);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "trunc_nuw", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I64 = llvm::Type::getInt64Ty(B.getContext());
        llvm::Value *Wide = B.CreateSExt(X, I64);
        return B.CreateTrunc(Wide, X->getType(), "", /*IsNUW=*/true,
                             /*IsNSW=*/false);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "zext_nneg", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I16 = llvm::Type::getInt16Ty(B.getContext());
        llvm::Value *Narrow = B.CreateTrunc(X, I16);
        return B.CreateZExt(Narrow, X->getType(), "", /*IsNonNeg=*/true);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "icmp_samesign", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *Cmp = llvm::cast<llvm::ICmpInst>(B.CreateICmpSLT(X, C32(X, 0)));
        Cmp->setSameSign();
        return B.CreateZExt(Cmp, X->getType());
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "udiv_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateUDiv(X, C32(X, 3), "", /*isExact=*/true);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "sdiv_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateSDiv(X, C32(X, 3), "", /*isExact=*/true);
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedBinaryLeft(M, "shl_variable",
                                                       llvm::Instruction::Shl));
  ExpectUnchanged(buildCarrySaveWithRepeatedBinaryLeft(
      M, "lshr_variable", llvm::Instruction::LShr));
  ExpectUnchanged(buildCarrySaveWithRepeatedBinaryLeft(
      M, "ashr_variable", llvm::Instruction::AShr));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "shl_overshift", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateShl(X, C32(X, 32));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "lshr_overshift", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateLShr(X, C32(X, 32));
      }));
  ExpectUnchanged(buildCarrySaveWithRepeatedLeft(
      M, "ashr_overshift", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateAShr(X, C32(X, 32));
      }));
  ExpectUnchanged(buildCarrySaveWithLeft(
      M, "explicit_undef", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateXor(X, llvm::UndefValue::get(X->getType()));
      }));
  ExpectUnchanged(buildCarrySaveWithLeft(
      M, "explicit_poison", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateXor(X, llvm::PoisonValue::get(X->getType()));
      }));
  ExpectUnchanged(buildCarrySaveWithLeft(
      M, "explicit_freeze",
      [](llvm::IRBuilder<> &B, llvm::Value *X) { return B.CreateFreeze(X); }));

  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// Opaque boundaries do not end the definedness audit.  Every current
// poison-generating flag is exercised on a shared instruction whose shorter
// carry-save form would retain that instruction, so leaf preservation alone
// cannot make these assertions pass.  Select and PHI cases pin traversal
// through both data and control-flow-shaped boundaries.
TEST(SymSimplifyGuard,
     HiddenDefinednessBelowOpaqueBoundariesRejectsCandidates) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto C32 = [](llvm::Value *X, uint64_t V) {
    return llvm::ConstantInt::get(X->getType(), V);
  };
  auto ExpectSharedUnchanged =
      [&](llvm::StringRef Name,
          llvm::function_ref<llvm::Value *(llvm::IRBuilder<> &, llvm::Value *)>
              MakeLeft) {
        llvm::Function *F = buildCarrySaveWithLeft(M, Name, MakeLeft);
        const std::string Before = printFunction(*F);
        EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u)
            << F->getName().str() << ":\n"
            << printFunction(*F);
        EXPECT_EQ(printFunction(*F), Before) << F->getName().str();
      };

  ExpectSharedUnchanged("hidden_add_nsw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateNSWAdd(X, C32(X, 1));
                        });
  ExpectSharedUnchanged("hidden_add_nuw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateNUWAdd(X, C32(X, 1));
                        });
  ExpectSharedUnchanged("hidden_sub_nsw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateNSWSub(X, C32(X, 1));
                        });
  ExpectSharedUnchanged("hidden_sub_nuw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateNUWSub(X, C32(X, 1));
                        });
  ExpectSharedUnchanged("hidden_mul_nsw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateNSWMul(X, C32(X, 3));
                        });
  ExpectSharedUnchanged("hidden_mul_nuw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateNUWMul(X, C32(X, 3));
                        });
  ExpectSharedUnchanged("hidden_shl_nsw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateShl(X, C32(X, 3), "", /*HasNUW=*/false,
                                             /*HasNSW=*/true);
                        });
  ExpectSharedUnchanged("hidden_shl_nuw",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateShl(X, C32(X, 3), "", /*HasNUW=*/true,
                                             /*HasNSW=*/false);
                        });
  ExpectSharedUnchanged(
      "hidden_lshr_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateLShr(X, C32(X, 3), "", /*isExact=*/true);
      });
  ExpectSharedUnchanged(
      "hidden_ashr_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateAShr(X, C32(X, 3), "", /*isExact=*/true);
      });
  ExpectSharedUnchanged("hidden_or_disjoint",
                        [&](llvm::IRBuilder<> &B, llvm::Value *X) {
                          return B.CreateDisjointOr(X, C32(X, 1));
                        });
  ExpectSharedUnchanged(
      "hidden_trunc_nsw", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I64 = llvm::Type::getInt64Ty(B.getContext());
        return B.CreateTrunc(B.CreateZExt(X, I64), X->getType(), "",
                             /*IsNUW=*/false, /*IsNSW=*/true);
      });
  ExpectSharedUnchanged(
      "hidden_trunc_nuw", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I64 = llvm::Type::getInt64Ty(B.getContext());
        return B.CreateTrunc(B.CreateSExt(X, I64), X->getType(), "",
                             /*IsNUW=*/true, /*IsNSW=*/false);
      });
  ExpectSharedUnchanged(
      "hidden_zext_nneg", [](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *I16 = llvm::Type::getInt16Ty(B.getContext());
        return B.CreateZExt(B.CreateTrunc(X, I16), X->getType(), "",
                            /*IsNonNeg=*/true);
      });
  ExpectSharedUnchanged(
      "hidden_icmp_samesign", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        auto *Cmp = llvm::cast<llvm::ICmpInst>(B.CreateICmpSLT(X, C32(X, 0)));
        Cmp->setSameSign();
        return B.CreateZExt(Cmp, X->getType());
      });
  ExpectSharedUnchanged(
      "hidden_udiv_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateUDiv(X, C32(X, 3), "", /*isExact=*/true);
      });
  ExpectSharedUnchanged(
      "hidden_sdiv_exact", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateSDiv(X, C32(X, 3), "", /*isExact=*/true);
      });

  auto ExpectBoundaryUnchanged = [&](llvm::Function *F) {
    const std::string Before = printFunction(*F);
    EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << F->getName().str() << ":\n"
                                                 << printFunction(*F);
    EXPECT_EQ(printFunction(*F), Before) << F->getName().str();
  };
  ExpectBoundaryUnchanged(buildCarrySaveWithLeft(
      M, "hidden_select_divzero", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        llvm::Value *Unsafe = B.CreateUDiv(X, C32(X, 0));
        llvm::Value *Cond = B.CreateICmpEQ(X, C32(X, 0));
        return B.CreateSelect(Cond, Unsafe, X);
      }));
  ExpectBoundaryUnchanged(buildCarrySaveWithLeft(
      M, "hidden_select_freeze", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        llvm::Value *Frozen = B.CreateFreeze(X);
        llvm::Value *Cond = B.CreateICmpEQ(X, C32(X, 0));
        return B.CreateSelect(Cond, Frozen, X);
      }));
  ExpectBoundaryUnchanged(buildCarrySaveWithPhiLeft(
      M, "hidden_phi_overshift", [&](llvm::IRBuilder<> &B, llvm::Value *X) {
        return B.CreateShl(X, C32(X, 32));
      }));
  ExpectBoundaryUnchanged(buildCarrySaveWithPhiLeft(
      M, "hidden_phi_undef", [](llvm::IRBuilder<> &, llvm::Value *X) {
        return llvm::UndefValue::get(X->getType());
      }));
  ExpectBoundaryUnchanged(buildCarrySaveWithPhiLeft(
      M, "hidden_phi_poison", [](llvm::IRBuilder<> &, llvm::Value *X) {
        return llvm::PoisonValue::get(X->getType());
      }));

  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// The measured identity below does not depend on its middle input.  Replacing
// that input with an opaque load must not authorize erasing the instruction:
// opaque boundaries are part of the root's retained IR contract, independent
// of LLVM's generic dead-instruction classification.
TEST(SymSimplifyGuard, OpaqueLoadCannotBeErasedByARewrite) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(I32, {Ptr, I32, I32},
                                     /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "opaque_load", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *Address = B.CreateNSWAdd(B.CreatePtrToInt(F->getArg(0), I32),
                                        llvm::ConstantInt::get(I32, 8));
  llvm::Value *Hidden = B.CreateLoad(I32, B.CreateIntToPtr(Address, Ptr));
  llvm::Value *X = F->getArg(1);
  llvm::Value *Z = F->getArg(2);
  llvm::Value *Or = B.CreateOr(B.CreateOr(X, Hidden), Z);
  llvm::Value *And = B.CreateAnd(B.CreateAnd(X, Hidden), Z);
  llvm::Value *Cross =
      B.CreateAnd(B.CreateXor(X, Hidden), B.CreateXor(Hidden, Z));
  B.CreateRet(B.CreateSub(B.CreateSub(Or, And), Cross));

  const std::string Before = printFunction(*F);
  EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_EQ(printFunction(*F), Before);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// A call proven to return, not unwind and touch no memory is removable by
// generic DCE once it has no users.  That classification must not weaken this
// pass's stronger opaque-boundary contract: a semantic candidate that drops
// the call is declined before RAUW makes it dead.
TEST(SymSimplifyGuard, OpaqueReadNoneCallCannotBeErasedByARewrite) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *SourceTy = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *Source = llvm::Function::Create(
      SourceTy, llvm::Function::ExternalLinkage, "pure_source", &M);
  Source->setDoesNotAccessMemory();
  Source->setDoesNotThrow();
  Source->setWillReturn();

  auto *FT = llvm::FunctionType::get(I32, {I32, I32, I32}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "opaque_call", &M);
  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  auto *Hidden = B.CreateCall(Source, {F->getArg(0)});
  ASSERT_TRUE(Hidden->willReturn());
  ASSERT_FALSE(Hidden->mayHaveSideEffects());
  llvm::Value *X = F->getArg(1);
  llvm::Value *Z = F->getArg(2);
  llvm::Value *Or = B.CreateOr(B.CreateOr(X, Hidden), Z);
  llvm::Value *And = B.CreateAnd(B.CreateAnd(X, Hidden), Z);
  llvm::Value *Cross =
      B.CreateAnd(B.CreateXor(X, Hidden), B.CreateXor(Hidden, Z));
  B.CreateRet(B.CreateSub(B.CreateSub(Or, And), Cross));

  const std::string Before = printFunction(*F);
  EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_EQ(printFunction(*F), Before);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// Leaf retention is a rewrite condition, not a blanket memory barrier.  The
// carry-save spelling can still become one add because its shorter form reads
// the exact same load instruction.
TEST(SymSimplifyGuard, OpaqueLoadMayBeRetainedWhileArithmeticAroundItShrinks) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(I32, {Ptr, I32}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "retained_load", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *Hidden = B.CreateLoad(I32, F->getArg(0));
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Xor = B.CreateXor(Hidden, Y);
  llvm::Value *And = B.CreateAnd(Hidden, Y);
  llvm::Value *Two = B.CreateMul(And, llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateAdd(Xor, Two));
  const unsigned Before = instructionCount(*F);

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_LT(instructionCount(*F), Before);
  unsigned Loads = 0;
  for (const llvm::Instruction &I : llvm::instructions(*F))
    Loads += llvm::isa<llvm::LoadInst>(&I);
  EXPECT_EQ(Loads, 1u) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, OpaqueLoadDoesNotExposeItsPoisoningAddressArithmetic) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I64 = llvm::Type::getInt64Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(I64, {Ptr, I64}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "retained_address_load", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *Address = B.CreatePtrToInt(F->getArg(0), I64);
  Address = B.CreateNSWAdd(Address, llvm::ConstantInt::get(I64, 8));
  llvm::Value *Loaded = B.CreateLoad(I64, B.CreateIntToPtr(Address, Ptr));
  llvm::Value *X = F->getArg(1);
  llvm::Value *Xor = B.CreateXor(Loaded, X);
  llvm::Value *And = B.CreateAnd(Loaded, X);
  llvm::Value *Two = B.CreateShl(And, llvm::ConstantInt::get(I64, 1));
  B.CreateRet(B.CreateAdd(Xor, Two));

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  unsigned Loads = 0;
  for (const llvm::Instruction &I : llvm::instructions(*F)) {
    Loads += llvm::isa<llvm::LoadInst>(&I);
    EXPECT_NE(I.getOpcode(), llvm::Instruction::Xor) << printFunction(*F);
    EXPECT_NE(I.getOpcode(), llvm::Instruction::And) << printFunction(*F);
    EXPECT_NE(I.getOpcode(), llvm::Instruction::Shl) << printFunction(*F);
  }
  EXPECT_EQ(Loads, 1u) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// Rebuilding integer arithmetic must not duplicate, merge, move, or weaken
// memory accesses. In particular the second read below observes a store that
// the first read precedes, even though both use the same computed address.
TEST(SymSimplifyGuard, OpaqueLoadsRetainIdentityOrderAndAccessSemantics) {
  for (unsigned Width : {32u, 64u}) {
    for (unsigned Mode = 0; Mode != 4; ++Mode) {
      SCOPED_TRACE("width=" + std::to_string(Width) +
                   ", mode=" + std::to_string(Mode));
      llvm::LLVMContext C;
      llvm::Module M("m", C);
      auto *Word = llvm::IntegerType::get(C, Width);
      auto *Ptr = llvm::PointerType::get(C, 0);
      auto *FT = llvm::FunctionType::get(Word, {Ptr, Word}, false);
      auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                       "ordered_loads", &M);
      auto *BB = llvm::BasicBlock::Create(C, "entry", F);
      llvm::IRBuilder<> B(BB);
      llvm::Value *Address = B.CreatePtrToInt(F->getArg(0), Word);
      Address = B.CreateNSWAdd(Address, llvm::ConstantInt::get(Word, 8));
      Address = B.CreateIntToPtr(Address, Ptr);
      auto *First = B.CreateLoad(Word, Address);
      auto *Store = B.CreateStore(F->getArg(1), Address, true);
      auto *Second = B.CreateLoad(Word, Address);
      auto *Hint =
          llvm::MDNode::get(C, llvm::ConstantAsMetadata::get(B.getInt32(1)));
      const bool Volatile = Mode == 1 || Mode == 3;
      const llvm::AtomicOrdering Ordering =
          Mode == 2   ? llvm::AtomicOrdering::Acquire
          : Mode == 3 ? llvm::AtomicOrdering::SequentiallyConsistent
                      : llvm::AtomicOrdering::NotAtomic;
      for (llvm::LoadInst *Load : {First, Second}) {
        Load->setVolatile(Volatile);
        Load->setAlignment(llvm::Align(Width / 8));
        Load->setMetadata(llvm::LLVMContext::MD_nontemporal, Hint);
        if (Ordering != llvm::AtomicOrdering::NotAtomic)
          Load->setAtomic(Ordering, llvm::SyncScope::SingleThread);
      }
      llvm::Value *Xor = B.CreateXor(First, Second);
      llvm::Value *And = B.CreateAnd(First, Second);
      llvm::Value *Carry = B.CreateShl(And, llvm::ConstantInt::get(Word, 1));
      auto *Return = B.CreateRet(B.CreateAdd(Xor, Carry));
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

      ASSERT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
      std::vector<llvm::Instruction *> Memory;
      for (llvm::Instruction &I : llvm::instructions(*F))
        if (llvm::isa<llvm::LoadInst, llvm::StoreInst>(I))
          Memory.push_back(&I);
      ASSERT_EQ(Memory,
                (std::vector<llvm::Instruction *>{First, Store, Second}))
          << printFunction(*F);
      for (llvm::LoadInst *Load : {First, Second}) {
        EXPECT_EQ(Load->getParent(), BB);
        EXPECT_EQ(Load->getPointerOperand(), Address);
        EXPECT_EQ(Load->isVolatile(), Volatile);
        EXPECT_EQ(Load->getOrdering(), Ordering);
        EXPECT_EQ(Load->getAlign(), llvm::Align(Width / 8));
        EXPECT_EQ(Load->getMetadata(llvm::LLVMContext::MD_nontemporal), Hint);
        if (Load->isAtomic())
          EXPECT_EQ(Load->getSyncScopeID(), llvm::SyncScope::SingleThread);
      }
      auto *Sum =
          llvm::dyn_cast<llvm::BinaryOperator>(Return->getReturnValue());
      ASSERT_NE(Sum, nullptr) << printFunction(*F);
      ASSERT_EQ(Sum->getOpcode(), llvm::Instruction::Add);
      EXPECT_TRUE(
          (Sum->getOperand(0) == First && Sum->getOperand(1) == Second) ||
          (Sum->getOperand(0) == Second && Sum->getOperand(1) == First));
      EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    }
  }
}

// Undef, poison, and freeze in a load address belong to the preserved access,
// rather than to the integer expression being rebuilt. These deliberately
// non-executable cases verify that simplifying the result keeps that exact
// access and its original definedness conditions in the IR.
TEST(SymSimplifyGuard, OpaqueLoadPreservesUndefPoisonAndFrozenAddresses) {
  for (unsigned Width : {32u, 64u}) {
    for (unsigned Mode = 0; Mode != 3; ++Mode) {
      SCOPED_TRACE("width=" + std::to_string(Width) +
                   ", mode=" + std::to_string(Mode));
      llvm::LLVMContext C;
      llvm::Module M("m", C);
      auto *Word = llvm::IntegerType::get(C, Width);
      auto *Ptr = llvm::PointerType::get(C, 0);
      auto *FT = llvm::FunctionType::get(Word, {Ptr, Word}, false);
      auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                       "retained_address", &M);
      auto *BB = llvm::BasicBlock::Create(C, "entry", F);
      llvm::IRBuilder<> B(BB);
      llvm::Value *Address = llvm::UndefValue::get(Ptr);
      if (Mode != 0)
        Address = llvm::PoisonValue::get(Ptr);
      if (Mode == 2) {
        Address = B.CreateNSWAdd(B.CreatePtrToInt(F->getArg(0), Word),
                                 llvm::ConstantInt::get(Word, 8));
        Address = B.CreateFreeze(B.CreateIntToPtr(Address, Ptr));
      }
      auto *Loaded = B.CreateLoad(Word, Address);
      llvm::Value *Y = F->getArg(1);
      llvm::Value *Xor = B.CreateXor(Loaded, Y);
      llvm::Value *And = B.CreateAnd(Loaded, Y);
      llvm::Value *Carry = B.CreateShl(And, llvm::ConstantInt::get(Word, 1));
      auto *Return = B.CreateRet(B.CreateAdd(Xor, Carry));

      ASSERT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
      std::vector<llvm::LoadInst *> Loads;
      for (llvm::Instruction &I : llvm::instructions(*F))
        if (auto *Load = llvm::dyn_cast<llvm::LoadInst>(&I))
          Loads.push_back(Load);
      ASSERT_EQ(Loads, (std::vector<llvm::LoadInst *>{Loaded}));
      EXPECT_EQ(Loaded->getPointerOperand(), Address);
      auto *Sum =
          llvm::dyn_cast<llvm::BinaryOperator>(Return->getReturnValue());
      ASSERT_NE(Sum, nullptr) << printFunction(*F);
      ASSERT_EQ(Sum->getOpcode(), llvm::Instruction::Add);
      EXPECT_TRUE((Sum->getOperand(0) == Loaded && Sum->getOperand(1) == Y) ||
                  (Sum->getOperand(0) == Y && Sum->getOperand(1) == Loaded));
      EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    }
  }
}

// The opaque-address boundary must not bypass annotations on the loaded
// value itself. A range violation yields poison, so the total bitvector
// simplifier must continue to decline the entire candidate.
TEST(SymSimplifyGuard, OpaqueLoadStillChecksItsOwnPoisonGeneratingMetadata) {
  for (unsigned Width : {32u, 64u}) {
    SCOPED_TRACE(Width);
    llvm::LLVMContext C;
    llvm::Module M("m", C);
    auto *Word = llvm::IntegerType::get(C, Width);
    auto *Ptr = llvm::PointerType::get(C, 0);
    auto *FT = llvm::FunctionType::get(Word, {Ptr, Word}, false);
    auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                     "annotated_load", &M);
    auto *BB = llvm::BasicBlock::Create(C, "entry", F);
    llvm::IRBuilder<> B(BB);
    auto *Loaded = B.CreateLoad(Word, F->getArg(0));
    Loaded->setMetadata(
        llvm::LLVMContext::MD_range,
        llvm::MDNode::get(
            C,
            {llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(Word, 0)),
             llvm::ConstantAsMetadata::get(llvm::ConstantInt::get(Word, 16))}));
    ASSERT_TRUE(Loaded->hasPoisonGeneratingAnnotations());
    llvm::Value *Y = F->getArg(1);
    llvm::Value *Xor = B.CreateXor(Loaded, Y);
    llvm::Value *And = B.CreateAnd(Loaded, Y);
    llvm::Value *Carry = B.CreateShl(And, llvm::ConstantInt::get(Word, 1));
    B.CreateRet(B.CreateAdd(Xor, Carry));

    const std::string Before = printFunction(*F);
    EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
    EXPECT_EQ(printFunction(*F), Before);
    EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  }
}

//===----------------------------------------------------------------------===//
// Proof-gated synthesis
//===----------------------------------------------------------------------===//

/// Two different IR spellings of the same logical shift are added together.
/// Their sum has the shorter spelling `2 * (x lshr 4)`.
llvm::Function *buildSynthesisShiftDouble(llvm::Module &M,
                                          llvm::StringRef Name) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);
  F->getArg(0)->setName("x");

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Direct = B.CreateLShr(X, llvm::ConstantInt::get(I32, 4));
  llvm::Value *ByTwo = B.CreateLShr(X, llvm::ConstantInt::get(I32, 2));
  llvm::Value *Nested = B.CreateLShr(ByTwo, llvm::ConstantInt::get(I32, 2));
  B.CreateRet(B.CreateAdd(Direct, Nested));
  return F;
}

/// A one-word equality indicator written without comparisons.  It is zero at
/// every input except p Needle.  With a cost-one synthesis grammar the sampled
/// zero candidate is therefore deterministic, and the built-in solver must
/// reject it with the concrete missing input rather than authorizing a rewrite.
llvm::Function *buildSparseEqualityIndicator(llvm::Module &M, uint32_t Needle) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "sparse_indicator", &M);
  F->getArg(0)->setName("x");

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *DifferenceForNegation =
      B.CreateXor(F->getArg(0), llvm::ConstantInt::get(I32, Needle));
  llvm::Value *DifferenceForOr =
      B.CreateXor(F->getArg(0), llvm::ConstantInt::get(I32, Needle));
  llvm::Value *Negated =
      B.CreateSub(llvm::ConstantInt::get(I32, 0), DifferenceForNegation);
  llvm::Value *HasHighBit = B.CreateLShr(B.CreateOr(DifferenceForOr, Negated),
                                         llvm::ConstantInt::get(I32, 31));
  B.CreateRet(B.CreateXor(HasHighBit, llvm::ConstantInt::get(I32, 1)));
  return F;
}

/// Two independent synthesis roots in deterministic instruction order.  The
/// volatile stores are opaque users, so neither root is absorbed into a larger
/// translatable tree and both produce their own proof disposition.
llvm::Function *buildTwoSynthesisShiftRoots(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(llvm::Type::getVoidTy(C), {I32, I32},
                                     /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "two_synthesis_roots", &M);
  F->getArg(0)->setName("x");
  F->getArg(1)->setName("y");

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  auto BuildRoot = [&](llvm::Value *Input, llvm::StringRef Name) {
    llvm::Value *Direct = B.CreateLShr(Input, llvm::ConstantInt::get(I32, 4));
    llvm::Value *ByTwo = B.CreateLShr(Input, llvm::ConstantInt::get(I32, 2));
    llvm::Value *Nested = B.CreateLShr(ByTwo, llvm::ConstantInt::get(I32, 2));
    llvm::Value *Root = B.CreateAdd(Direct, Nested);
    llvm::AllocaInst *Slot = B.CreateAlloca(I32, nullptr, Name);
    B.CreateStore(Root, Slot, /*isVolatile=*/true);
  };
  BuildRoot(F->getArg(0), "x.root");
  BuildRoot(F->getArg(1), "y.root");
  B.CreateRetVoid();
  return F;
}

SymSimplifyOptions synthesisOptions() {
  SymSimplifyOptions Opts;
  // Exercise candidate search and proof even when the input also admits an
  // exact local MBA derivation.
  Opts.MBA.MaxWork = 0;
  Opts.EnableSynthesis = true;
  Opts.Synthesis.UseStochasticFallback = false;
  return Opts;
}

void expectDoubledShift(const llvm::Function &F) {
  unsigned Adds = 0;
  unsigned MultipliesByTwo = 0;
  unsigned LogicalShiftsByFour = 0;
  for (const llvm::Instruction &I : llvm::instructions(F)) {
    Adds += I.getOpcode() == llvm::Instruction::Add;
    if (I.getOpcode() == llvm::Instruction::Mul)
      for (const llvm::Value *Op : I.operand_values())
        if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Op))
          MultipliesByTwo += CI->equalsInt(2);
    if (I.getOpcode() == llvm::Instruction::LShr)
      if (const auto *Amount =
              llvm::dyn_cast<llvm::ConstantInt>(I.getOperand(1)))
        LogicalShiftsByFour += Amount->equalsInt(4);
  }
  EXPECT_EQ(Adds, 0u) << printFunction(F);
  EXPECT_EQ(MultipliesByTwo, 1u) << printFunction(F);
  EXPECT_EQ(LogicalShiftsByFour, 1u) << printFunction(F);
}

TEST(SymSimplifyGuard, ShiftDerivationPrecedesSynthesis) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSynthesisShiftDouble(M, "derived_shift");
  SymSimplifyOptions Opts;
  Opts.EnableSynthesis = true;

  const auto Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 1u);
  EXPECT_EQ(Result.SearchWork, 0u);
  EXPECT_EQ(Result.ProofWork.Queries, 0u);
  expectDoubledShift(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SynthesisEquivalent) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSynthesisShiftDouble(M, "synthesis_equivalent");
  SymSimplifyOptions Opts = synthesisOptions();

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 1u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::Rewritten);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Equivalent);
  EXPECT_GT(Result.SearchWork, 0u);
  EXPECT_EQ(Result.ProofWork.Queries, 1u);
  EXPECT_FALSE(Result.Counterexample.has_value());
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  expectDoubledShift(*F);
}

TEST(SymSimplifyGuard, SemanticAffineSynthesisAcrossBlocksAndAtCallArguments) {
  for (bool AtCall : {false, true}) {
    SCOPED_TRACE(AtCall);
    llvm::LLVMContext C;
    llvm::Module M("semantic_affine", C);
    auto *I32 = llvm::Type::getInt32Ty(C);
    auto *FT = llvm::FunctionType::get(I32, {I32, I32, I32}, false);
    auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                     "affine", M);
    for (llvm::Argument &A : F->args())
      A.addAttr(llvm::Attribute::NoUndef);
    auto *Entry = llvm::BasicBlock::Create(C, "entry", F);
    auto *Use = llvm::BasicBlock::Create(C, "use", F);
    llvm::IRBuilder<> B(Entry);
    llvm::Value *X = F->getArg(0), *Y = F->getArg(1), *Z = F->getArg(2);
    llvm::Value *Direct = B.CreateLShr(X, B.getInt32(4));
    llvm::Value *Half = B.CreateLShr(X, B.getInt32(2));
    B.CreateBr(Use);
    B.SetInsertPoint(Use);
    llvm::Value *Nested = B.CreateLShr(Half, B.getInt32(2));
    llvm::Value *Sum = B.CreateAdd(B.CreateMul(X, B.getInt32(182)),
                                   B.CreateMul(Y, B.getInt32(73)));
    Sum = B.CreateAdd(Sum, B.CreateMul(Z, B.getInt32(211)));
    Sum = B.CreateAdd(Sum, B.CreateSub(Direct, Nested));
    if (AtCall) {
      auto Sink = M.getOrInsertFunction(
          "observable_sink", llvm::FunctionType::get(I32, {I32}, false));
      B.CreateRet(B.CreateCall(Sink, {Sum}));
    } else {
      B.CreateRet(Sum);
    }
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    SymSimplifyOptions Opts = synthesisOptions();
    Opts.Synthesis.MaxCost = 32;
    Opts.Synthesis.MaxConstants = 0;
    Opts.Synthesis.MaxWork = 20000;
    const auto Result = SymSimplifyPass::simplifyWithResult(*F, Opts);
    EXPECT_GT(Result.Rewrites, 0u) << printFunction(*F);
    EXPECT_EQ(Result.Proof, solver::ProofStatus::Equivalent);
    EXPECT_GT(Result.ProofWork.Queries, 0u);
    EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    unsigned Shifts = 0, Calls = 0;
    for (const llvm::Instruction &I : llvm::instructions(*F)) {
      Shifts += I.getOpcode() == llvm::Instruction::LShr;
      Calls += llvm::isa<llvm::CallInst>(I);
    }
    EXPECT_EQ(Shifts, 0u) << printFunction(*F);
    EXPECT_EQ(Calls, unsigned(AtCall));
  }
}

TEST(SymSimplifyGuard,
     SemanticQuadraticSynthesisAcrossBlocksAndAtCallArguments) {
  for (bool AtCall : {false, true}) {
    SCOPED_TRACE(AtCall);
    llvm::LLVMContext C;
    llvm::Module M("semantic_quadratic", C);
    auto *I32 = llvm::Type::getInt32Ty(C);
    auto *FT = llvm::FunctionType::get(I32, {I32, I32, I32}, false);
    auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                     "quadratic", M);
    for (llvm::Argument &A : F->args())
      A.addAttr(llvm::Attribute::NoUndef);
    auto *Entry = llvm::BasicBlock::Create(C, "entry", F);
    auto *Use = llvm::BasicBlock::Create(C, "use", F);
    llvm::IRBuilder<> B(Entry);
    llvm::Value *X = F->getArg(0), *Y = F->getArg(1), *Z = F->getArg(2);
    llvm::Value *Direct = B.CreateLShr(X, B.getInt32(4));
    llvm::Value *Half = B.CreateLShr(X, B.getInt32(2));
    B.CreateBr(Use);
    B.SetInsertPoint(Use);
    llvm::Value *Nested = B.CreateLShr(Half, B.getInt32(2));
    llvm::Value *Sum =
        B.CreateAdd(B.CreateMul(B.CreateMul(X, X), B.getInt32(11)),
                    B.CreateMul(B.CreateMul(X, Y), B.getInt32(73)));
    Sum = B.CreateAdd(Sum, B.CreateMul(Z, B.getInt32(211)));
    Sum = B.CreateAdd(Sum, B.CreateSub(Direct, Nested));
    if (AtCall) {
      auto Sink = M.getOrInsertFunction(
          "observable_sink", llvm::FunctionType::get(I32, {I32}, false));
      B.CreateRet(B.CreateCall(Sink, {Sum}));
    } else {
      B.CreateRet(Sum);
    }
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    SymSimplifyOptions Opts = synthesisOptions();
    Opts.Synthesis = symbolic::SynthOptions::sourceView();
    Opts.SynthesisSolver = solver::SolverOptions::sourceView();
    Opts.Synthesis.MaxConstants = 0;
    Opts.Synthesis.MaxWork = 20000;
    const auto Result = SymSimplifyPass::simplifyWithResult(*F, Opts);
    EXPECT_GT(Result.Rewrites, 0u) << printFunction(*F);
    EXPECT_EQ(Result.Proof, solver::ProofStatus::Equivalent);
    EXPECT_GT(Result.ProofWork.Queries, 0u);
    EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    unsigned Shifts = 0, Calls = 0;
    for (const llvm::Instruction &I : llvm::instructions(*F)) {
      Shifts += I.getOpcode() == llvm::Instruction::LShr;
      Calls += llvm::isa<llvm::CallInst>(I);
    }
    EXPECT_EQ(Shifts, 0u) << printFunction(*F);
    EXPECT_EQ(Calls, unsigned(AtCall));
  }
}

TEST(SymSimplifyGuard, SynthesisDifferentLeavesIRUnchanged) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSynthesisShiftDouble(M, "synthesis_different");
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Provider = ProofProvider::Callback;
  Opts.ProofCallback = [](symbolic::SymContext &, symbolic::SymRef,
                          symbolic::SymRef) {
    return symbolic::SynthVerification::Different;
  };

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 0u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::Counterexample);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Different);
  EXPECT_GT(Result.SearchWork, 0u);
  EXPECT_GT(Result.ProofWork.Queries, 0u);
  EXPECT_FALSE(Result.Counterexample.has_value());
  EXPECT_EQ(printFunction(*F), Before);
}

TEST(SymSimplifyGuard, SynthesisUnknownLeavesIRUnchanged) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSynthesisShiftDouble(M, "synthesis_unknown");
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Provider = ProofProvider::Callback;
  Opts.ProofCallback = [](symbolic::SymContext &, symbolic::SymRef,
                          symbolic::SymRef) {
    return symbolic::SynthVerification::Unknown;
  };

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 0u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::ProofIncomplete);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Unknown);
  EXPECT_GT(Result.SearchWork, 0u);
  EXPECT_EQ(Result.ProofWork.Queries, 1u);
  EXPECT_FALSE(Result.Counterexample.has_value());
  EXPECT_EQ(printFunction(*F), Before);
}

TEST(SymSimplifyGuard, SynthesisProofBudgetOverrideLeavesIRUnchanged) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *F = llvm::Function::Create(
      llvm::FunctionType::get(I32, {I32, I32, I32}, false),
      llvm::Function::ExternalLinkage, "synthesis_proof_budget", M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  auto *X = F->getArg(0);
  auto *Direct = B.CreateLShr(X, B.getInt32(4));
  auto *Nested = B.CreateLShr(B.CreateLShr(X, B.getInt32(2)), B.getInt32(2));
  auto *Sum = B.CreateAdd(B.CreateMul(X, B.getInt32(182)),
                          B.CreateMul(F->getArg(1), B.getInt32(73)));
  Sum = B.CreateAdd(Sum, B.CreateMul(F->getArg(2), B.getInt32(211)));
  B.CreateRet(B.CreateAdd(Sum, B.CreateSub(Direct, Nested)));
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Options = synthesisOptions();
  Options.Synthesis = symbolic::SynthOptions::sourceView();
  Options.SynthesisSolver = solver::SolverOptions::sourceView();
  Options.SynthesisSolver->Blast.MaxWidth = 8;
  const auto Result = SymSimplifyPass::simplifyWithResult(*F, Options);
  EXPECT_EQ(Result.Rewrites, 0u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::ProofIncomplete);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Unknown);
  EXPECT_EQ(Result.ProofWork.Queries, 1u);
  EXPECT_EQ(printFunction(*F), Before);
}

TEST(SymSimplifyGuard, SynthesisDisabledProviderLeavesIRUnchanged) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSynthesisShiftDouble(M, "synthesis_disabled");
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Provider = ProofProvider::Disabled;

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 0u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::ProofIncomplete);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Unknown);
  EXPECT_GT(Result.SearchWork, 0u);
  EXPECT_EQ(Result.ProofWork.Queries, 0u);
  EXPECT_EQ(Result.ProofWork.Conflicts, 0u);
  EXPECT_EQ(Result.ProofWork.Propagations, 0u);
  EXPECT_EQ(Result.ProofWork.WatchVisits, 0u);
  EXPECT_FALSE(Result.Counterexample.has_value());
  EXPECT_EQ(printFunction(*F), Before);
}

TEST(SymSimplifyGuard, SynthesisEmptyCallbackLeavesIRUnchanged) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSynthesisShiftDouble(M, "synthesis_empty_callback");
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Provider = ProofProvider::Callback;

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 0u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::ProofIncomplete);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Unknown);
  EXPECT_EQ(Result.ProofWork.Queries, 0u);
  EXPECT_EQ(printFunction(*F), Before);
}

TEST(SymSimplifyGuard, SynthesisSearchBudgetLeavesIRUnchanged) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSynthesisShiftDouble(M, "synthesis_budget");
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Synthesis.MaxWork = 1;

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 0u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::SearchBudgetExhausted);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::NotRun);
  EXPECT_EQ(Result.SearchWork, 1u);
  EXPECT_EQ(Result.ProofWork.Queries, 0u);
  EXPECT_FALSE(Result.Counterexample.has_value());
  EXPECT_EQ(printFunction(*F), Before);
}

TEST(SymSimplifyGuard, SynthesisCounterexampleIsCanonical) {
  constexpr uint32_t Needle = 0x13579bdfu;
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildSparseEqualityIndicator(M, Needle);
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Synthesis.MaxCost = 1;

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  ASSERT_EQ(Result.Rewrites, 0u);
  ASSERT_EQ(Result.Outcome, SymSimplifyOutcome::Counterexample);
  ASSERT_EQ(Result.Proof, solver::ProofStatus::Different);
  ASSERT_EQ(Result.ProofWork.Queries, 1u);
  ASSERT_TRUE(Result.Counterexample.has_value());
  ASSERT_EQ(Result.Counterexample->Candidate, "0");
  ASSERT_EQ(Result.Counterexample->Variables.size(), 1u);
  EXPECT_EQ(Result.Counterexample->Variables[0].Id, 0u);
  EXPECT_EQ(Result.Counterexample->Variables[0].Name, "x");
  EXPECT_EQ(Result.Counterexample->Variables[0].Width, 32u);
  EXPECT_EQ(Result.Counterexample->Variables[0].HexValue, "0x13579bdf");
  EXPECT_EQ(Result.Counterexample->toJson(),
            "{\"candidate\":\"0\",\"variables\":[{\"id\":0,\"name\":\"x\","
            "\"width\":32,\"value\":\"0x13579bdf\"}]}");
  EXPECT_EQ(printFunction(*F), Before);
}

TEST(SymSimplifyGuard, AnonymousNamesRespectCurrentValueSymbolsButNotLabels) {
  llvm::LLVMContext C;
  llvm::Module M("anonymous_inputs", C);
  auto *F = buildSparseEqualityIndicator(M, 0x13579bdfu);
  F->getArg(0)->setName("");
  F->getEntryBlock().setName("nd$2");
  llvm::IRBuilder<> B(F->getEntryBlock().getTerminator());
  auto *First = B.CreateAlloca(B.getInt32Ty(), nullptr, "nd$0");
  B.CreateAlloca(B.getInt32Ty(), nullptr, "nd$1");
  for (const char *Expected : {"nd$2", "nd$0"}) {
    const auto Before = printFunction(*F);
    const auto Result =
        SymSimplifyPass::simplifyWithResult(*F, synthesisOptions());
    ASSERT_EQ(Result.Outcome, SymSimplifyOutcome::Counterexample);
    ASSERT_TRUE(Result.Counterexample);
    ASSERT_EQ(Result.Counterexample->Variables.size(), 1u);
    EXPECT_EQ(Result.Counterexample->Variables[0].Name, Expected);
    EXPECT_EQ(Result.Counterexample->Variables[0].HexValue, "0x13579bdf");
    EXPECT_EQ(printFunction(*F), Before);
    // Function-owned lookup must observe renaming without a stale snapshot.
    First->setName("renamed_slot");
  }
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, AnonymousNamesWorkWhenLLVMDiscardsValueNames) {
  llvm::LLVMContext C;
  C.setDiscardValueNames(true);
  llvm::Module M("discarded_names", C);
  auto *F = buildSparseEqualityIndicator(M, 0x13579bdfu);
  ASSERT_EQ(F->getValueSymbolTable(), nullptr);
  const auto Before = printFunction(*F);
  const auto Result =
      SymSimplifyPass::simplifyWithResult(*F, synthesisOptions());
  ASSERT_EQ(Result.Outcome, SymSimplifyOutcome::Counterexample);
  ASSERT_TRUE(Result.Counterexample);
  ASSERT_EQ(Result.Counterexample->Variables.size(), 1u);
  EXPECT_EQ(Result.Counterexample->Variables[0].Name, "nd$0");
  EXPECT_EQ(Result.Counterexample->Variables[0].HexValue, "0x13579bdf");
  EXPECT_EQ(printFunction(*F), Before);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard,
     SynthesisMultipleRootsLaterEquivalentHasCoherentDisposition) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildTwoSynthesisShiftRoots(M);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Provider = ProofProvider::Callback;
  unsigned DifferentCalls = 0;
  unsigned EquivalentCalls = 0;
  Opts.ProofCallback = [&](symbolic::SymContext &Ctx, symbolic::SymRef Original,
                           symbolic::SymRef) {
    const std::string Text = Ctx.toString(Original);
    if (Text.find("x") != std::string::npos) {
      ++DifferentCalls;
      return symbolic::SynthVerification::Different;
    }
    if (Text.find("y") != std::string::npos) {
      ++EquivalentCalls;
      return symbolic::SynthVerification::Equivalent;
    }
    ADD_FAILURE() << "unexpected synthesis root: " << Text;
    return symbolic::SynthVerification::Unknown;
  };

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 1u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::Rewritten);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Equivalent);
  EXPECT_FALSE(Result.Counterexample.has_value());
  EXPECT_GT(DifferentCalls, 0u);
  EXPECT_GT(EquivalentCalls, 0u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SynthesisMultipleRootsFinalUnknownHasNoCounterexample) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildTwoSynthesisShiftRoots(M);
  SymSimplifyOptions Opts = synthesisOptions();
  Opts.Provider = ProofProvider::Callback;
  unsigned DifferentCalls = 0;
  unsigned UnknownCalls = 0;
  Opts.ProofCallback = [&](symbolic::SymContext &Ctx, symbolic::SymRef Original,
                           symbolic::SymRef) {
    const std::string Text = Ctx.toString(Original);
    if (Text.find("x") != std::string::npos) {
      ++DifferentCalls;
      return symbolic::SynthVerification::Different;
    }
    if (Text.find("y") != std::string::npos) {
      ++UnknownCalls;
      return symbolic::SynthVerification::Unknown;
    }
    ADD_FAILURE() << "unexpected synthesis root: " << Text;
    return symbolic::SynthVerification::Unknown;
  };

  SymSimplifyResult Result = SymSimplifyPass::simplifyWithResult(*F, Opts);

  EXPECT_EQ(Result.Rewrites, 0u);
  EXPECT_EQ(Result.Outcome, SymSimplifyOutcome::ProofIncomplete);
  EXPECT_EQ(Result.Proof, solver::ProofStatus::Unknown);
  EXPECT_FALSE(Result.Counterexample.has_value());
  EXPECT_GT(DifferentCalls, 0u);
  EXPECT_GT(UnknownCalls, 0u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

//===----------------------------------------------------------------------===//
// Observable semantic convergence
//===----------------------------------------------------------------------===//

TEST(SymSimplifyGuard, ConvergenceContinuesPastFourChangedRounds) {
  const std::vector<std::string> States = {"A", "B", "C", "D", "E", "F", "G"};
  auto Run = [&] {
    size_t Next = 0;
    std::string Current = "initial";
    return driveSemanticConvergence(
        /*MaxRounds=*/0,
        [&] {
          ConvergenceRound Round;
          if (Next < States.size()) {
            Current = States[Next];
            Round.Changed = true;
            Round.StructuralHash = static_cast<uint64_t>(++Next);
            Round.Semantic.Rewrites = 1;
            Round.Semantic.SearchWork = 2;
            Round.Semantic.ProofWork.Queries = 3;
            return Round;
          }
          ++Next;
          Round.StructuralHash = 7;
          return Round;
        },
        [&] { return Current; });
  };

  FunctionOptimizationResult Result = Run();
  FunctionOptimizationResult Repeated = Run();

  EXPECT_TRUE(Result.Changed);
  EXPECT_EQ(Result.Stop, OptimizationStopReason::Stable);
  EXPECT_EQ(Result.Rounds, 8u);
  EXPECT_EQ(Result.SemanticRewrites, 7u);
  EXPECT_EQ(Result.SearchWork, 14u);
  EXPECT_EQ(Result.ProofWork.Queries, 21u);
  EXPECT_EQ(Repeated.Changed, Result.Changed);
  EXPECT_EQ(Repeated.SemanticRewrites, Result.SemanticRewrites);
  EXPECT_EQ(Repeated.SearchWork, Result.SearchWork);
  EXPECT_EQ(Repeated.ProofWork.Queries, Result.ProofWork.Queries);
  EXPECT_EQ(Repeated.ProofWork.Conflicts, Result.ProofWork.Conflicts);
  EXPECT_EQ(Repeated.ProofWork.Propagations, Result.ProofWork.Propagations);
  EXPECT_EQ(Repeated.ProofWork.WatchVisits, Result.ProofWork.WatchVisits);
  EXPECT_EQ(Repeated.Rounds, Result.Rounds);
  EXPECT_EQ(Repeated.Stop, Result.Stop);
}

TEST(SymSimplifyGuard, ConvergenceFiniteRoundBudgetIsObservable) {
  unsigned Calls = 0;
  std::string Current;
  FunctionOptimizationResult Result = driveSemanticConvergence(
      /*MaxRounds=*/1,
      [&] {
        Current = std::to_string(++Calls);
        return ConvergenceRound{/*Changed=*/true, SymSimplifyResult(), Calls};
      },
      [&] { return Current; });

  EXPECT_TRUE(Result.Changed);
  EXPECT_EQ(Result.Stop, OptimizationStopReason::BudgetExhausted);
  EXPECT_EQ(Result.Rounds, 1u);
  EXPECT_EQ(Calls, 1u);
}

TEST(SymSimplifyGuard, ConvergenceDetectsABACycleAtZeroBasedRoundTwo) {
  const std::vector<std::string> States = {"A", "B", "A"};
  const uint64_t Hashes[] = {11, 22, 11};
  size_t Next = 0;
  std::string Current = "initial";
  FunctionOptimizationResult Result = driveSemanticConvergence(
      /*MaxRounds=*/0,
      [&] {
        if (Next >= States.size()) {
          ADD_FAILURE() << "cycle was not detected within the fixture";
          return ConvergenceRound();
        }
        Current = States[Next];
        return ConvergenceRound{/*Changed=*/true, SymSimplifyResult(),
                                Hashes[Next++]};
      },
      [&] { return Current; });

  // The driver cannot observe the caller's initial structural hash.  Its
  // checkpoint is the first changed state, so A -> B -> A is detected on the
  // third RunRound call: zero-based state index two, three reported rounds.
  EXPECT_TRUE(Result.Changed);
  EXPECT_EQ(Result.Stop, OptimizationStopReason::CycleDetected);
  EXPECT_EQ(Result.Rounds, 3u);
}

TEST(SymSimplifyGuard, ConvergenceHashCollisionRequiresExactSnapshot) {
  const std::vector<std::string> States = {"A", "B"};
  size_t Next = 0;
  std::string Current = "initial";
  FunctionOptimizationResult Result = driveSemanticConvergence(
      /*MaxRounds=*/0,
      [&] {
        ConvergenceRound Round;
        Round.StructuralHash = 42;
        if (Next < States.size()) {
          Current = States[Next++];
          Round.Changed = true;
        }
        return Round;
      },
      [&] { return Current; });

  EXPECT_TRUE(Result.Changed);
  EXPECT_EQ(Result.Stop, OptimizationStopReason::Stable);
  EXPECT_EQ(Result.Rounds, 3u);
}

TEST(SymSimplifyGuard, ConvergenceSaturatesDistinctTelemetryCounters) {
  constexpr uint64_t Max = std::numeric_limits<uint64_t>::max();
  unsigned Calls = 0;
  std::string Current;
  FunctionOptimizationResult Result = driveSemanticConvergence(
      /*MaxRounds=*/2,
      [&] {
        Current = std::to_string(++Calls);
        ConvergenceRound Round;
        Round.Changed = true;
        Round.StructuralHash = Calls;
        const uint64_t Amount = Calls == 1 ? Max - 2 : 10;
        Round.Semantic.Rewrites = Amount;
        Round.Semantic.SearchWork = Amount;
        Round.Semantic.ProofWork.Queries = Amount;
        Round.Semantic.ProofWork.Conflicts = Amount;
        Round.Semantic.ProofWork.Propagations = Amount;
        Round.Semantic.ProofWork.WatchVisits = Amount;
        return Round;
      },
      [&] { return Current; });

  EXPECT_EQ(Result.Stop, OptimizationStopReason::BudgetExhausted);
  EXPECT_EQ(Result.SemanticRewrites, Max);
  EXPECT_EQ(Result.SearchWork, Max);
  EXPECT_EQ(Result.ProofWork.Queries, Max);
  EXPECT_EQ(Result.ProofWork.Conflicts, Max);
  EXPECT_EQ(Result.ProofWork.Propagations, Max);
  EXPECT_EQ(Result.ProofWork.WatchVisits, Max);
}

TEST(SymSimplifyGuard, ConvergenceProofIncompleteDoesNotAbortThePipeline) {
  FunctionOptimizationResult Result = driveSemanticConvergence(
      /*MaxRounds=*/1,
      [] {
        ConvergenceRound Round;
        Round.Changed = true;
        Round.StructuralHash = 1;
        Round.Semantic.Outcome = SymSimplifyOutcome::ProofIncomplete;
        Round.Semantic.Proof = solver::ProofStatus::Unknown;
        return Round;
      },
      [] { return std::string("proof-incomplete"); });

  EXPECT_EQ(Result.Stop, OptimizationStopReason::BudgetExhausted);
  EXPECT_EQ(Result.Rounds, 1u);
}

TEST(SymSimplifyGuard, ConvergenceAggregatesStopSeverityExactly) {
  OptimizationResult Module;
  auto Merge = [&](OptimizationStopReason Stop) {
    FunctionOptimizationResult Function;
    Function.Stop = Stop;
    mergeFunctionOptimizationResult(Module, Function);
  };

  Merge(OptimizationStopReason::CycleDetected);
  EXPECT_EQ(Module.Stop, OptimizationStopReason::CycleDetected);
  Merge(OptimizationStopReason::Stable);
  EXPECT_EQ(Module.Stop, OptimizationStopReason::CycleDetected);
  Merge(OptimizationStopReason::VerificationFailed);
  EXPECT_EQ(Module.Stop, OptimizationStopReason::VerificationFailed);
  Merge(OptimizationStopReason::BudgetExhausted);
  EXPECT_EQ(Module.Stop, OptimizationStopReason::VerificationFailed);
  Merge(OptimizationStopReason::InputInvalid);

  EXPECT_EQ(Module.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_EQ(Module.FunctionsVisited, 5u);
}

TEST(SymSimplifyGuard, ConvergenceAggregatesTwoFunctionsExactly) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);

  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *Stable =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, "stable", &M);
  auto *BB = llvm::BasicBlock::Create(C, "entry", Stable);
  llvm::IRBuilder<> B(BB);
  B.CreateRet(Stable->getArg(0));
  buildCarrySaveAdd(M);

  OptimizationResult Result = Pipeline::optimizeModule(
      M, /*Conservative=*/false, Pipeline::OptStrength::Deep,
      /*MaxRounds=*/1);

  EXPECT_TRUE(Result.Changed);
  EXPECT_EQ(Result.Stop, OptimizationStopReason::BudgetExhausted);
  EXPECT_EQ(Result.FunctionsVisited, 2u);
  EXPECT_EQ(Result.Rounds, 1u);
  EXPECT_EQ(Result.SemanticRewrites, 1u);
  EXPECT_EQ(Result.SearchWork, 0u);
  EXPECT_EQ(Result.ProofWork.Queries, 0u);
  EXPECT_EQ(Result.ProofWork.Conflicts, 0u);
  EXPECT_EQ(Result.ProofWork.Propagations, 0u);
  EXPECT_EQ(Result.ProofWork.WatchVisits, 0u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

//===----------------------------------------------------------------------===//
// Transactional module optimization and LLVM default pipelines
//===----------------------------------------------------------------------===//

TEST(SymSimplifyGuard,
     SourceProfilesKeepSymbolicWorkExplicitAndPreserveValues) {
  using Level = SourceViewOptions::LLVMOptimization;
  for (const auto Profile : {Level::Basic, Level::O0, Level::O1, Level::O2,
                             Level::O3, Level::Custom}) {
    for (bool Symbolic : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Profile));
      SCOPED_TRACE(Symbolic);
      llvm::LLVMContext C;
      llvm::Module M("source_options", C);
      buildTwiceOrLessXor(M);
      SourceViewOptions Options;
      Options.LLVM = Profile;
      Options.Symbolic = Symbolic;
      Options.Passes = 0;
      const auto Result =
          Pipeline::optimizeOrPromoteModule(M, nullptr, Options);
      EXPECT_NE(Result.Stop, OptimizationStopReason::InputInvalid);
      EXPECT_NE(Result.Stop, OptimizationStopReason::VerificationFailed);
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      if (Symbolic) {
        EXPECT_GT(Result.Rounds, 0u);
        EXPECT_GT(Result.SemanticRewrites, 0u);
      } else {
        EXPECT_EQ(Result.Rounds, 0u);
        EXPECT_EQ(Result.SemanticRewrites, 0u);
        EXPECT_EQ(Result.SearchWork, 0u);
        EXPECT_EQ(Result.ProofWork.Queries, 0u);
      }
      auto *F = M.getFunction("f");
      ASSERT_NE(F, nullptr);
      // Evaluate the resulting IR with LLVM's independent constant evaluator,
      // including unsigned wrap and the sign boundary. Neither display shape
      // nor the optimizer's claimed equivalence is the oracle.
      for (uint32_t X :
           {0u, 1u, 7u, 0x7fffffffu, 0x80000000u, 0xfffffffeu, 0xffffffffu})
        for (uint32_t Y :
             {0u, 1u, 7u, 0x7fffffffu, 0x80000000u, 0xfffffffeu, 0xffffffffu}) {
          std::map<const llvm::Value *, llvm::Constant *> Values;
          Values[F->getArg(0)] =
              llvm::ConstantInt::get(llvm::Type::getInt32Ty(C), X);
          Values[F->getArg(1)] =
              llvm::ConstantInt::get(llvm::Type::getInt32Ty(C), Y);
          for (const auto &I : llvm::instructions(F)) {
            llvm::SmallVector<llvm::Constant *> Operands;
            for (const auto &Use : I.operands()) {
              auto *Value = llvm::dyn_cast<llvm::Constant>(Use.get());
              if (!Value)
                Value = Values[Use.get()];
              ASSERT_NE(Value, nullptr);
              Operands.push_back(Value);
            }
            if (llvm::isa<llvm::ReturnInst>(I)) {
              ASSERT_EQ(Operands.size(), 1u);
              auto *Result = llvm::dyn_cast<llvm::ConstantInt>(Operands[0]);
              ASSERT_NE(Result, nullptr);
              EXPECT_EQ(Result->getZExtValue(), static_cast<uint32_t>(X + Y));
            } else {
              Values[&I] = llvm::ConstantFoldInstOperands(&I, Operands,
                                                          M.getDataLayout());
              ASSERT_NE(Values[&I], nullptr) << printFunction(*F);
            }
          }
        }
    }
  }
}

TEST(SymSimplifyGuard, SourceDefaultRunsO2WithoutSymbolicWork) {
  llvm::LLVMContext C;
  llvm::Module M("source_default", C);
  buildCarrySaveAdd(M);
  auto *Helper = llvm::Function::Create(
      llvm::FunctionType::get(llvm::Type::getVoidTy(C), false),
      llvm::Function::InternalLinkage, "unused_helper", &M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", Helper));
  B.CreateRetVoid();
  SourceViewOptions Basic;
  Basic.LLVM = SourceViewOptions::LLVMOptimization::Basic;
  const auto Cleanup = Pipeline::optimizeOrPromoteModule(M, nullptr, Basic);
  ASSERT_NE(Cleanup.Stop, OptimizationStopReason::InputInvalid);
  ASSERT_NE(Cleanup.Stop, OptimizationStopReason::VerificationFailed);
  ASSERT_NE(M.getFunction("unused_helper"), nullptr);

  // The default must run the module pipeline, not only scalar cleanup. Its
  // global DCE removes the unused helper without opting into symbolic work.
  const auto Result = Pipeline::optimizeOrPromoteModule(M);
  EXPECT_NE(Result.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_NE(Result.Stop, OptimizationStopReason::VerificationFailed);
  EXPECT_EQ(M.getFunction("unused_helper"), nullptr);
  EXPECT_NE(M.getFunction("f"), nullptr);
  EXPECT_EQ(Result.Rounds, 0u);
  EXPECT_EQ(Result.SemanticRewrites, 0u);
  EXPECT_EQ(Result.SearchWork, 0u);
  EXPECT_EQ(Result.ProofWork.Queries, 0u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SourceSymbolicToggleEnablesBoundedSemanticSearch) {
  using Level = SourceViewOptions::LLVMOptimization;
  for (const auto Profile : {Level::Basic, Level::O0, Level::O1, Level::O2,
                             Level::O3, Level::Custom}) {
    for (bool Symbolic : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Profile));
      SCOPED_TRACE(Symbolic);
      llvm::LLVMContext C;
      llvm::Module M("source_synthesis", C);
      auto *I32 = llvm::Type::getInt32Ty(C);
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(I32, {I32}, false),
          llvm::Function::ExternalLinkage, "nonlinear", M);
      F->getArg(0)->addAttr(llvm::Attribute::NoUndef);
      llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
      B.CreateRet(
          B.CreateMul(F->getArg(0), B.CreateAdd(F->getArg(0), B.getInt32(1))));
      SourceViewOptions Options;
      Options.LLVM = Profile;
      Options.Symbolic = Symbolic;
      Options.Passes = 0;
      const auto Result =
          Pipeline::optimizeOrPromoteModule(M, nullptr, Options);
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      EXPECT_NE(Result.Stop, OptimizationStopReason::InputInvalid);
      EXPECT_NE(Result.Stop, OptimizationStopReason::VerificationFailed);
      // A nonlinear expression has no affine answer. Work here demonstrates
      // that the real source request reaches bounded semantic search, even
      // when the selected LLVM cleanup profile leaves it unchanged.
      if (Symbolic)
        EXPECT_GT(Result.SearchWork, 0u);
      else
        EXPECT_EQ(Result.SearchWork, 0u);
      EXPECT_LE(Result.SearchWork,
                Result.Rounds * symbolic::SynthOptions::sourceView().MaxWork);
      EXPECT_EQ(Result.SemanticRewrites, 0u);
    }
  }
}

TEST(SymSimplifyGuard, DeepDefaultO2InlinesAndEliminatesInternalHelper) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *Constant = new llvm::GlobalVariable(
      M, I32, /*isConstant=*/true, llvm::GlobalValue::InternalLinkage,
      llvm::ConstantInt::get(I32, 40), "foldable_constant");

  auto *HelperTy = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *Helper = llvm::Function::Create(
      HelperTy, llvm::Function::InternalLinkage, "called_once", &M);
  llvm::IRBuilder<> HelperBuilder(llvm::BasicBlock::Create(C, "entry", Helper));
  llvm::Value *Loaded = HelperBuilder.CreateLoad(I32, Constant);
  HelperBuilder.CreateRet(HelperBuilder.CreateAdd(Loaded, Helper->getArg(0)));

  auto *EntryTy = llvm::FunctionType::get(I32, /*isVarArg=*/false);
  auto *Entry = llvm::Function::Create(EntryTy, llvm::Function::ExternalLinkage,
                                       "entry", &M);
  llvm::IRBuilder<> EntryBuilder(llvm::BasicBlock::Create(C, "entry", Entry));
  EntryBuilder.CreateRet(
      EntryBuilder.CreateCall(Helper, {llvm::ConstantInt::get(I32, 2)}));

  Pipeline::OptimizationOptions Options;
  Options.Strength = Pipeline::OptStrength::Deep;
  Options.LLVMLevel = llvm::OptimizationLevel::O2;
  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_TRUE(Result.Changed);
  EXPECT_NE(Result.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_NE(Result.Stop, OptimizationStopReason::VerificationFailed);
  EXPECT_EQ(M.getFunction("called_once"), nullptr);
  EXPECT_EQ(M.getNamedGlobal("foldable_constant"), nullptr);
  llvm::Function *OptimizedEntry = M.getFunction("entry");
  ASSERT_NE(OptimizedEntry, nullptr);
  auto *Return = llvm::dyn_cast<llvm::ReturnInst>(
      OptimizedEntry->getEntryBlock().getTerminator());
  ASSERT_NE(Return, nullptr);
  auto *Value = llvm::dyn_cast<llvm::ConstantInt>(Return->getReturnValue());
  ASSERT_NE(Value, nullptr) << printFunction(*OptimizedEntry);
  EXPECT_EQ(Value->getZExtValue(), 42u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, DeepPreservesDebugLocationAndExceptionMetadata) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  M.addModuleFlag(llvm::Module::Warning, "Debug Info Version",
                  llvm::DEBUG_METADATA_VERSION);

  llvm::DIBuilder Debug(M);
  llvm::DIFile *File = Debug.createFile("lifted.c", "/neverd/tests");
  llvm::DICompileUnit *Unit = Debug.createCompileUnit(
      llvm::DISourceLanguageName(llvm::dwarf::DW_LANG_C), File, "NeverD",
      /*isOptimized=*/true, /*Flags=*/"", /*RuntimeVersion=*/0);
  llvm::DISubroutineType *DebugType =
      Debug.createSubroutineType(Debug.getOrCreateTypeArray({}));

  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *Global = new llvm::GlobalVariable(
      M, I32, /*isConstant=*/false, llvm::GlobalValue::ExternalLinkage,
      llvm::ConstantInt::get(I32, 0), "observable");
  auto *FT = llvm::FunctionType::get(llvm::Type::getVoidTy(C), false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "debug_contract", &M);
  llvm::DISubprogram *Subprogram =
      Debug.createFunction(Unit, F->getName(), F->getName(), File, 17,
                           DebugType, 17, llvm::DINode::FlagZero,
                           llvm::DISubprogram::SPFlagDefinition |
                               llvm::DISubprogram::SPFlagOptimized);
  F->setSubprogram(Subprogram);

  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  llvm::StoreInst *Store =
      B.CreateStore(llvm::ConstantInt::get(I32, 7), Global, true);
  Store->setDebugLoc(llvm::DILocation::get(C, 17, 3, Subprogram));
  B.CreateRetVoid();
  exception_rewrite::setContract(*F, exception_rewrite::SourceState::Complete,
                                 exception_rewrite::LoweringState::NotRequired);
  Debug.finalize();

  Pipeline::OptimizationOptions Options;
  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_NE(Result.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_NE(Result.Stop, OptimizationStopReason::VerificationFailed);
  llvm::Function *Optimized = M.getFunction("debug_contract");
  ASSERT_NE(Optimized, nullptr);
  EXPECT_NE(Optimized->getMetadata(exception_rewrite::FunctionAttachment),
            nullptr);
  const llvm::StoreInst *OptimizedStore = nullptr;
  for (const llvm::Instruction &I : llvm::instructions(*Optimized))
    if (const auto *Candidate = llvm::dyn_cast<llvm::StoreInst>(&I))
      if (Candidate->isVolatile())
        OptimizedStore = Candidate;
  ASSERT_NE(OptimizedStore, nullptr) << printFunction(*Optimized);
  ASSERT_TRUE(OptimizedStore->getDebugLoc());
  EXPECT_EQ(OptimizedStore->getDebugLoc().getLine(), 17u);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, DeepO0ForwardsSemanticOptionsAndCountsDefinitionsOnce) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  buildVanishingVariable(M);

  Pipeline::OptimizationOptions Options;
  Options.Strength = Pipeline::OptStrength::Deep;
  Options.LLVMLevel = llvm::OptimizationLevel::O0;
  Options.Semantic = synthesisOptions();
  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_EQ(Result.FunctionsVisited, 1u);
  EXPECT_EQ(Result.SemanticRewrites, 1u);
  EXPECT_GT(Result.SearchWork, 0u);
  EXPECT_GT(Result.ProofWork.Queries, 0u);
  EXPECT_NE(Result.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_NE(Result.Stop, OptimizationStopReason::VerificationFailed);
  llvm::Function *Optimized = M.getFunction("g");
  ASSERT_NE(Optimized, nullptr);
  EXPECT_TRUE(Optimized->getArg(1)->use_empty()) << printFunction(*Optimized);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, DeepKeepsAbsoluteAddressesDistinctFromFrameOffsets) {
  for (bool BeforeFrame : {false, true}) {
    for (unsigned Bits : {32u, 64u}) {
      llvm::LLVMContext C;
      llvm::Module M("absolute_address", C);
      M.setDataLayout(Bits == 32 ? "e-p:32:32" : "e-p:64:64");
      auto *Integer = llvm::IntegerType::get(C, Bits);
      auto *Ptr = llvm::PointerType::getUnqual(C);
      auto Observe = M.getOrInsertFunction(
          "observe_sp",
          llvm::FunctionType::get(llvm::Type::getVoidTy(C), {Integer}, false));
      auto *F = llvm::Function::Create(
          llvm::FunctionType::get(llvm::Type::getVoidTy(C), {Ptr}, false),
          llvm::Function::ExternalLinkage, "absolute_store", &M);
      llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, kFrameSetupBlock, F));
      auto *Address = llvm::ConstantExpr::getIntToPtr(
          llvm::ConstantInt::getSigned(Integer, -16), Ptr);
      auto Store = [&] { B.CreateStore(B.getInt32(7), Address, true); };
      if (BeforeFrame)
        Store();
      auto *FrameBase = B.CreatePtrToInt(F->getArg(0), Integer, kRspInitValue);
      B.CreateCall(Observe, {FrameBase});
      if (!BeforeFrame)
        Store();
      B.CreateRetVoid();
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      Pipeline::OptimizationOptions Options;
      Options.LLVMLevel = llvm::OptimizationLevel::O2;
      const auto Result = Pipeline::optimizeModule(M, Options);
      ASSERT_NE(Result.Stop, OptimizationStopReason::VerificationFailed);
      ASSERT_NE(Result.Stop, OptimizationStopReason::InputInvalid);
      ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
      unsigned Stores = 0;
      for (const auto &I : llvm::instructions(*M.getFunction("absolute_store")))
        if (const auto *Write = llvm::dyn_cast<llvm::StoreInst>(&I)) {
          ++Stores;
          EXPECT_TRUE(Write->isVolatile());
          EXPECT_EQ(Write->getPointerOperand(), Address);
        }
      EXPECT_EQ(Stores, 1u);
    }
  }
}

TEST(SymSimplifyGuard, VerifierRejectionIsTransactional) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "transaction", &M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  B.CreateRet(B.CreateAdd(F->getArg(0), llvm::ConstantInt::get(I32, 0)));
  const std::string Before = printModule(M);
  unsigned HookCalls = 0;

  Pipeline::OptimizationOptions Options;
  auto Reject = [&](const llvm::Module &) {
    ++HookCalls;
    return false;
  };
  Options.PostTransformVerifier = Reject;
  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_EQ(Result.Stop, OptimizationStopReason::VerificationFailed);
  EXPECT_EQ(Result.Diagnostic, "post-transform verification failed");
  EXPECT_FALSE(Result.Changed);
  EXPECT_EQ(HookCalls, 1u);
  EXPECT_EQ(printModule(M), Before);
}

TEST(SymSimplifyGuard, InvalidInputIsTransactional) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *FT = llvm::FunctionType::get(llvm::Type::getVoidTy(C), false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "invalid", &M);
  llvm::BasicBlock::Create(C, "unterminated", F);
  const std::string Before = printModule(M);
  bool HookCalled = false;

  Pipeline::OptimizationOptions Options;
  auto Accept = [&](const llvm::Module &) {
    HookCalled = true;
    return true;
  };
  Options.PostTransformVerifier = Accept;
  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_EQ(Result.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_NE(Result.Diagnostic.find("invalid"), std::string::npos);
  EXPECT_NE(Result.Diagnostic.find("terminator"), std::string::npos);
  EXPECT_EQ(optimizationStopMessage(Result),
            "input-invalid: " + Result.Diagnostic);
  EXPECT_FALSE(Result.Changed);
  EXPECT_FALSE(HookCalled);
  EXPECT_EQ(printModule(M), Before);
}

TEST(SymSimplifyGuard, InvalidOptimizationStrengthIsTransactional) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *FT = llvm::FunctionType::get(llvm::Type::getVoidTy(C), false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "invalid_strength", &M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  B.CreateRetVoid();
  const std::string Before = printModule(M);
  bool HookCalled = false;

  Pipeline::OptimizationOptions Options;
  Options.Strength = static_cast<Pipeline::OptStrength>(255);
  auto Accept = [&](const llvm::Module &) {
    HookCalled = true;
    return true;
  };
  Options.PostTransformVerifier = Accept;
  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_EQ(Result.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_EQ(Result.Diagnostic, "invalid optimization strength");
  EXPECT_FALSE(Result.Changed);
  EXPECT_FALSE(HookCalled);
  EXPECT_EQ(printModule(M), Before);
}

TEST(SymSimplifyGuard,
     ConservativeIgnoresInvalidStrengthAndPreservesNoOpIRHandles) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "identity", &M);
  llvm::BasicBlock *Entry = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(Entry);
  llvm::ReturnInst *Return = B.CreateRet(F->getArg(0));

  Pipeline::OptimizationOptions Options;
  Options.Conservative = true;
  Options.Strength = static_cast<Pipeline::OptStrength>(255);
  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_EQ(Result.Stop, OptimizationStopReason::Stable);
  EXPECT_TRUE(Result.Diagnostic.empty());
  EXPECT_EQ(optimizationStopMessage(Result), "stable");
  EXPECT_FALSE(Result.Changed);
  EXPECT_EQ(M.getFunction("identity"), F);
  EXPECT_EQ(&F->getEntryBlock(), Entry);
  EXPECT_EQ(F->getEntryBlock().getTerminator(), Return);
}

TEST(SymSimplifyGuard, ASourceViewKeepsABlockedBodyAndOptimizesTheRest) {
  // A Go function's table, which no native lowering completes, blocks the
  // rewrite of that function alone: its body stays as it was verified, and
  // the module's other functions are still optimized. A whole shard of a
  // Go image used to go unoptimized, and runtime.f64equal's result, whose
  // unknown upper bits a mask discards, trapped on every call.
  using exception_rewrite::LoweringState;
  using exception_rewrite::SourceState;
  using Level = SourceViewOptions::LLVMOptimization;
  for (const Level Profile : {Level::O2, Level::Basic}) {
    SCOPED_TRACE(static_cast<unsigned>(Profile));
    llvm::LLVMContext C;
    llvm::Module M("kept", C);
    exception_rewrite::markModule(M);
    auto *I8 = llvm::Type::getInt8Ty(C);
    auto *I32 = llvm::Type::getInt32Ty(C);
    auto *I64 = llvm::Type::getInt64Ty(C);
    auto *Unknown = llvm::Function::Create(llvm::FunctionType::get(I64, false),
                                           llvm::Function::ExternalLinkage,
                                           "unknown_entry_state", &M);
    auto *Blocked =
        llvm::Function::Create(llvm::FunctionType::get(I32, {I32}, false),
                               llvm::Function::ExternalLinkage, "blocked", &M);
    {
      llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", Blocked));
      B.CreateRet(B.CreateAdd(Blocked->getArg(0), B.getInt32(0), "kept"));
    }
    exception_rewrite::setContract(*Blocked, SourceState::Complete,
                                   LoweringState::Missing);
    auto *Equal =
        llvm::Function::Create(llvm::FunctionType::get(I8, {I8}, false),
                               llvm::Function::ExternalLinkage, "f64equal", &M);
    {
      // (unknown & -256 | flag) & 1: the unknown bits never reach the result.
      llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", Equal));
      llvm::Value *High = B.CreateAnd(B.CreateCall(Unknown), B.getInt64(-256));
      llvm::Value *Low = B.CreateZExt(Equal->getArg(0), I64);
      llvm::Value *Byte = B.CreateTrunc(B.CreateOr(High, Low), I8);
      B.CreateRet(B.CreateAnd(Byte, B.getInt8(1)));
    }
    exception_rewrite::setContract(*Equal, SourceState::Absent,
                                   LoweringState::NotRequired);
    SourceViewOptions View;
    View.LLVM = Profile;
    const OptimizationResult Result =
        Pipeline::optimizeOrPromoteModule(M, nullptr, View);
    ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    EXPECT_NE(Result.Stop, OptimizationStopReason::InputInvalid)
        << Result.Diagnostic;
    EXPECT_NE(Result.Stop, OptimizationStopReason::VerificationFailed)
        << Result.Diagnostic;
    llvm::Function *Kept = M.getFunction("blocked");
    ASSERT_NE(Kept, nullptr);
    EXPECT_NE(printModule(M).find("%kept = add i32"), std::string::npos)
        << printModule(M);
    EXPECT_FALSE(Kept->hasOptNone());
    EXPECT_FALSE(Kept->hasFnAttribute(llvm::Attribute::NoInline));
    llvm::Function *Optimized = M.getFunction("f64equal");
    ASSERT_NE(Optimized, nullptr);
    bool ReadsUnknown = false;
    for (const llvm::Instruction &I : llvm::instructions(*Optimized))
      for (const llvm::Value *Operand : I.operands())
        if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(Operand))
          ReadsUnknown |= Call->getCalledFunction() == Unknown;
    EXPECT_FALSE(ReadsUnknown) << printModule(M);
  }
}

TEST(SymSimplifyGuard, InvalidExceptionRewriteContractIsTransactional) {
  using exception_rewrite::LoweringState;
  using exception_rewrite::SourceState;
  struct ContractCase {
    SourceState Source;
    LoweringState Lowering;
  };
  const ContractCase Cases[] = {
      {SourceState::Partial, LoweringState::Missing},
      {SourceState::Malformed, LoweringState::Missing},
      {SourceState::Complete, LoweringState::Missing},
      {SourceState::Complete, LoweringState::Incomplete},
  };

  for (const ContractCase &Case : Cases) {
    llvm::LLVMContext C;
    llvm::Module M("m", C);
    auto *FT = llvm::FunctionType::get(llvm::Type::getVoidTy(C), false);
    auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                     "contract", &M);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
    B.CreateRetVoid();
    exception_rewrite::setContract(*F, Case.Source, Case.Lowering);
    const std::string Before = printModule(M);
    bool HookCalled = false;

    Pipeline::OptimizationOptions Options;
    auto Accept = [&](const llvm::Module &) {
      HookCalled = true;
      return true;
    };
    Options.PostTransformVerifier = Accept;
    OptimizationResult Result = Pipeline::optimizeModule(M, Options);

    SCOPED_TRACE(static_cast<unsigned>(Case.Source));
    SCOPED_TRACE(static_cast<unsigned>(Case.Lowering));
    EXPECT_EQ(Result.Stop, OptimizationStopReason::InputInvalid);
    EXPECT_NE(
        Result.Diagnostic.find("exception rewrite contract for 'contract'"),
        std::string::npos);
    const char *Reason = Case.Source == SourceState::Partial
                             ? "source exception metadata is partial"
                         : Case.Source == SourceState::Malformed
                             ? "source exception metadata is malformed"
                             : "native exception lowering is incomplete";
    EXPECT_NE(Result.Diagnostic.find(Reason), std::string::npos);
    EXPECT_FALSE(Result.Changed);
    EXPECT_FALSE(HookCalled);
    EXPECT_EQ(printModule(M), Before);
  }

  llvm::LLVMContext C;
  llvm::Module M("missing-contract", C);
  auto *FT = llvm::FunctionType::get(llvm::Type::getVoidTy(C), false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "missing_contract", &M);
  llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, "entry", F));
  B.CreateRetVoid();
  exception_rewrite::markModule(M);
  const std::string Before = printModule(M);
  bool HookCalled = false;
  Pipeline::OptimizationOptions Options;
  auto Accept = [&](const llvm::Module &) {
    HookCalled = true;
    return true;
  };
  Options.PostTransformVerifier = Accept;

  OptimizationResult Result = Pipeline::optimizeModule(M, Options);

  EXPECT_EQ(Result.Stop, OptimizationStopReason::InputInvalid);
  EXPECT_NE(Result.Diagnostic.find("missing_contract"), std::string::npos);
  EXPECT_NE(Result.Diagnostic.find("missing per-function contract"),
            std::string::npos);
  EXPECT_FALSE(Result.Changed);
  EXPECT_FALSE(HookCalled);
  EXPECT_EQ(printModule(M), Before);
}

// The joint fixed point, checked through the real default pipeline rather than
// a pass list assembled for the test.  optimizeModule wires
// SemanticFixedPointPass exactly as production decompilation does; after it,
// the three-input MBA is `x ^ z` and `%y` -- the input the value never truly
// depended on -- has no uses left.  A single canonicalize/measure pairing would
// leave measurable residue; reaching this state is what the alternation is for.
TEST(SymSimplifyGuard, ReachesTheJointFixedPointThroughTheRealPipeline) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildVanishingVariable(M);

  Pipeline::optimizeModule(M, /*Conservative=*/false);

  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  F = M.getFunction("g");
  ASSERT_NE(F, nullptr);
  EXPECT_TRUE(F->getArg(1)->use_empty())
      << "the vanishing input is still read:\n"
      << printFunction(*F);
}

// The conservative path is the patch pipeline's, and it must not measure MBA
// away: an obfuscate-then-patch run compiles through it, and simplifying there
// would strip the payload the patch just placed.  The carry-save spelling comes
// through with its xor and and intact.
TEST(SymSimplifyGuard, ConservativePipelineLeavesMixedBooleanArithmetic) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildCarrySaveAdd(M);

  Pipeline::optimizeModule(M, /*Conservative=*/true);

  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  F = M.getFunction("f");
  ASSERT_NE(F, nullptr);
  unsigned Bitwise = 0;
  for (llvm::Instruction &I : llvm::instructions(*F))
    if (I.getOpcode() == llvm::Instruction::Xor ||
        I.getOpcode() == llvm::Instruction::And)
      ++Bitwise;
  EXPECT_GT(Bitwise, 0u) << printFunction(*F);
}

// The identical expression, once stamped, is left exactly as written.
TEST(SymSimplifyGuard, LeavesAStampedFunctionAlone) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildCarrySaveAdd(M);
  F->addFnAttr(kObfuscatedFnAttr);

  EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u);
}

// End to end: the obfuscator stamps what it rewrites, so a later simplify over
// that module is a no-op -- the MBA the patch pipeline just injected is not
// measured back off.
TEST(SymSimplifyGuard, ObfuscationStampsSoSimplifyLeavesItsPayload) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildCarrySaveAdd(M);

  Pipeline::ObfuscationConfig Cfg;
  Cfg.MBA = true;
  Pipeline::ObfuscationCounts Counts = Pipeline::runObfuscationPasses(M, Cfg);

  // Precondition: the obfuscator actually injected something worth protecting.
  ASSERT_GT(Counts.total(), 0u);
  EXPECT_TRUE(F->hasFnAttribute(kObfuscatedFnAttr));
  EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u);
}

//===----------------------------------------------------------------------===//
// Words wider than the machine's
//===----------------------------------------------------------------------===//

/// The carry-save spelling of `x + y` at \p Bits, plus \p Tail when one is
/// given, so a caller can pin what becomes of a literal no machine word holds.
llvm::Function *buildWideCarrySaveAdd(llvm::Module &M, llvm::StringRef Name,
                                      unsigned Bits,
                                      const llvm::APInt *Tail = nullptr) {
  llvm::LLVMContext &C = M.getContext();
  auto *Ty = llvm::IntegerType::get(C, Bits);
  auto *FT = llvm::FunctionType::get(Ty, {Ty, Ty}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Carry =
      B.CreateMul(B.CreateAnd(X, Y), llvm::ConstantInt::get(Ty, 2));
  llvm::Value *Sum = B.CreateAdd(B.CreateXor(X, Y), Carry);
  if (Tail)
    Sum = B.CreateAdd(Sum, llvm::ConstantInt::get(Ty, *Tail));
  B.CreateRet(Sum);
  return F;
}

// The same identity at a width no register has.  Nothing in the engine cares:
// its literals are arbitrary precision and corner measurement falls back to
// them once a value outgrows a machine word.  What this pins is the translator
// carrying an i128 across rather than declining the candidate, which is what
// lets the pass reach obfuscation written in a wide type.
TEST(SymSimplifyGuard, RewritesMixedBooleanArithmeticWiderThanAWord) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildWideCarrySaveAdd(M, "wide_mba", 128);
  unsigned Before = instructionCount(*F);

  ASSERT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_LT(instructionCount(*F), Before);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  unsigned Bitwise = 0;
  for (llvm::Instruction &I : llvm::instructions(*F))
    if (I.getOpcode() == llvm::Instruction::Xor ||
        I.getOpcode() == llvm::Instruction::And)
      ++Bitwise;
  EXPECT_EQ(Bitwise, 0u) << printFunction(*F);
}

TEST(SymSimplifyGuard, RewritesI512CarrySaveIdentity) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildWideCarrySaveAdd(M, "wide_mba_i512", 512);
  const unsigned Before = instructionCount(*F);

  ASSERT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_LT(instructionCount(*F), Before);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  unsigned Bitwise = 0;
  for (llvm::Instruction &I : llvm::instructions(*F))
    if (I.getOpcode() == llvm::Instruction::Xor ||
        I.getOpcode() == llvm::Instruction::And)
      ++Bitwise;
  EXPECT_EQ(Bitwise, 0u) << printFunction(*F);
}

// A literal too large for a machine word has to come back bit for bit.  The
// engine keeps one in a side pool rather than inline, so a way back that read
// it as a `uint64_t` would hand the function the low sixty-four bits of the
// constant it started with -- fewer instructions computing something else.
TEST(SymSimplifyGuard, CarriesALiteralWiderThanAWordThroughUnchanged) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  const llvm::APInt Tail = llvm::APInt(128, 1).shl(100);
  llvm::Function *F = buildWideCarrySaveAdd(M, "wide_literal", 128, &Tail);

  ASSERT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  bool Survived = false;
  for (llvm::Instruction &I : llvm::instructions(*F))
    for (const llvm::Value *Op : I.operand_values())
      if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Op))
        Survived |= CI->getValue() == Tail;
  EXPECT_TRUE(Survived) << printFunction(*F);
}

//===----------------------------------------------------------------------===//
// How hard to look
//===----------------------------------------------------------------------===//

/// `@complement_sum(i32 %x)` returning `x + ~x`, which is -1 for every x.
/// Two instructions, but only three engine nodes -- the sum, the complement
/// and the one input both of them read -- which is below the size the default
/// policy considers worth measuring.
llvm::Function *buildComplementSum(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "complement_sum", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  B.CreateRet(B.CreateAdd(X, B.CreateNot(X)));
  return F;
}

// The two thresholds are policy rather than law, and the default is the
// optimizer's: an expression too small to be hiding anything is left alone, so
// a pipeline built on this IR is not churned for nothing.  A caller reading the
// result instead of compiling it wants the opposite, and asking for it has to
// reach the identity the default will not even measure.
TEST(SymSimplifyGuard, AggressiveOptionsReachATreeTheDefaultDeclinesToMeasure) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildComplementSum(M);
  const unsigned Before = instructionCount(*F);

  EXPECT_EQ(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_EQ(instructionCount(*F), Before);

  EXPECT_GT(SymSimplifyPass::simplify(*F, SymSimplifyOptions::aggressive()), 0u)
      << printFunction(*F);
  EXPECT_LT(instructionCount(*F), Before);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  const auto *Ret =
      llvm::cast<llvm::ReturnInst>(F->getEntryBlock().getTerminator());
  const auto *Returned =
      llvm::dyn_cast<llvm::ConstantInt>(Ret->getReturnValue());
  ASSERT_NE(Returned, nullptr) << printFunction(*F);
  EXPECT_TRUE(Returned->getValue().isAllOnes()) << printFunction(*F);
}

//===----------------------------------------------------------------------===//
// Branches that were never a choice
//===----------------------------------------------------------------------===//

// `@name(i32 %x, i32 %y)` branching on a caller-supplied predicate.  The side
// not taken computes something recognisable, so a test can say whether the
// block survived rather than only how many blocks are left.
llvm::Function *buildGuardedFunction(
    llvm::Module &M, llvm::StringRef Name,
    llvm::function_ref<llvm::Value *(llvm::IRBuilder<> &, llvm::Value *,
                                     llvm::Value *)>
        Condition) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32}, /*isVarArg=*/false);
  auto *F =
      llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);

  auto *Entry = llvm::BasicBlock::Create(C, "entry", F);
  auto *Taken = llvm::BasicBlock::Create(C, "taken", F);
  auto *Guarded = llvm::BasicBlock::Create(C, "guarded", F);

  llvm::IRBuilder<> B(Entry);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  B.CreateCondBr(Condition(B, X, Y), Taken, Guarded);

  B.SetInsertPoint(Taken);
  B.CreateRet(B.CreateAdd(X, Y));

  B.SetInsertPoint(Guarded);
  B.CreateRet(B.CreateMul(X, llvm::ConstantInt::get(I32, 0x1234)));
  return F;
}

// The condition of the one conditional branch, or null once there is none.
const llvm::Value *branchCondition(const llvm::Function &F) {
  for (const llvm::BasicBlock &BB : F)
    if (const auto *Br = llvm::dyn_cast<llvm::CondBrInst>(BB.getTerminator()))
      return Br->getCondition();
  return nullptr;
}

bool mentionsGuardedConstant(const llvm::Function &F) {
  for (const llvm::Instruction &I : llvm::instructions(F))
    for (const llvm::Value *Op : I.operand_values())
      if (const auto *CI = llvm::dyn_cast<llvm::ConstantInt>(Op))
        if (CI->equalsInt(0x1234))
          return true;
  return false;
}

// `(x | ~x) != 0` holds for every x.  That is what an opaque predicate is: a
// branch with one reachable side, written so nothing reading the shape of the
// condition can tell.
TEST(SymSimplifyGuard, FoldsAPredicateThatCannotVary) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildGuardedFunction(
      M, "opaque", [](llvm::IRBuilder<> &B, llvm::Value *X, llvm::Value *) {
        llvm::Value *Or = B.CreateOr(X, B.CreateNot(X));
        return B.CreateICmpNE(Or, llvm::ConstantInt::get(X->getType(), 0));
      });

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u);
  EXPECT_EQ(branchCondition(*F), llvm::ConstantInt::getTrue(C))
      << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// The harder shape, and the one a rule set cannot reach: both sides compute the
// same value, one of them spelled as mixed boolean-arithmetic.  Measuring the
// operands makes them the same expression, and a comparison of an expression
// with itself folds by construction rather than by a rule about comparisons.
TEST(SymSimplifyGuard, FoldsAPredicateComparingTwoSpellingsOfOneValue) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildGuardedFunction(
      M, "opaque_mba",
      [](llvm::IRBuilder<> &B, llvm::Value *X, llvm::Value *Y) {
        llvm::Value *Carry = B.CreateMul(
            B.CreateAnd(X, Y), llvm::ConstantInt::get(X->getType(), 2));
        llvm::Value *Mba = B.CreateAdd(B.CreateXor(X, Y), Carry);
        return B.CreateICmpEQ(Mba, B.CreateAdd(X, Y));
      });

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u);
  EXPECT_EQ(branchCondition(*F), llvm::ConstantInt::getTrue(C))
      << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// A branch that is a real choice has to stay one.  Folding this would not be an
// optimisation, it would be wrong.
TEST(SymSimplifyGuard, LeavesABranchThatIsAGenuineChoice) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildGuardedFunction(
      M, "genuine", [](llvm::IRBuilder<> &B, llvm::Value *X, llvm::Value *Y) {
        return B.CreateICmpULT(X, Y);
      });

  SymSimplifyPass::simplify(*F);
  const llvm::Value *Cond = branchCondition(*F);
  ASSERT_NE(Cond, nullptr) << printFunction(*F);
  EXPECT_FALSE(llvm::isa<llvm::Constant>(Cond)) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

// End to end through the real pipeline: this pass makes the condition a
// constant and stops there, and the SimplifyCFG already in that pipeline is
// what removes the side the constant made unreachable.  Deleting blocks is not
// this pass's job, so the two halves are only worth checking together.
TEST(SymSimplifyGuard, TheRealPipelineDropsWhatAnOpaquePredicateGuarded) {
  llvm::LLVMContext C;
  llvm::Module M("m", C);
  llvm::Function *F = buildGuardedFunction(
      M, "opaque", [](llvm::IRBuilder<> &B, llvm::Value *X, llvm::Value *) {
        llvm::Value *Or = B.CreateOr(X, B.CreateNot(X));
        return B.CreateICmpNE(Or, llvm::ConstantInt::get(X->getType(), 0));
      });
  ASSERT_TRUE(mentionsGuardedConstant(*F));

  Pipeline::optimizeModule(M);

  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  F = M.getFunction("opaque");
  ASSERT_NE(F, nullptr);
  EXPECT_EQ(branchCondition(*F), nullptr) << printFunction(*F);
  EXPECT_FALSE(mentionsGuardedConstant(*F)) << printFunction(*F);
}

//===----------------------------------------------------------------------===//
// What the deeper lift order adds
//===----------------------------------------------------------------------===//

/// `@redundant_loads(ptr %p)` reading one address twice and adding the results.
/// Nothing writes memory in between, so the second read cannot see anything the
/// first did not -- but establishing that takes a walk over memory, which is
/// exactly what separates the two lift orders.  Promotion and SROA only reach
/// stack slots, and a peephole rewriter has no grounds on which to call two
/// loads one.
llvm::Function *buildRedundantLoads(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(I32, {Ptr}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "redundant_loads", &M);

  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *P = F->getArg(0);
  llvm::Value *First = B.CreateLoad(I32, P);
  llvm::Value *Second = B.CreateLoad(I32, P);
  B.CreateRet(B.CreateAdd(First, Second));
  return F;
}

unsigned loadCount(const llvm::Function &F) {
  unsigned N = 0;
  for (const llvm::Instruction &I : llvm::instructions(F))
    if (llvm::isa<llvm::LoadInst>(&I))
      ++N;
  return N;
}

/// Build two identical integer expressions on opposite sides of an opaque
/// control-flow join.  InstCombine deliberately does not perform global value
/// numbering, while the calls keep SimplifyCFG from erasing the distinction
/// between the two paths.  The first sum dominates the second, so GVN can
/// replace the latter without making any assumption about memory.
llvm::Function *buildCrossBlockRedundancy(llvm::Module &M) {
  llvm::LLVMContext &C = M.getContext();
  auto *I1 = llvm::Type::getInt1Ty(C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *FT = llvm::FunctionType::get(I32, {I32, I32, I1}, /*isVarArg=*/false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "cross_block_redundancy", &M);

  auto *HookTy = llvm::FunctionType::get(llvm::Type::getVoidTy(C), false);
  llvm::FunctionCallee LeftHook = M.getOrInsertFunction("left_hook", HookTy);
  llvm::FunctionCallee RightHook = M.getOrInsertFunction("right_hook", HookTy);

  auto *Entry = llvm::BasicBlock::Create(C, "entry", F);
  auto *Left = llvm::BasicBlock::Create(C, "left", F);
  auto *Right = llvm::BasicBlock::Create(C, "right", F);
  auto *Merge = llvm::BasicBlock::Create(C, "merge", F);

  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Condition = F->getArg(2);

  llvm::IRBuilder<> B(Entry);
  llvm::Value *First = B.CreateAdd(X, Y, "first");
  B.CreateCondBr(Condition, Left, Right);

  B.SetInsertPoint(Left);
  B.CreateCall(LeftHook);
  B.CreateBr(Merge);

  B.SetInsertPoint(Right);
  B.CreateCall(RightHook);
  B.CreateBr(Merge);

  B.SetInsertPoint(Merge);
  llvm::Value *Second = B.CreateAdd(X, Y, "second");
  B.CreateRet(B.CreateAdd(First, Second));
  return F;
}

unsigned sourceAddCount(const llvm::Function &F) {
  auto Arg = F.arg_begin();
  const llvm::Value *X = &*Arg++;
  const llvm::Value *Y = &*Arg;
  unsigned N = 0;
  for (const llvm::Instruction &I : llvm::instructions(F)) {
    if (I.getOpcode() != llvm::Instruction::Add)
      continue;
    if ((I.getOperand(0) == X && I.getOperand(1) == Y) ||
        (I.getOperand(0) == Y && I.getOperand(1) == X))
      ++N;
  }
  return N;
}

// Coefficient recovery can reconstruct 2*(x+y) directly from the combined
// arithmetic. Both orders should now eliminate the repeated source sum,
// even when the thin order does not perform global value numbering.
TEST(SymSimplifyGuard, BothOrdersRecoverRepeatedArithmeticAcrossAJoin) {
  llvm::LLVMContext C;
  llvm::Module ThinModule("thin", C);
  llvm::Module DeepModule("deep", C);
  llvm::Function *Thin = buildCrossBlockRedundancy(ThinModule);
  llvm::Function *Deep = buildCrossBlockRedundancy(DeepModule);

  Pipeline::optimizeModule(ThinModule, /*Conservative=*/false,
                           Pipeline::OptStrength::Thin);
  Pipeline::optimizeModule(DeepModule, /*Conservative=*/false,
                           Pipeline::OptStrength::Deep);

  ASSERT_FALSE(llvm::verifyModule(ThinModule, &llvm::errs()));
  ASSERT_FALSE(llvm::verifyModule(DeepModule, &llvm::errs()));

  Thin = ThinModule.getFunction("cross_block_redundancy");
  Deep = DeepModule.getFunction("cross_block_redundancy");
  ASSERT_NE(Thin, nullptr);
  ASSERT_NE(Deep, nullptr);
  EXPECT_EQ(sourceAddCount(*Thin), 1u) << printFunction(*Thin);
  EXPECT_EQ(sourceAddCount(*Deep), 1u) << printFunction(*Deep);
}

// A bounded stabilization loop is only safe to leave on by default if what it
// settles on is a function of the input and of nothing else.  A listing that
// differed between runs of the same binary would make every diff taken against
// it meaningless, so two runs have to agree instruction for instruction.
TEST(SymSimplifyGuard, TheDeepOrderSettlesOnTheSameFunctionEveryRun) {
  llvm::LLVMContext C;
  llvm::Module First("first", C);
  llvm::Module Second("second", C);
  llvm::Function *One = buildVanishingVariable(First);
  llvm::Function *Two = buildVanishingVariable(Second);

  Pipeline::optimizeModule(First, /*Conservative=*/false,
                           Pipeline::OptStrength::Deep);
  Pipeline::optimizeModule(Second, /*Conservative=*/false,
                           Pipeline::OptStrength::Deep);

  ASSERT_FALSE(llvm::verifyModule(First, &llvm::errs()));
  ASSERT_FALSE(llvm::verifyModule(Second, &llvm::errs()));
  One = First.getFunction("g");
  Two = Second.getFunction("g");
  ASSERT_NE(One, nullptr);
  ASSERT_NE(Two, nullptr);
  EXPECT_EQ(printFunction(*One), printFunction(*Two));
}

// The stamp gates NeverD's semantic rewriter, not LLVM's default pipeline.
// Deep may infer attributes or choose another canonical order for commutative
// operands, but it must retain the carry-save payload instead of replacing it
// with the shorter add that semantic measurement proves equivalent.
TEST(SymSimplifyGuard, TheDeepOrderKeepsAStampedSemanticPayload) {
  llvm::LLVMContext C;
  llvm::Module ThinModule("thin", C);
  llvm::Module DeepModule("deep", C);
  llvm::Function *Thin = buildCarrySaveAdd(ThinModule);
  llvm::Function *Deep = buildCarrySaveAdd(DeepModule);
  Thin->addFnAttr(kObfuscatedFnAttr);
  Deep->addFnAttr(kObfuscatedFnAttr);

  Pipeline::optimizeModule(ThinModule, /*Conservative=*/false,
                           Pipeline::OptStrength::Thin);
  Pipeline::optimizeModule(DeepModule, /*Conservative=*/false,
                           Pipeline::OptStrength::Deep);

  ASSERT_FALSE(llvm::verifyModule(DeepModule, &llvm::errs()));
  Thin = ThinModule.getFunction("f");
  Deep = DeepModule.getFunction("f");
  ASSERT_NE(Thin, nullptr);
  ASSERT_NE(Deep, nullptr);
  EXPECT_TRUE(Deep->hasFnAttribute(kObfuscatedFnAttr));
  auto OpcodeCount = [](const llvm::Function &F, unsigned Opcode) {
    unsigned Count = 0;
    for (const llvm::Instruction &I : llvm::instructions(F))
      Count += I.getOpcode() == Opcode;
    return Count;
  };
  for (unsigned Opcode : {llvm::Instruction::Xor, llvm::Instruction::And,
                          llvm::Instruction::Shl}) {
    EXPECT_EQ(OpcodeCount(*Thin, Opcode), 1u) << printFunction(*Thin);
    EXPECT_EQ(OpcodeCount(*Deep, Opcode), 1u) << printFunction(*Deep);
  }
  EXPECT_EQ(instructionCount(*Deep), instructionCount(*Thin));
}

// The patch path's guarantee holds whatever lift strength the caller named.
// The two are separate arguments to one entry point, and the conservative
// branch is what keeps a patched binary's semantics byte for byte, so nothing
// but this stops a later edit from letting the strength reach past it.  Both
// spellings of the call have to leave the module character for character as it
// was given.
TEST(SymSimplifyGuard, TheConservativeOrderIgnoresTheStrength) {
  llvm::LLVMContext C;
  llvm::Module ThinModule("thin", C);
  llvm::Module DeepModule("deep", C);
  llvm::Function *ThinMBA = buildCarrySaveAdd(ThinModule);
  llvm::Function *DeepMBA = buildCarrySaveAdd(DeepModule);
  llvm::Function *ThinLoads = buildRedundantLoads(ThinModule);
  llvm::Function *DeepLoads = buildRedundantLoads(DeepModule);

  Pipeline::optimizeModule(ThinModule, /*Conservative=*/true,
                           Pipeline::OptStrength::Thin);
  Pipeline::optimizeModule(DeepModule, /*Conservative=*/true,
                           Pipeline::OptStrength::Deep);

  ASSERT_FALSE(llvm::verifyModule(DeepModule, &llvm::errs()));
  ThinMBA = ThinModule.getFunction("f");
  DeepMBA = DeepModule.getFunction("f");
  ThinLoads = ThinModule.getFunction("redundant_loads");
  DeepLoads = DeepModule.getFunction("redundant_loads");
  ASSERT_NE(ThinMBA, nullptr);
  ASSERT_NE(DeepMBA, nullptr);
  ASSERT_NE(ThinLoads, nullptr);
  ASSERT_NE(DeepLoads, nullptr);
  EXPECT_EQ(printFunction(*ThinMBA), printFunction(*DeepMBA));
  EXPECT_EQ(printFunction(*ThinLoads), printFunction(*DeepLoads));

  // Both of the things the deeper order is for are still here, so the two
  // agree because neither ran it rather than because both did.
  EXPECT_EQ(loadCount(*DeepLoads), 2u) << printFunction(*DeepLoads);
  unsigned Bitwise = 0;
  for (llvm::Instruction &I : llvm::instructions(*DeepMBA))
    if (I.getOpcode() == llvm::Instruction::Xor ||
        I.getOpcode() == llvm::Instruction::And)
      ++Bitwise;
  EXPECT_GT(Bitwise, 0u) << printFunction(*DeepMBA);
}

TEST(SymSimplifyGuard, MeasuresSharedArithmeticInsideOneClosedRegion) {
  for (unsigned Width : {8u, 16u, 32u, 64u, 128u}) {
    for (bool Swap : {false, true}) {
      llvm::LLVMContext C;
      llvm::Module M("shared_region", C);
      auto *Ty = llvm::IntegerType::get(C, Width);
      auto *FT = llvm::FunctionType::get(Ty, {Ty, Ty}, false);
      auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                       "shared_union", &M);
      auto *BB = llvm::BasicBlock::Create(C, "entry", F);
      llvm::IRBuilder<> B(BB);
      llvm::Value *X = F->getArg(0);
      llvm::Value *Y = F->getArg(1);
      llvm::Value *Union = B.CreateOr(X, Y);
      B.CreateRet(B.CreateOr(B.CreateSub(Union, Swap ? Y : X), Union));
      SymSimplifyOptions LargeRegions;
      LargeRegions.MinMeasuredNodes = 6;
      EXPECT_EQ(SymSimplifyPass::simplify(*F, LargeRegions), 0u);
      ASSERT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
      EXPECT_EQ(instructionCount(*F), 2u) << printFunction(*F);
      const auto *Ret = llvm::cast<llvm::ReturnInst>(BB->getTerminator());
      const auto *Result =
          llvm::dyn_cast<llvm::BinaryOperator>(Ret->getReturnValue());
      ASSERT_NE(Result, nullptr);
      EXPECT_EQ(Result->getOpcode(), llvm::Instruction::Or);
      EXPECT_TRUE((Result->getOperand(0) == X && Result->getOperand(1) == Y) ||
                  (Result->getOperand(0) == Y && Result->getOperand(1) == X));
      EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
    }
  }
}

TEST(SymSimplifyGuard, PreservesExternallyUsedSharedComputation) {
  llvm::LLVMContext C;
  llvm::Module M("external_shared", C);
  auto *Ty = llvm::Type::getInt32Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(Ty, {Ty, Ty, Ptr}, false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "external_union", &M);
  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *Union = B.CreateOr(X, Y);
  auto *Stored = B.CreateStore(Union, F->getArg(2));
  B.CreateRet(B.CreateOr(B.CreateSub(Union, X), Union));
  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u);
  EXPECT_EQ(Stored->getValueOperand(), Union);
  EXPECT_EQ(instructionCount(*F), 4u) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, SimplifiesCarrySaveWithExternallyUsedAnd) {
  llvm::LLVMContext C;
  llvm::Module M("shared_carry_save", C);
  auto *Ty = llvm::Type::getInt32Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(Ty, {Ty, Ty, Ptr}, false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "shared_carry_save", &M);
  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *X = F->getArg(0);
  llvm::Value *Y = F->getArg(1);
  llvm::Value *And = B.CreateAnd(X, Y);
  auto *Stored = B.CreateStore(And, F->getArg(2));
  B.CreateRet(B.CreateAdd(B.CreateXor(X, Y), B.CreateShl(And, 1)));

  EXPECT_GT(SymSimplifyPass::simplify(*F), 0u) << printFunction(*F);
  EXPECT_EQ(Stored->getValueOperand(), And);
  EXPECT_EQ(instructionCount(*F), 4u) << printFunction(*F);
  const auto *Ret = llvm::cast<llvm::ReturnInst>(BB->getTerminator());
  const auto *Sum = llvm::dyn_cast<llvm::BinaryOperator>(Ret->getReturnValue());
  ASSERT_NE(Sum, nullptr);
  EXPECT_EQ(Sum->getOpcode(), llvm::Instruction::Add);
  EXPECT_TRUE((Sum->getOperand(0) == X && Sum->getOperand(1) == Y) ||
              (Sum->getOperand(0) == Y && Sum->getOperand(1) == X));
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, PropagatesExternalUsesBeforeCountingDeadInstructions) {
  llvm::LLVMContext C;
  llvm::Module M("shared_boundary", C);
  auto *Ty = llvm::Type::getInt32Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto *FT = llvm::FunctionType::get(Ty, {Ty, Ty, Ptr}, false);
  auto *F = llvm::Function::Create(FT, llvm::Function::ExternalLinkage,
                                   "shared_boundary", &M);
  auto *BB = llvm::BasicBlock::Create(C, "entry", F);
  llvm::IRBuilder<> B(BB);
  llvm::Value *Base = B.CreateAdd(F->getArg(0), B.getInt32(7));
  llvm::Value *Shared = B.CreateOr(Base, F->getArg(1));
  auto *Stored = B.CreateStore(Shared, F->getArg(2));
  llvm::Value *Xor = B.CreateXor(Shared, Base);
  llvm::Value *And = B.CreateAnd(Shared, Base);
  B.CreateRet(B.CreateAdd(Xor, B.CreateMul(And, B.getInt32(2))));
  const std::string Before = printFunction(*F);
  SymSimplifyOptions Opts;
  Opts.MinInstructionsSaved = 4;
  // The shared OR and its base remain live at the store. Only the four
  // carry-save instructions can die, while their replacement costs one.
  EXPECT_EQ(SymSimplifyPass::simplify(*F, Opts), 0u);
  EXPECT_EQ(printFunction(*F), Before);
  Opts.MinInstructionsSaved = 3;
  EXPECT_GT(SymSimplifyPass::simplify(*F, Opts), 0u);
  EXPECT_EQ(Stored->getValueOperand(), Shared);
  EXPECT_EQ(instructionCount(*F), 5u) << printFunction(*F);
  EXPECT_FALSE(llvm::verifyModule(M, &llvm::errs()));
}

TEST(SymSimplifyGuard, PromotesOnlyProvenPrivateFrameAccesses) {
  llvm::LLVMContext C;
  llvm::Module M("private_frame", C);
  M.setDataLayout("e-m:e-p:64:64-i64:64-n8:16:32:64-S128");
  auto *I8 = llvm::Type::getInt8Ty(C);
  auto *I32 = llvm::Type::getInt32Ty(C);
  auto *I64 = llvm::Type::getInt64Ty(C);
  auto *Ptr = llvm::PointerType::get(C, 0);
  auto Build = [&](llvm::StringRef Name, bool Dynamic) {
    auto *FT = llvm::FunctionType::get(
        I32,
        Dynamic ? std::vector<llvm::Type *>{I32, I32, I32}
                : std::vector<llvm::Type *>{I32, I32},
        false);
    auto *F =
        llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);
    auto *BB = llvm::BasicBlock::Create(C, kFrameSetupBlock, F);
    llvm::IRBuilder<> B(BB);
    auto *Frame =
        B.CreateAlloca(llvm::ArrayType::get(I8, 64), nullptr, "frame");
    auto *End = B.CreateInBoundsGEP(I8, Frame, B.getInt64(32), "frame_end");
    llvm::Value *SP = B.CreatePtrToInt(End, I64, kRspInitValue);
    auto Slot = [&](int64_t Offset) {
      return B.CreateIntToPtr(B.CreateAdd(SP, B.getInt64(Offset)), Ptr);
    };
    llvm::Value *X = F->getArg(0), *Y = F->getArg(1);
    B.CreateStore(X, Slot(-4));
    B.CreateStore(Y, Slot(-8));
    if (Dynamic) {
      llvm::Value *Index = B.CreateAnd(F->getArg(2), B.getInt32(1));
      llvm::Value *Offset = B.CreateAdd(
          B.CreateMul(B.CreateZExt(Index, I64), B.getInt64(4)), B.getInt64(-8));
      B.CreateStore(Y, B.CreateIntToPtr(B.CreateAdd(SP, Offset), Ptr));
      B.CreateRet(B.CreateLoad(I32, Slot(-4)));
    } else {
      llvm::Value *A = B.CreateLoad(I32, Slot(-4));
      llvm::Value *D = B.CreateLoad(I32, Slot(-8));
      llvm::Value *Parity = B.CreateXor(A, D);
      llvm::Value *Carry = B.CreateShl(B.CreateAnd(A, D), B.getInt32(1));
      B.CreateRet(B.CreateAdd(Parity, Carry));
    }
  };
  Build("exact_private", false);
  Build("dynamic_alias", true);
  auto BuildUnproved = [&](llvm::StringRef Name, int64_t Offset, bool Narrow,
                           bool Volatile) {
    auto *FT = llvm::FunctionType::get(I32, {I32}, false);
    auto *F =
        llvm::Function::Create(FT, llvm::Function::ExternalLinkage, Name, &M);
    llvm::IRBuilder<> B(llvm::BasicBlock::Create(C, kFrameSetupBlock, F));
    auto *Frame =
        B.CreateAlloca(llvm::ArrayType::get(I8, 64), nullptr, "frame");
    auto *End = B.CreateInBoundsGEP(I8, Frame, B.getInt64(32), "frame_end");
    llvm::Value *SP = B.CreatePtrToInt(End, I64, kRspInitValue);
    if (Narrow)
      SP = B.CreateZExt(B.CreateTrunc(SP, I32), I64);
    llvm::Value *Address = B.CreateAdd(SP, B.getInt64(Offset));
    auto *Store = B.CreateStore(F->getArg(0), B.CreateIntToPtr(Address, Ptr));
    Store->setVolatile(Volatile);
    B.CreateRet(B.getInt32(0));
  };
  BuildUnproved("truncated_64bit_stack", -4, true, false);
  BuildUnproved("outside_private_frame", 40, false, false);
  BuildUnproved("ordered_private_store", -4, false, true);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));

  Pipeline::OptimizationOptions Options;
  Options.Strength = Pipeline::OptStrength::Thin;
  const OptimizationResult Result = Pipeline::optimizeModule(M, Options);
  EXPECT_EQ(Result.Stop, OptimizationStopReason::Stable);
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  auto *Exact = M.getFunction("exact_private");
  auto *Dynamic = M.getFunction("dynamic_alias");
  ASSERT_NE(Exact, nullptr);
  ASSERT_NE(Dynamic, nullptr);
  auto OpcodeCount = [](const llvm::Function &F, unsigned Opcode) {
    unsigned Count = 0;
    for (const llvm::Instruction &I : llvm::instructions(F))
      Count += I.getOpcode() == Opcode;
    return Count;
  };
  EXPECT_EQ(OpcodeCount(*Exact, llvm::Instruction::Xor), 0u)
      << printFunction(*Exact);
  EXPECT_EQ(OpcodeCount(*Exact, llvm::Instruction::And), 0u)
      << printFunction(*Exact);
  EXPECT_EQ(loadCount(*Exact), 0u) << printFunction(*Exact);
  auto *Return = llvm::cast<llvm::ReturnInst>(Exact->back().getTerminator());
  EXPECT_TRUE(llvm_value_provenance::isExplicitMemoryReturn(*Return));
  auto *Sum = llvm::dyn_cast<llvm::BinaryOperator>(Return->getReturnValue());
  ASSERT_NE(Sum, nullptr) << printFunction(*Exact);
  EXPECT_EQ(Sum->getOpcode(), llvm::Instruction::Add);
  EXPECT_TRUE((Sum->getOperand(0) == Exact->getArg(0) &&
               Sum->getOperand(1) == Exact->getArg(1)) ||
              (Sum->getOperand(0) == Exact->getArg(1) &&
               Sum->getOperand(1) == Exact->getArg(0)))
      << printFunction(*Exact);
  EXPECT_EQ(loadCount(*Dynamic), 1u) << printFunction(*Dynamic);
  bool DynamicStore = false;
  for (llvm::Instruction &I : llvm::instructions(*Dynamic))
    if (auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I))
      DynamicStore |= llvm::isa<llvm::IntToPtrInst>(Store->getPointerOperand());
  EXPECT_TRUE(DynamicStore) << printFunction(*Dynamic);
  for (const char *Name : {"truncated_64bit_stack", "outside_private_frame",
                           "ordered_private_store"}) {
    auto *Unproved = M.getFunction(Name);
    ASSERT_NE(Unproved, nullptr);
    bool KeptIntegerAddress = false;
    for (const llvm::Instruction &I : llvm::instructions(*Unproved))
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&I))
        KeptIntegerAddress |=
            llvm::isa<llvm::IntToPtrInst>(Store->getPointerOperand());
    EXPECT_TRUE(KeptIntegerAddress) << Name << "\n" << printFunction(*Unproved);
  }
}

} // namespace
