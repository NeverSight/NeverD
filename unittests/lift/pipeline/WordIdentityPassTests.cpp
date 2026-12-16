// The exact word identities a source view folds in LLVM IR.
#include "gtest/gtest.h"

#include "neverd/pass/ir/simplify/WordIdentityPass.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <string>

using namespace neverd;
using namespace llvm::PatternMatch;

namespace {

std::unique_ptr<llvm::Module> parsed(llvm::LLVMContext &Context,
                                     const char *Text) {
  llvm::SMDiagnostic Error;
  auto M = llvm::parseAssemblyString(Text, Error, Context);
  if (!M) {
    std::string Message;
    llvm::raw_string_ostream OS(Message);
    Error.print("words", OS);
    ADD_FAILURE() << Message;
  }
  return M;
}

std::string printed(const llvm::Function &F) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  F.print(OS);
  return Text;
}

unsigned opcodes(const llvm::Function &F, unsigned Opcode) {
  unsigned N = 0;
  for (const llvm::Instruction &I : llvm::instructions(F))
    N += I.getOpcode() == Opcode;
  return N;
}

llvm::Value *returned(llvm::Function &F) {
  for (llvm::Instruction &I : llvm::instructions(F))
    if (auto *Return = llvm::dyn_cast<llvm::ReturnInst>(&I))
      return Return->getReturnValue();
  return nullptr;
}

TEST(WordIdentityPass, ACarrySaveSumIsTheSumHoweverItDoubles) {
  llvm::LLVMContext Context;
  auto M = parsed(Context, R"(
define i32 @shifted(i32 %a, i32 %b) {
  %x = xor i32 %a, %b
  %n = and i32 %b, %a
  %d = shl i32 %n, 1
  %r = add i32 %d, %x
  ret i32 %r
}
define i8 @multiplied(i8 %a, i8 %b) {
  %x = xor i8 %b, %a
  %n = and i8 %a, %b
  %d = mul i8 2, %n
  %r = add i8 %x, %d
  ret i8 %r
}
define i64 @added(i64 %a, i64 %b) {
  %n = and i64 %a, %b
  %d = add i64 %n, %n
  %x = xor i64 %a, %b
  %r = add i64 %x, %d
  ret i64 %r
}
define <4 x i32> @lanes(<4 x i32> %a, <4 x i32> %b) {
  %x = xor <4 x i32> %a, %b
  %n = and <4 x i32> %a, %b
  %d = shl <4 x i32> %n, <i32 1, i32 1, i32 1, i32 1>
  %r = add <4 x i32> %x, %d
  ret <4 x i32> %r
}
)");
  ASSERT_TRUE(M);
  for (llvm::Function &F : *M) {
    SCOPED_TRACE(F.getName().str());
    llvm::Value *A = F.getArg(0), *B = F.getArg(1);
    EXPECT_TRUE(WordIdentityPass::fold(F));
    EXPECT_FALSE(llvm::verifyFunction(F, &llvm::errs()));
    EXPECT_TRUE(match(returned(F), m_c_Add(m_Specific(A), m_Specific(B))))
        << printed(F);
    // The words only the sum read are gone, and the sum keeps its name.
    EXPECT_EQ(opcodes(F, llvm::Instruction::Xor), 0u) << printed(F);
    EXPECT_EQ(opcodes(F, llvm::Instruction::And), 0u) << printed(F);
    EXPECT_EQ(returned(F)->getName(), "r");
  }
}

TEST(WordIdentityPass, AnAndTwoIdentitiesShareFoldsInEach) {
  llvm::LLVMContext Context;
  auto M = parsed(Context, R"(
define i32 @shared(i32 %a, i32 %b) {
  %n = and i32 %a, %b
  %x = xor i32 %a, %b
  %d = shl i32 %n, 1
  %s = add i32 %x, %d
  %o = or i32 %a, %b
  %t = add i32 %n, %o
  %r = mul i32 %t, %s
  ret i32 %r
}
)");
  ASSERT_TRUE(M);
  llvm::Function &F = *M->getFunction("shared");
  llvm::Value *A = F.getArg(0), *B = F.getArg(1);
  EXPECT_TRUE(WordIdentityPass::fold(F));
  EXPECT_FALSE(llvm::verifyFunction(F, &llvm::errs()));
  EXPECT_TRUE(match(returned(F), m_Mul(m_c_Add(m_Specific(A), m_Specific(B)),
                                       m_c_Add(m_Specific(A), m_Specific(B)))))
      << printed(F);
  for (const unsigned Opcode : {llvm::Instruction::And, llvm::Instruction::Or,
                                llvm::Instruction::Xor, llvm::Instruction::Shl})
    EXPECT_EQ(opcodes(F, Opcode), 0u) << printed(F);
}

TEST(WordIdentityPass, TheOrOfAPairPartitionsIntoItsAndAndXor) {
  llvm::LLVMContext Context;
  auto M = parsed(Context, R"(
define i16 @or_less_and(i16 %a, i16 %b) {
  %o = or i16 %a, %b
  %n = and i16 %b, %a
  %r = sub i16 %o, %n
  ret i16 %r
}
define i16 @or_less_xor(i16 %a, i16 %b) {
  %o = or i16 %a, %b
  %x = xor i16 %b, %a
  %r = sub i16 %o, %x
  ret i16 %r
}
define i16 @or_and_xor(i16 %a, i16 %b) {
  %o = or i16 %a, %b
  %x = xor i16 %b, %a
  %r = and i16 %x, %o
  ret i16 %r
}
)");
  ASSERT_TRUE(M);
  const auto Folded = [&](const char *Name) {
    llvm::Function &F = *M->getFunction(Name);
    EXPECT_TRUE(WordIdentityPass::fold(F)) << Name;
    EXPECT_FALSE(llvm::verifyFunction(F, &llvm::errs()));
    return &F;
  };
  llvm::Function *F = Folded("or_less_and");
  EXPECT_TRUE(match(returned(*F), m_c_Xor(m_Specific(F->getArg(0)),
                                          m_Specific(F->getArg(1)))))
      << printed(*F);
  F = Folded("or_less_xor");
  EXPECT_TRUE(match(returned(*F), m_c_And(m_Specific(F->getArg(0)),
                                          m_Specific(F->getArg(1)))))
      << printed(*F);
  // The XOR it equals is reused as it was, name and all.
  F = Folded("or_and_xor");
  EXPECT_EQ(returned(*F)->getName(), "x") << printed(*F);
  EXPECT_EQ(opcodes(*F, llvm::Instruction::Or), 0u) << printed(*F);
}

TEST(WordIdentityPass, OtherPairsAndOtherMultiplesStay) {
  llvm::LLVMContext Context;
  auto M = parsed(Context, R"(
define i32 @another_pair(i32 %a, i32 %b, i32 %c) {
  %x = xor i32 %a, %b
  %n = and i32 %a, %c
  %d = shl i32 %n, 1
  %r = add i32 %x, %d
  ret i32 %r
}
define i32 @quadrupled(i32 %a, i32 %b) {
  %x = xor i32 %a, %b
  %n = and i32 %a, %b
  %d = shl i32 %n, 2
  %r = add i32 %x, %d
  ret i32 %r
}
define i32 @undoubled(i32 %a, i32 %b) {
  %x = xor i32 %a, %b
  %n = and i32 %a, %b
  %r = add i32 %x, %n
  ret i32 %r
}
define i32 @and_less_or(i32 %a, i32 %b) {
  %o = or i32 %a, %b
  %n = and i32 %a, %b
  %r = sub i32 %n, %o
  ret i32 %r
}
)");
  ASSERT_TRUE(M);
  for (llvm::Function &F : *M) {
    SCOPED_TRACE(F.getName().str());
    const std::string Before = printed(F);
    EXPECT_FALSE(WordIdentityPass::fold(F));
    EXPECT_EQ(printed(F), Before);
  }
}

} // namespace
