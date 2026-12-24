//===- CloneModuleTests.cpp - Copies of lifted LLVM modules ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/support/CloneModule.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <string>

namespace {

std::string textOf(const llvm::Module &Module) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  Module.print(OS, nullptr);
  return Text;
}

/// Functions that name each other's blocks both ways, by an address and by a
/// number computed from one, and an object that names a block too.
constexpr char Blocks[] = R"(
@table = global [2 x ptr] [ptr blockaddress(@later, %resume), ptr blockaddress(@first, %own)]

define i64 @first(i1 %c) {
entry:
  br i1 %c, label %own, label %out
own:
  ret i64 ptrtoint (ptr blockaddress(@first, %own) to i64)
out:
  %p = select i1 %c, ptr blockaddress(@later, %resume), ptr blockaddress(@later, %end)
  %n = ptrtoint ptr %p to i64
  %s = add i64 %n, ptrtoint (ptr blockaddress(@later, %resume) to i64)
  ret i64 %s
}

define i64 @later(i1 %c) {
entry:
  br i1 %c, label %resume, label %end
resume:
  ret i64 ptrtoint (ptr blockaddress(@later, %resume) to i64)
end:
  ret i64 ptrtoint (ptr blockaddress(@first, %own) to i64)
}
)";

TEST(CloneModule, AFunctionMayNameABlockOfALaterOne) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  const std::unique_ptr<llvm::Module> Module =
      llvm::parseAssemblyString(Blocks, Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  const std::string Text = textOf(*Module);

  llvm::ValueToValueMapTy Values;
  const std::unique_ptr<llvm::Module> Copy =
      neverd::cloneModule(*Module, Values);
  ASSERT_TRUE(Copy);
  EXPECT_FALSE(llvm::verifyModule(*Copy, &llvm::errs()));
  // Each address is one of a block of the copy, and the source keeps its own.
  EXPECT_EQ(textOf(*Copy), Text);
  EXPECT_EQ(textOf(*Module), Text);
  for (const llvm::Function &Function : *Module)
    for (const llvm::BasicBlock &Block : Function) {
      const auto *Image = llvm::cast<llvm::BasicBlock>(Values.lookup(&Block));
      EXPECT_EQ(Image->getParent(), Copy->getFunction(Function.getName()));
      EXPECT_EQ(Image->hasAddressTaken(), Block.hasAddressTaken());
    }

  EXPECT_EQ(textOf(*neverd::cloneModule(*Copy)), Text);
}

} // namespace
