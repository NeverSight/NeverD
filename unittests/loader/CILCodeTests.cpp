//===- CILCodeTests.cpp - Reading CIL -------------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading a method's CIL (ECMA-335 partition III): each instruction with
/// its operands, the stack height before it and its branch targets, from
/// the fixture a C# compiler built (unittests/Inputs/cil), and code made
/// ill-formed in a copy of it.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/loader/CIL/CILCode.h"
#include "neverd/loader/CIL/CILMetadata.h"
#include "neverd/loader/CIL/CILNames.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace neverd::cil;

namespace {

std::vector<uint8_t> fixture() {
  const auto Path = std::filesystem::path(__FILE__).parent_path() /
                    "../Inputs/cil/Methods.dll";
  auto Buffer = llvm::MemoryBuffer::getFile(Path.string(), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer)
    return {};
  const llvm::StringRef Bytes = (*Buffer)->getBuffer();
  return std::vector<uint8_t>(Bytes.begin(), Bytes.end());
}

/// The token of the fixture's method or member \p Name (`Type::Method`):
/// its MethodDef, else its MemberRef, else 0.
uint32_t token(llvm::StringRef Name) {
  const std::vector<uint8_t> Bytes = fixture();
  auto M = readMetadata(Bytes);
  if (!M) {
    llvm::consumeError(M.takeError());
    return 0;
  }
  for (const auto [Of, Tag] : {std::pair(Table::MethodDef, 0x06000000u),
                               std::pair(Table::MemberRef, 0x0A000000u)})
    for (uint32_t R = 1; R <= M->rows(Of); ++R)
      if (tokenName(*M, Tag | R) == Name)
        return Tag | R;
  return 0;
}

// The fixture's MethodDef rows the tests read.
const uint32_t Add = token("L::Add") & 0xFFFFFF,
               Pick = token("L::Pick") & 0xFFFFFF,
               Sum = token("L::Sum") & 0xFFFFFF,
               Hello = token("L::Hello") & 0xFFFFFF;

/// Why reading method \p Row of \p Bytes fails, or empty when it does not.
std::string failure(const std::vector<uint8_t> &Bytes, uint32_t Row) {
  auto M = readMetadata(Bytes);
  if (!M)
    return llvm::toString(M.takeError());
  auto Code = readMethodCode(*M, Row);
  if (Code)
    return {};
  return llvm::toString(Code.takeError());
}

/// \p Bytes with method \p Row's code byte \p At set to \p Value.
std::vector<uint8_t> patched(std::vector<uint8_t> Bytes, uint32_t Row,
                             size_t At, uint8_t Value) {
  auto M = readMetadata(Bytes);
  if (!M) {
    llvm::consumeError(M.takeError());
    return {};
  }
  auto Body = M->methodBody(M->cell(Table::MethodDef, Row, 0));
  if (!Body) {
    llvm::consumeError(Body.takeError());
    return {};
  }
  Bytes[Body->CodeOffset + At] = Value;
  return Bytes;
}

} // namespace

TEST(CILCode, DocumentBudgetStopsBeforeReadingAnotherBody) {
  const auto Bytes = fixture();
  auto M = readMetadata(Bytes);
  ASSERT_TRUE(bool(M)) << llvm::toString(M.takeError());
  neverd::VMInstructionBudget Budget{4};
  auto Exact = readMethodCode(*M, Add, &Budget);
  ASSERT_TRUE(bool(Exact)) << llvm::toString(Exact.takeError());
  EXPECT_EQ(Budget.Remaining, 0u);
  EXPECT_FALSE(Budget.Exceeded);
  auto Extra = readMethodCode(*M, Pick, &Budget);
  ASSERT_FALSE(bool(Extra));
  EXPECT_TRUE(Budget.Exceeded);
  EXPECT_NE(llvm::toString(Extra.takeError()).find("instruction budget"),
            std::string::npos);
}

TEST(CILCode, ReadsInstructionsHeightsAndBranchTargets) {
  const std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  auto M = readMetadata(Bytes);
  ASSERT_TRUE(bool(M)) << llvm::toString(M.takeError());
  ASSERT_TRUE(Add && Pick && Sum && Hello);

  // switch: five targets after it, the default a branch past them.
  auto Switch = readMethodCode(*M, Pick);
  ASSERT_TRUE(bool(Switch)) << llvm::toString(Switch.takeError());
  EXPECT_EQ(Switch->CodeSize, 42u);
  ASSERT_EQ(Switch->Instructions.size(), 13u);
  const Instruction &Table = Switch->Instructions[1];
  EXPECT_EQ(opcodeName(Table.Code), "switch");
  EXPECT_EQ(Table.Height, 1u);
  EXPECT_EQ(Table.Targets,
            (std::vector<uint32_t>{0x1C, 0x1F, 0x22, 0x28, 0x25}));
  EXPECT_EQ(opcodeName(Switch->Instructions[2].Code), "br.s");
  EXPECT_EQ(Switch->Instructions[2].Integer, 0x28);
  for (uint32_t Target : Table.Targets)
    EXPECT_TRUE(Switch->at(Target)) << Target;
  EXPECT_FALSE(Switch->at(0x1D));

  // A loop: a forward branch to its test, a backward branch to its body,
  // the height each instruction starts at.
  auto Loop = readMethodCode(*M, Sum);
  ASSERT_TRUE(bool(Loop)) << llvm::toString(Loop.takeError());
  ASSERT_EQ(Loop->Locals.size(), 2u);
  const Instruction *Back = nullptr;
  for (const Instruction &I : Loop->Instructions)
    if (opcodeName(I.Code) == "blt.s")
      Back = &I;
  ASSERT_TRUE(Back);
  EXPECT_EQ(Back->Offset, 0x10u);
  EXPECT_EQ(Back->Height, 2u);
  EXPECT_EQ(Back->Integer, 6);
  EXPECT_EQ(Loop->Instructions[*Loop->at(6)].Height, 0u);

  // Tokens: a user string and another assembly's method.
  auto Call = readMethodCode(*M, Hello);
  ASSERT_TRUE(bool(Call)) << llvm::toString(Call.takeError());
  ASSERT_EQ(Call->Instructions.size(), 3u);
  EXPECT_EQ(Call->Instructions[0].Token, 0x70000001u);
  EXPECT_EQ(Call->Instructions[1].Token, token("System.Console::WriteLine"));
  EXPECT_EQ(listMethod(*M, *Call), "IL_0000: ldstr \"hello, CIL\"\n"
                                   "IL_0005: call System.Console::WriteLine\n"
                                   "IL_000A: ret\n");
}

TEST(CILCode, IllFormedCodeFailsClearly) {
  const std::vector<uint8_t> Bytes = fixture();
  ASSERT_FALSE(Bytes.empty());
  EXPECT_TRUE(failure(Bytes, Add).empty());
  // An opcode CIL does not have.
  {
    const std::string Why = failure(patched(Bytes, Add, 2, 0xA6), Add);
    EXPECT_NE(Why.find("is not CIL"), std::string::npos) << Why;
  }
  // add with one value on the stack: ldarg.0 is a nop.
  {
    const std::string Why = failure(patched(Bytes, Add, 0, 0x00), Add);
    EXPECT_NE(Why.find("IL_"), std::string::npos) << Why;
  }
  // Control falling off the code's end: ret is a nop.
  {
    const std::string Why = failure(patched(Bytes, Add, 3, 0x00), Add);
    EXPECT_FALSE(Why.empty());
  }
  // A branch into the middle of an instruction: br.s to IL_001D, inside
  // ldc.i4.s 10.
  {
    const std::string Why = failure(patched(Bytes, Pick, 0x1B, 0x01), Pick);
    EXPECT_FALSE(Why.empty());
  }
}
