//===- MedLLVMShiftTests.cpp - Scalar shift widths ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file Checks scalar shift widths and counts through MedIR folding, LLVM
/// emission, and the two recompiled C projections.
///
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/NdOps.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedScalarShapes.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/CloneModule.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/IR/Argument.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <initializer_list>
#include <string>

namespace {
using namespace neverd;

struct Row {
  uint64_t Value, Count, Left, Right, Arithmetic;
};

struct Widths {
  uint16_t ValueBytes, CountBytes, ResultBytes;
};

// Shift one byte first. A wider output only zero-extends those eight bits.
constexpr Row ByteCases[] = {{0x81, 0, 0x81, 0x81, 0x81},
                             {0x81, 1, 2, 0x40, 0xc0},
                             {0x81, 7, 0x80, 1, 0xff},
                             {0x81, 8, 0, 0, 0xff},
                             {0x81, 9, 0, 0, 0xff},
                             {0x81, 256, 0, 0, 0xff},
                             {0x81, UINT64_MAX, 0, 0, 0xff},
                             {0x7f, 1, 0xfe, 0x3f, 0x3f},
                             {0x7f, 8, 0, 0, 0},
                             {0x7f, 256, 0, 0, 0}};

// Start at LowIR so the same operands reach either the MedIR constant
// folder or the LLVM emitter, depending on where the count becomes known.
MedFunc shiftFunction(Arch Architecture, BinaryFormat Format, NdOp Code,
                      Widths W, const Row *Constants = nullptr) {
  const auto &TRI = getTargetRegInfo(Architecture);
  const auto Result = NdVar::tmp(0x100, W.ResultBytes);
  const auto Return = NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "shift_width";
  auto &Block = Low.Blocks.emplace_back();
  Block.Id = 0;
  Block.StartAddr = Low.Entry;
  auto Add = [&](NdOp Opcode, NdVar Output,
                 std::initializer_list<NdVar> Inputs) {
    auto &Op = Block.Ops.emplace_back();
    Op.Addr = Block.StartAddr + 4 * (Block.Ops.size() - 1);
    Op.Opcode = Opcode;
    Op.Output = Output;
    for (auto Input : Inputs)
      Op.addInput(Input);
  };
  if (Constants) {
    Add(Code, Result,
        {NdVar::scalar(Constants->Value, W.ValueBytes),
         NdVar::scalar(Constants->Count, W.CountBytes)});
  } else {
    const auto Args = TRI.integerArgumentLayout(Format).Registers;
    auto Argument = [&](unsigned Index, uint16_t Size) {
      const auto Reg = NdVar::reg(Args[Index], 8);
      if (Size == 8)
        return Reg;
      const auto Part = NdVar::tmp(0x108 + 8 * Index, Size);
      Add(NdOp::SUBBYTES, Part, {Reg, NdVar::scalar(0, 4)});
      return Part;
    };
    const auto Value = Argument(1, W.ValueBytes);
    const auto Count = Argument(0, W.CountBytes);
    Add(Code, Result, {Value, Count});
  }
  Add(NdOp::INT_ZEXT, Return, {Result});
  Add(NdOp::RETURN, {}, {Return});
  Block.EndAddr = Block.Ops.back().Addr + 4;
  return LowToMedConverter().convert(Low, Architecture, Format);
}

void checkResult(llvm::Module &M, const MedFunc &F, NdOp Code, const Row &R) {
  const auto Result = Pipeline::optimizeOrPromoteModule(M);
  ASSERT_EQ(Result.Stop, OptimizationStopReason::Stable) << Result.Diagnostic;
  ASSERT_TRUE(Result.Diagnostic.empty()) << Result.Diagnostic;
  ASSERT_FALSE(llvm::verifyModule(M, &llvm::errs()));
  auto *Fn = M.getFunction(F.Name);
  ASSERT_NE(Fn, nullptr);
  ASSERT_EQ(Fn->size(), 1u);
  auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(Fn->front().getTerminator());
  ASSERT_NE(Ret, nullptr);
  auto *Value =
      llvm::dyn_cast_or_null<llvm::ConstantInt>(Ret->getReturnValue());
  ASSERT_NE(Value, nullptr);
  const auto Expected = Code == NdOp::INT_LEFT    ? R.Left
                        : Code == NdOp::INT_RIGHT ? R.Right
                                                  : R.Arithmetic;
  EXPECT_EQ(Value->getZExtValue(), Expected);
}

void checkShift(Arch Architecture, BinaryFormat Format, NdOp Code, Widths W,
                llvm::ArrayRef<Row> Rows) {
  SCOPED_TRACE(testing::Message()
               << unsigned(Architecture) << ":" << unsigned(Format) << ":"
               << unsigned(Code) << ":" << W.ValueBytes << ":" << W.CountBytes
               << ":" << W.ResultBytes);
  const auto F = shiftFunction(Architecture, Format, Code, W);
  ASSERT_FALSE(F.SkippedSSA);
  ASSERT_TRUE(verifyMedFunc(F, "shift_width"));
  ASSERT_EQ(F.Blocks.size(), 1u);
  const auto &Ops = F.Blocks.front().Ops;
  const auto Shift = llvm::find_if(
      Ops, [&](const MedOp &Op) { return !Op.Dead && Op.Opcode == Code; });
  ASSERT_NE(Shift, Ops.end());
  ASSERT_EQ(Shift->NumInputs, 2);
  ASSERT_EQ(Shift->Inputs[0].Size, W.ValueBytes);
  ASSERT_EQ(Shift->Inputs[1].Size, W.CountBytes);
  ASSERT_EQ(Shift->Output.Size, W.ResultBytes);
  ASSERT_FALSE(Shift->Inputs[0].isConst());
  ASSERT_FALSE(Shift->Inputs[1].isConst());
  // The restricted mutable-source route is not the normal SSA route.
  EXPECT_EQ(medScalarInputWidthsCompatible(*Shift, 8),
            W.CountBytes <= W.ValueBytes);
  llvm::LLVMContext Context;
  auto Emitted = MedLLVMEmitter().emit({F}, Context, F.Name, Architecture, {},
                                       nullptr, Format);
  ASSERT_NE(Emitted, nullptr);
  ASSERT_FALSE(llvm::verifyModule(*Emitted, &llvm::errs()));
  // Specialize only after emission. Truncating the count first would turn
  // 256 into a shift by zero instead of an out-of-range count.
  for (const auto &R : Rows) {
    SCOPED_TRACE(testing::Message() << R.Value << ":" << R.Count);
    auto M = neverd::cloneModule(*Emitted);
    auto *Fn = M->getFunction(F.Name);
    ASSERT_NE(Fn, nullptr);
    ASSERT_EQ(Fn->arg_size(), 2u);
    auto *Count = Fn->getArg(0);
    auto *Value = Fn->getArg(1);
    ASSERT_TRUE(Count->getType()->isIntegerTy(8 * W.CountBytes));
    ASSERT_TRUE(Value->getType()->isIntegerTy(8 * W.ValueBytes));
    Count->replaceAllUsesWith(
        llvm::ConstantInt::get(Count->getType(), R.Count));
    Value->replaceAllUsesWith(
        llvm::ConstantInt::get(Value->getType(), R.Value));
    checkResult(*M, F, Code, R);
  }
}

TEST(MedLLVMShifts, WideCountDoesNotWidenTheValueOrWrapTheCount) {
  for (auto Architecture : {Arch::X64, Arch::AArch64})
    for (auto Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
      for (auto Code : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR})
        for (uint16_t ResultBytes : {1, 2})
          checkShift(Architecture, Format, Code, {1, 8, ResultBytes},
                     ByteCases);
}

TEST(MedLLVMShifts, NarrowAndEqualCountsKeepTheWordSignBit) {
  constexpr Row Words[] = {
      {0x8081, 1, 0x0102, 0x4040, 0xc040}, {0x8081, 15, 0x8000, 1, 0xffff},
      {0x8081, 16, 0, 0, 0xffff},          {0x8081, 17, 0, 0, 0xffff},
      {0x8081, 255, 0, 0, 0xffff},         {0x7fff, 1, 0xfffe, 0x3fff, 0x3fff}};
  for (auto Code : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR})
    for (uint16_t CountBytes : {1, 2})
      checkShift(Arch::X64, BinaryFormat::ELF, Code, {2, CountBytes, 4}, Words);
}

void checkFolds(Widths W, llvm::ArrayRef<Row> Rows) {
  for (auto Code : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR})
    for (const auto &R : Rows) {
      SCOPED_TRACE(testing::Message()
                   << unsigned(Code) << ":" << R.Value << ":" << R.Count << ":"
                   << W.ValueBytes << ":" << W.CountBytes);
      const auto F = shiftFunction(Arch::X64, BinaryFormat::ELF, Code, W, &R);
      ASSERT_FALSE(F.SkippedSSA);
      ASSERT_TRUE(verifyMedFunc(F, "fold_shift_width"));
      ASSERT_EQ(F.Blocks.size(), 1u);
      // A constant wider than the scalar folder may be left to LLVM.
      if (W.ValueBytes <= sizeof(uint64_t))
        ASSERT_TRUE(llvm::none_of(F.Blocks.front().Ops, [&](const MedOp &Op) {
          return !Op.Dead && Op.Opcode == Code;
        }));
      llvm::LLVMContext Context;
      auto M = MedLLVMEmitter().emit({F}, Context, F.Name);
      ASSERT_NE(M, nullptr);
      ASSERT_FALSE(llvm::verifyModule(*M, &llvm::errs()));
      checkResult(*M, F, Code, R);
    }
}

TEST(MedLLVMShifts, ConstantFoldsKeepTheSameInputWidth) {
  checkFolds({1, 8, 2}, ByteCases);
  // Discard only the bits outside the count's *own* declared width.
  checkFolds({1, 1, 2},
             {{0x181, 0x101, 2, 0x40, 0xc0}, {0x81, 0x100, 0x81, 0x81, 0x81}});
  // Narrow the result only after shifting the entire word.
  checkFolds({2, 8, 1},
             {{0x8081, 1, 2, 0x40, 0x40}, {0x8081, 8, 0, 0x80, 0x80}});
  // Bit 63 is not the sign bit of a zero-filled 128-bit literal.
  checkFolds({16, 8, 2}, {{UINT64_C(1) << 63, 63, 0, 1, 1},
                          {UINT64_C(1) << 63, 64, 0, 0, 0}});
}

TEST(MedLLVMShifts, FullWordShiftsNarrowOnlyAfterTheOperation) {
  constexpr uint64_t V = UINT64_C(0x8000000000000081);
  constexpr Row Wide[] = {
      {V, 0, 0x81, 0x81, 0x81}, {V, 1, 0x102, 0x40, 0x40},
      {V, 63, 0, 1, 0xffff},    {V, 64, 0, 0, 0xffff},
      {V, 65, 0, 0, 0xffff},    {V, UINT64_MAX, 0, 0, 0xffff}};
  for (auto Code : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR})
    checkShift(Arch::X64, BinaryFormat::ELF, Code, {8, 8, 2}, Wide);
  checkFolds({8, 8, 2}, Wide);
}

TEST(MedLLVMShifts, BothCRoutesPreserveByteShiftsWithWideCounts) {
  for (auto Code : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR}) {
    const auto F = shiftFunction(Arch::X64, BinaryFormat::ELF, Code, {1, 8, 2});
    ASSERT_FALSE(F.SkippedSSA);
    ASSERT_TRUE(verifyMedFunc(F, "project_shift_width"));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(testing::Message() << unsigned(Code) << ":" << LLVM);
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      if (LLVM) {
        llvm::LLVMContext Context;
        auto M = MedLLVMEmitter().emit({F}, Context, F.Name, Arch::X64, {},
                                       nullptr, BinaryFormat::ELF);
        ASSERT_NE(M, nullptr);
        const auto Result = Pipeline::optimizeOrPromoteModule(*M);
        ASSERT_EQ(Result.Stop, OptimizationStopReason::Stable)
            << Result.Diagnostic;
        ASSERT_FALSE(llvm::verifyModule(*M, &llvm::errs()));
        CEmitterOptions Options;
        Options.PreserveLLVMFunctionTypes = true;
        ASSERT_TRUE(LLVMCEmitter().emit(*M, Output, Options));
      } else {
        auto High = MedToHighConverter().convert(F, Arch::X64);
        ASSERT_TRUE(HighCEmitter().emit({High}, Output, {}));
      }
      // Compare all byte values using only in-range unsigned C shifts.
      // For negative bytes, complement before and after a logical shift.
      Output << R"c(
int main(void) {
  const uint64_t counts[] = {0,1,2,3,4,5,6,7,8,9,15,16,31,32,63,64,65,
                             255,256,257,UINT64_C(0x100000001),UINT64_MAX};
  for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
    uint64_t c = counts[i];
    for (unsigned b = 0; b < 256; ++b) {
      unsigned expected = )c";
      if (Code == NdOp::INT_LEFT)
        Output << "c < 8 ? (b << c) & 255 : 0";
      else if (Code == NdOp::INT_RIGHT)
        Output << "c < 8 ? b >> c : 0";
      else
        Output << "b < 128 ? b >> (c < 8 ? c : 7) : "
                  "255 ^ ((255 ^ b) >> (c < 8 ? c : 7))";
      Output << R"c(;
      if (shift_width(c, b) != expected) return i + 1;
    }
  }
  return 0;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"}) {
        SCOPED_TRACE(Level.str());
        source_call_execution_test::compileAndRun(
            Source, {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
      }
    }
  }
}

} // namespace
