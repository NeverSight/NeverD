//===- WasmCodeTests.cpp - Reading WebAssembly function code --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reading and validating a WebAssembly function's instructions: operand
/// heights, blocks and branch targets, dead code, and clear failures.
//===----------------------------------------------------------------------===//

#include "WasmModuleWriter.h"
#include "gtest/gtest.h"

#include "neverd/loader/Wasm/WasmCode.h"

#include "llvm/Support/Error.h"

using namespace neverd::wasm;
using namespace wasm_test;

namespace {

/// A module of one function of type (i32 i32) -> i32 and \p Code.
Bytes withCode(const Bytes &Code, std::initializer_list<Bytes> Locals = {}) {
  return header() +
         section(1,
                 vec({Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}})})) +
         section(3, vec({{0x00}})) + section(5, vec({{0x00, 0x01}})) +
         section(10, vec({body(Locals, Code)}));
}

llvm::Expected<FunctionCode> read(const Bytes &Module) {
  auto M = parseModule(Module);
  if (!M)
    return M.takeError();
  return readFunctionCode(*M, Module, 0);
}

std::string failure(const Bytes &Module) {
  auto Code = read(Module);
  return Code ? std::string() : llvm::toString(Code.takeError());
}

TEST(WasmCode, DocumentBudgetDoesNotCountTheImplicitOuterBlock) {
  const auto File = withCode({0x20, 0, End});
  auto M = parseModule(File);
  ASSERT_TRUE(bool(M)) << llvm::toString(M.takeError());
  neverd::VMInstructionBudget Budget{3};
  auto First = readFunctionCode(*M, File, 0, &Budget);
  ASSERT_TRUE(bool(First)) << llvm::toString(First.takeError());
  EXPECT_EQ(Budget.Remaining, 1u);
  EXPECT_FALSE(Budget.Exceeded);
  auto Extra = readFunctionCode(*M, File, 0, &Budget);
  ASSERT_FALSE(bool(Extra));
  EXPECT_TRUE(Budget.Exceeded);
  EXPECT_NE(llvm::toString(Extra.takeError()).find("instruction budget"),
            std::string::npos);
}

TEST(WasmCode, ReadsHeightsBlocksAndBranchTargets) {
  // block (result i32)        ;; 1
  //   local.get 0             ;; 2
  //   local.get 1             ;; 3
  //   br_if 0                 ;; 4: leaves the block with local 0
  //   drop                    ;; 5
  //   i32.const 7             ;; 6
  // end                       ;; 7
  // end                       ;; 8
  const Bytes Module = withCode({0x02, I32, 0x20, 0x00, 0x20, 0x01, 0x0D, 0x00,
                                 0x1A, 0x41, 0x07, End, End});
  auto Code = read(Module);
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  ASSERT_EQ(Code->Instructions.size(), 9u);
  EXPECT_EQ(Code->Locals.size(), 2u);
  EXPECT_EQ(Code->MaxHeight, 2u);
  const auto &I = Code->Instructions;
  EXPECT_EQ(I[1].Code, 0x02u);
  EXPECT_EQ(I[1].Type.Results, std::vector<ValueType>{ValueType::I32});
  EXPECT_EQ(I[1].End, 7u);
  EXPECT_EQ(I[4].Code, 0x0Du);
  EXPECT_EQ(I[4].Height, 2u);
  EXPECT_EQ(I[4].Block, 1u);
  EXPECT_EQ(I[7].Block, 1u);
  EXPECT_EQ(I[8].Block, 0u);
  EXPECT_EQ(I[0].End, 8u);
  EXPECT_FALSE(I[5].Dead);
  EXPECT_EQ(opcodeName(I[6].Code), "i32.const");
  EXPECT_EQ(I[6].Constant, 7u);
}

TEST(WasmCode, ShuffleLanesAndShiftTypes) {
  const Bytes V = Bytes{0x20, 0, 0xFD, 0x11};
  const Bytes Mask{0xFD, 0x0D, 31, 1,  2,  3,  4,  5,  6,
                   7,    8,    9,  10, 11, 12, 13, 14, 15};
  const Bytes Extract{0xFD, 0x1B, 3, End};
  auto Code =
      read(withCode(V + V + Mask + Bytes{0x41, 32, 0xFD, 0xAB, 1} + Extract));
  ASSERT_TRUE(bool(Code));
  EXPECT_EQ(Code->Instructions[5].vectorWord(0), 0x0302011Fu);
  EXPECT_EQ(Code->Instructions[5].vectorWord(3), 0x0F0E0D0Cu);
  EXPECT_EQ(Code->Instructions[7].Code, 0xFDABu);
  EXPECT_EQ(Code->Instructions[8].Operand, ValueType::I32);
  Bytes Invalid = Mask;
  Invalid.back() = 32;
  EXPECT_FALSE(failure(withCode(V + V + Invalid + Extract)).empty());
  EXPECT_FALSE(failure(withCode(V + Mask + Extract)).empty());
  EXPECT_FALSE(
      failure(withCode(V + V + Bytes{0xFD, 0xAB, 1} + Extract)).empty());
  EXPECT_FALSE(failure(withCode(V + Bytes{0xFD, 0x1F, 1, End})).empty());
  EXPECT_FALSE(failure(withCode(V + Bytes{0xFD, 0x1B, 4, End})).empty());
  EXPECT_FALSE(failure(withCode(V + V + Bytes{0xFD, 0x52} + Extract)).empty());
}

TEST(WasmCode, VectorStoreLaneChecksRangeAndAddress) {
  const Bytes V{0x20, 0, 0xFD, 0x11};
  const Bytes A{0x20, 1}, Tail{0x20, 0, End};
  auto Code = read(withCode(A + V + Bytes{0xFD, 0x5B, 3, 17, 1} + Tail));
  ASSERT_TRUE(bool(Code));
  EXPECT_EQ(Code->Instructions[4].Lane, 1);
  EXPECT_EQ(Code->Instructions[4].Constant, 17u);
  EXPECT_EQ(Code->Instructions[5].Height, 0u);
  for (Bytes Bad : {Bytes{0xFD, 0x5B, 4, 0, 0}, Bytes{0xFD, 0x5B, 3, 0, 2},
                    Bytes{0xFD, 0x5A, 3, 0, 0}, Bytes{0xFD, 0x5A, 2, 0, 4}})
    EXPECT_FALSE(failure(withCode(A + V + Bad + Tail)).empty());
  EXPECT_FALSE(
      failure(withCode(V + A + Bytes{0xFD, 0x5B, 3, 0, 0} + Tail)).empty());
}

TEST(WasmCode, VectorLaneTypesAndWidth) {
  const Bytes Get{0x20, 0};
  const Bytes Splat = Get + Bytes{0xFD, 0x11};
  const Bytes Replace = Get + Bytes{0xFD, 0x1C, 1};
  const Bytes Load{0xFD, 0x56, 2, 16, 3};
  const Bytes Tail{0x1A, 0x20, 1, End};
  auto Code = read(withCode(Get + Splat + Replace + Load + Tail));
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  const auto &I = Code->Instructions;
  ASSERT_EQ(I.size(), 10u);
  EXPECT_EQ(I[3].Operand, ValueType::V128);
  EXPECT_EQ(I[5].Lane, 1u);
  EXPECT_EQ(I[6].Height, 2u);
  EXPECT_EQ(I[6].Lane, 3u);
  EXPECT_EQ(I[6].Align, 2u);
  EXPECT_EQ(I[6].Constant, 16u);
  EXPECT_EQ(I[7].Height, 1u);
  EXPECT_FALSE(failure(withCode(Splat + Load + Tail)).empty());
  EXPECT_FALSE(failure(withCode(Get + Get + Load + Tail)).empty());
  EXPECT_FALSE(failure(withCode(Splat + Splat + Replace + Tail)).empty());
  for (Bytes Bad : {Bytes{0xFD, 0x56, 3, 0, 1}, Bytes{0xFD, 0x56, 0, 0, 4},
                    Bytes{0xFD, 0x56, 0, 0}})
    EXPECT_FALSE(failure(withCode(Get + Splat + Bad + Tail)).empty());
}

TEST(WasmCode, VectorMemoryLanesUseTheirOwnWidthAndStackEffect) {
  const Bytes Address{0x20, 0}, Value{0x20, 0, 0xfd, 0x11};
  for (uint8_t Size = 0; Size < 4; ++Size) {
    const uint8_t Lane = uint8_t((16 >> Size) - 1);
    for (bool Load : {true, false}) {
      const auto Op = uint8_t((Load ? 0x54 : 0x58) + Size);
      const auto Tail = Load ? Bytes{0xfd, 0x1b, 3, End} : Address + Bytes{End};
      auto Input = [&](uint8_t Align, uint8_t L) {
        return withCode(Address + Value + Bytes{0xfd, Op, Align, 0, L} + Tail);
      };
      auto Code = read(Input(Size, Lane));
      ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
      const auto &Access = Code->Instructions[4];
      EXPECT_EQ(Access.PushesValue, Load);
      EXPECT_EQ(Access.AccessBytes, 1u << Size);
      EXPECT_EQ(Access.Lane, Lane);
      EXPECT_FALSE(failure(Input(Size + 1, Lane)).empty());
      EXPECT_FALSE(failure(Input(Size, Lane + 1)).empty());
    }
  }
}

TEST(WasmCode, VectorZeroLoadsUseOnlyTheSourceWidth) {
  const Bytes Get{0x20, 0}, Extract{0xFD, 0x1B, 3, End};
  for (uint8_t Op : {0x07, 0x08, 0x09, 0x0a, 0x5C, 0x5D}) {
    const uint8_t Align = Op < 0x5C ? Op - 7 : Op == 0x5C ? 2 : 3;
    auto Code = read(withCode(Get + Bytes{0xFD, Op, Align, 0x83, 1} + Extract));
    ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
    const auto &I = Code->Instructions;
    ASSERT_EQ(I.size(), 5u);
    EXPECT_EQ(I[2].Operand, ValueType::V128);
    EXPECT_EQ(I[2].Height, 1u);
    EXPECT_EQ(I[2].Constant, 131u);
    EXPECT_EQ(I[2].AccessBytes, 1u << Align);
    EXPECT_EQ(I[2].Size, 5u);
    EXPECT_EQ(I[3].Height, 1u);
    EXPECT_EQ(I[3].Lane, 3u);
    EXPECT_FALSE(failure(withCode(Get + Bytes{0xFD, Op, uint8_t(Align + 1), 0} +
                                  Extract))
                     .empty());
    EXPECT_FALSE(failure(withCode({0x20, 0, 0xFD, Op, 0, 0x80})).empty());
    EXPECT_FALSE(
        failure(withCode(Bytes{0x42, 0, 0xFD, Op, 0, 0} + Extract)).empty());
    EXPECT_FALSE(failure(withCode(Bytes{0xFD, Op, 0, 0} + Extract)).empty());
  }
}

TEST(WasmCode, VectorConstantsAndMemoryTransport) {
  const Bytes V{0xFD, 0x0C, 0, 1,  2,  3,  4,  5,  6,
                7,    8,    9, 10, 11, 12, 13, 14, 15};
  const Bytes Store{0xFD, 0x0B, 4, 23};
  const Bytes Get{0x20, 0};
  auto Code = read(withCode(Get + V + Store + Get + Get + Bytes{0xFD, 0, 0, 1} +
                            Store + Get + Bytes{End}));
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  const auto &I = Code->Instructions;
  ASSERT_EQ(I.size(), 10u);
  EXPECT_EQ(I[2].Constant, 0x0706050403020100ULL);
  EXPECT_EQ(I[2].ConstantHigh, 0x0F0E0D0C0B0A0908ULL);
  EXPECT_EQ(I[2].Size, 18u);
  EXPECT_EQ(I[3].Height, 2u);
  EXPECT_EQ(I[3].Align, 4u);
  EXPECT_EQ(I[6].Operand, ValueType::V128);
  EXPECT_EQ(I[6].Constant, 1u);
  EXPECT_EQ(I[7].Height, 2u);
  EXPECT_FALSE(failure(withCode(Get + Get + Store + Get + Bytes{End})).empty());
  EXPECT_FALSE(failure(withCode({0xFD, 0x0C, End})).empty());
}

TEST(WasmCode, ATypeIndexBlockTakesAndLeavesItsValues) {
  // block (type 1: i32 -> i32 i32) takes local 0 and leaves it and local 1,
  // which i32.add sums: the index starts at the block type's first byte.
  const Bytes Module =
      header() +
      section(1, vec({Bytes{FuncType} + vec({{I32}, {I32}}) + vec({{I32}}),
                      Bytes{FuncType} + vec({{I32}}) + vec({{I32}, {I32}})})) +
      section(3, vec({{0x00}})) +
      section(10, vec({body({}, {0x20, 0x00, 0x02, 0x01, 0x20, 0x01, End, 0x6A,
                                 End})}));
  auto Code = read(Module);
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  // The function's own block first, then each instruction.
  const auto &I = Code->Instructions;
  ASSERT_EQ(I.size(), 7u);
  EXPECT_EQ(I[2].Code, 0x02u);
  EXPECT_EQ(I[2].Type.Params, std::vector<ValueType>{ValueType::I32});
  EXPECT_EQ(I[2].Type.Results,
            (std::vector<ValueType>{ValueType::I32, ValueType::I32}));
  EXPECT_EQ(I[3].Code, 0x20u);
  EXPECT_EQ(I[3].Index, 1u);
  EXPECT_EQ(I[3].Height, 1u);
  EXPECT_EQ(I[5].Code, 0x6Au);
  EXPECT_EQ(I[5].Height, 2u);
}

TEST(WasmCode, LegacyExceptionBlocksAndActiveHandlers) {
  // try (result i32); try (result i32); i32.const 5; throw 0; delegate 0
  // catch 0; catch_all; block; rethrow 1; end; unreachable; end; end
  const Bytes Module =
      header() +
      section(1, vec({{FuncType, 0, 1, I32}, {FuncType, 1, I32, 0}})) +
      section(3, vec({{0}})) + section(13, vec({{0, 1}})) +
      section(10, vec({body({}, {0x06, I32,  0x06, I32, 0x41, 5,    8,
                                 0,    0x18, 0,    7,   0,    0x19, 2,
                                 0x40, 9,    1,    End, 0,    End,  End})}));
  auto Code = read(Module);
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  const auto &I = Code->Instructions;
  ASSERT_EQ(I.size(), 14u);
  EXPECT_EQ(I[1].Targets, (std::vector<uint32_t>{6, 7}));
  EXPECT_EQ(I[1].End, 12u);
  EXPECT_EQ(I[2].End, 5u);
  EXPECT_EQ(I[5].Targets, std::vector<uint32_t>{1});
  EXPECT_EQ(I[5].Block, 2u);
  EXPECT_EQ(I[7].Height, 1u);
  EXPECT_EQ(I[8].Height, 0u);
  EXPECT_EQ(I[9].Block, 1u);
  EXPECT_EQ(I[9].Targets, std::vector<uint32_t>{7});
  EXPECT_TRUE(I[10].Dead);
  EXPECT_EQ(I[13].Height, 1u);
}

TEST(WasmCode, RejectsInvalidLegacyExceptionOperandsAndArms) {
  const auto Tagged = [](Bytes Code) {
    return header() +
           section(1, vec({{FuncType, 0, 1, I32}, {FuncType, 1, I32, 0}})) +
           section(3, vec({{0}})) + section(13, vec({{0, 1}})) +
           section(10, vec({body({}, Code + Bytes{End})}));
  };
  for (const auto &Code : std::vector<Bytes>{
           {0x08, 0},
           {0x41, 1, 0x08, 1},
           {0x07, 0},
           {0x19},
           {0x09, 0},
           {0x06, I32, 0x41, 1, 0x07, 1, End},
           {0x06, I32, 0x41, 1, 0x18, 1},
           {0x06, I32, 0x41, 1, 0x19, 0x09, 1, End},
           {0x06, I32, 0x41, 1, 0x19, 0x41, 1, 0x19, 0x41, 1, End},
           {0x06, I32, 0x41, 1, 0x19, 0x41, 1, 0x18, 0},
           {0x06, I32, 0x42, 1, 0x19, 0x41, 1, End},
           {0, 0x06, 0x40, 0x09, 0, End},
           {0x0a},
           {0x1f, 0x40, 0, End}})
    EXPECT_FALSE(failure(Tagged(Code)).empty());
  const Bytes Types =
      header() +
      section(1, vec({{FuncType, 0, 1, I32}, {FuncType, 1, I32, 0}}));
  const Bytes Body =
      section(3, vec({{0}})) + section(10, vec({body({}, {0x41, 1, End})}));
  EXPECT_NE(
      failure(Types +
              section(2, vec({name("env") + name("tag") + Bytes{4, 0, 0}})) +
              Body)
          .find("tag"),
      std::string::npos);
  EXPECT_NE(failure(Types + section(3, vec({{0}})) +
                    section(13, vec({{0, 0}})) +
                    section(10, vec({body({}, {0x41, 1, End})})))
                .find("tag"),
            std::string::npos);
}

TEST(WasmCode, CodeAfterABranchIsDeadAndAnyType) {
  // return, then an i64 add of nothing: unreachable code needs no operands.
  auto Code = read(withCode({0x20, 0x00, 0x0F, 0x7C, 0x1A, 0x41, 0x00, End}));
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  EXPECT_FALSE(Code->Instructions[2].Dead);
  EXPECT_TRUE(Code->Instructions[3].Dead);
  EXPECT_TRUE(Code->Instructions[4].Dead);
}

TEST(WasmCode, BranchTablesNameEachTargetsBlock) {
  // block block local.get 0 br_table 0 1 1 end end i32.const 0 end
  auto Code = read(withCode({0x02, 0x40, 0x02, 0x40, 0x20, 0x00, 0x0E, 0x02,
                             0x00, 0x01, 0x01, End, End, 0x41, 0x00, End}));
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  const Instruction &Table = Code->Instructions[4];
  EXPECT_EQ(Table.Targets, (std::vector<uint32_t>{2, 1, 1}));
}

TEST(WasmCode, IllTypedAndUnreadCodeFailClearly) {
  // i32.add of an i32 and an i64.
  EXPECT_NE(failure(withCode({0x20, 0x00, 0x42, 0x01, 0x6A, End}))
                .find("takes i32, not i64"),
            std::string::npos);
  // i32.add of one operand.
  EXPECT_NE(failure(withCode({0x20, 0x00, 0x6A, End})).find("needs an operand"),
            std::string::npos);
  // A block that leaves a value it does not declare.
  EXPECT_NE(failure(withCode({0x02, 0x40, 0x41, 0x01, End, 0x20, 0x00, End}))
                .find("does not declare"),
            std::string::npos);
  // A branch to a label that is not open.
  EXPECT_NE(failure(withCode({0x0C, 0x05, End})).find("label 5"),
            std::string::npos);
  // i8x16.add, atomic.notify and tail calls remain unsupported.
  EXPECT_NE(failure(withCode({0xFD, 0x6E, End})).find("SIMD"),
            std::string::npos);
  EXPECT_NE(failure(withCode({0xFE, 0x00, End})).find("threads"),
            std::string::npos);
  EXPECT_NE(failure(withCode({0x12, 0x00, End})).find("tail call"),
            std::string::npos);
  // A local the function does not have.
  EXPECT_NE(failure(withCode({0x20, 0x05, End})).find("local 5 of 2"),
            std::string::npos);
  // Code past the function's last end.
  EXPECT_NE(failure(withCode({0x20, 0x00, End, 0x01, End})).find("follows"),
            std::string::npos);
}

TEST(WasmCode, AtomicWidthsAndNaturalAlignment) {
  const Bytes Args{0x20, 0, 0x20, 1};
  auto Code = read(withCode(Args + Bytes{0xFE, 0x25, 2, 12, End}));
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  const auto &Rmw = Code->Instructions[3];
  EXPECT_EQ(Rmw.Atomic, AtomicOp::Sub);
  EXPECT_EQ(opcodeName(Rmw.Code), "i32.atomic.rmw.sub");
  EXPECT_EQ(Rmw.Align, 2u);
  EXPECT_EQ(Rmw.Height, 2u);
  EXPECT_EQ(Rmw.Constant, 12u);
  EXPECT_EQ(Code->Instructions[4].Height, 1u);
  EXPECT_NE(failure(withCode(Args + Bytes{0xFE, 0x25, 1, 0, End}))
                .find("natural alignment"),
            std::string::npos);
  EXPECT_FALSE(failure(withCode(Args + Bytes{0xFE, 0x25, 3, 0, End})).empty());
  // Wrong value width, missing desired operand, and truncated memarg.
  EXPECT_FALSE(failure(withCode(Args + Bytes{0xFE, 0x26, 3, 0, End})).empty());
  EXPECT_FALSE(failure(withCode(Args + Bytes{0xFE, 0x48, 2, 0, End})).empty());
  EXPECT_FALSE(failure(withCode(Args + Bytes{0xFE, 0x25, 2})).empty());
}

TEST(WasmCode, BitwiseAtomicsRequireTheOperandsAndWidthOfTheirVariant) {
  const Bytes Args{0x20, 0, 0x20, 1};
  for (uint8_t C : {0x2c, 0x33, 0x3a}) {
    auto R = read(withCode(Args + Bytes{0xfe, C, 2, 12, End}));
    ASSERT_TRUE(bool(R)) << llvm::toString(R.takeError());
    EXPECT_EQ(R->Instructions[3].AccessBytes, 4u);
    EXPECT_FALSE(failure(withCode(Args + Bytes{0xfe, C, 1, 0, End})).empty());
    EXPECT_FALSE(failure(withCode({0x20, 0, 0xfe, C, 2, 0, End})).empty());
  }
  EXPECT_FALSE(
      failure(withCode({0x20, 0, 0xfd, 0x11, 0xfd, 0x1d, 2, 0xa7, End}))
          .empty());
  EXPECT_FALSE(
      failure(withCode({0x20, 0, 0xfd, 0x09, 3, 0, 0xfd, 0x1b, 0, End}))
          .empty());
}

TEST(WasmCode, MemoryAccessesTakeTheirAlignmentAndOffset) {
  // i32.load offset=16 align=4 of local 0, then i64.load8_u.
  auto Code = read(withCode({0x20, 0x00, 0x28, 0x02, 0x10, 0x20, 0x01, 0x31,
                             0x00, 0x00, 0xA7, 0x6A, End}));
  ASSERT_TRUE(bool(Code)) << llvm::toString(Code.takeError());
  EXPECT_EQ(Code->Instructions[2].Align, 2u);
  EXPECT_EQ(Code->Instructions[2].Constant, 16u);
  EXPECT_EQ(Code->Instructions[4].Operand, ValueType::I64);
  // An alignment wider than the access is invalid.
  EXPECT_NE(failure(withCode({0x20, 0x00, 0x2D, 0x01, 0x00, End}))
                .find("more than its 1 bytes"),
            std::string::npos);
}

} // namespace
