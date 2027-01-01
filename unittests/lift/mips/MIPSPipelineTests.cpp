//===- MIPSPipelineTests.cpp - MIPS ELF to source and LLVM ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Validate admitted ELF profiles through the production pipeline, including
/// ABI recovery, source emission and the target's LLVM data layout.
//===----------------------------------------------------------------------===//

#include "../../../lib/pipeline/PipelineCallAbiDetail.h"
#include "MIPSFixtures.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/debug/UserPrototype.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/MIPS/MIPSScalar.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/MIPS/MIPSPICGlobalPointer.h"
#include "neverd/ir/low/SourceCallOccurrence.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MIPS/MIPSEntryRegisters.h"
#include "neverd/ir/med/MIPS/MIPSSourceAccumulators.h"
#include "neverd/ir/med/MIPS/MIPSSourceVectors.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/DataSymbolBinding.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/Analysis/ValueTracking.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Utils/Mem2Reg.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

class MIPSPipeline : public ::testing::TestWithParam<Arch> {};

TEST_P(MIPSPipeline, ReservationRefusesOnlyItsOwnDefinitionInAnAuditedUnit) {
  mips_test::ELFBytes File(GetParam());
  File.put(0x100, 0xc0800000, 4); // LL zero,0(a0) still sets the reservation
  File.put(0x104, 0x03e00008, 4);
  File.put(0x108, 0x24020003, 4);
  File.put(0x110, 0x03e00008, 4);
  File.put(0x114, 0x24020007, 4);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry, Image->Entry + 16};
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.OmitRefusedFunctions = true;
    Options.LiftMode = Options.OmitRefusedLLVMBodies = LLVM;
    auto Result = Pipeline().run(*Image, Context, Options);
    EXPECT_TRUE(Result.Success) << Result.Error;
    if (!Result.Success)
      continue;
    ASSERT_EQ(Result.MedFuncs.size(), 2u);
    EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
    if (LLVM) {
      ASSERT_TRUE(Result.LlvmModule);
      EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule));
      unsigned Defined = 0;
      for (const auto &F : *Result.LlvmModule)
        if (!F.isDeclaration())
          ++Defined;
      EXPECT_EQ(Defined, 1u);
      unsigned Refused = 0;
      for (const auto &Audit : Result.FunctionAudits)
        if (!Audit.LLVMDiagnostic.empty()) {
          ++Refused;
          EXPECT_EQ(Audit.Entry, Image->Entry);
          EXPECT_NE(Audit.LLVMDiagnostic.find(mips::kStatefulSourceUnsupported),
                    std::string::npos);
        }
      EXPECT_EQ(Refused, 1u);
      continue;
    }
    ASSERT_EQ(Result.HighFuncs.size(), 2u);
    CEmitterOptions Emit;
    Emit.TheArch = GetParam();
    Emit.Format = BinaryFormat::ELF;
    Emit.Image = &*Image;
    Emit.StructuredExceptionSyntax = false;
    std::vector<CEmitterOptions::RefusedDefinition> Refused;
    Emit.RefusedDefinitions = &Refused;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    EXPECT_NO_THROW(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
    EXPECT_EQ(Refused.size(), 1u);
    if (!Refused.empty()) {
      EXPECT_EQ(Refused.front().Entry, Image->Entry);
      EXPECT_EQ(Refused.front().Reason, mips::kStatefulSourceUnsupported);
    }
    EXPECT_NE(Text.find("return 7"), std::string::npos) << Text;
    EXPECT_EQ(Text.find("return 3"), std::string::npos) << Text;
  }
}

// A MIPS I to III processor delivers some results late. Code that waits for
// them is source like any other. A function that uses one too early is none:
// it is left out with the instruction that comes too soon.
TEST_P(MIPSPipeline, HistoricalTimingIsCheckedBeforeSourceLeavesItOut) {
  const unsigned Level = isMIPS64(GetParam()) ? 3 : 1;
  using Words = std::array<uint32_t, 4>;
  // lw v0,0(a0); addiu v0,zero,7; jr ra; nop: nothing reads the load.
  constexpr Words Waits = {0x8c820000, 0x24020007, 0x03e00008, 0};
  // MIPS I: lw v0,0(a0); addiu v0,v0,7. MIPS III: mflo v0; mult a0,a1.
  const Words TooEarly = Level == 1
                             ? Words{0x8c820000, 0x24420007, 0x03e00008, 0}
                             : Words{0x00001012, 0x00850018, 0x03e00008, 0};
  for (const Words &Code : {Waits, TooEarly})
    for (const bool LLVM : {false, true}) {
      SCOPED_TRACE(testing::Message() << (Code == Waits ? "waits" : "too early")
                                      << (LLVM ? ", LLVM" : ", HighC"));
      mips_test::ELFBytes File(GetParam());
      File.put(File.Is64 ? 48 : 36,
               ((Level - 1) << 28) | (File.Is64 ? 0u : 0x1000u), 4);
      for (unsigned I = 0; I != Code.size(); ++I)
        File.put(0x100 + 4 * I, Code[I], 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_EQ(Result.FunctionAudits.size(), 1u) << Result.Error;
      const PipelineFunctionAudit &Audit = Result.FunctionAudits.front();
      if (Code == TooEarly) {
        EXPECT_TRUE(Result.MedFuncs.empty());
        EXPECT_EQ(Audit.UnsupportedInstructions,
                  std::vector<va_t>{Image->Entry + 4});
        EXPECT_NE(Audit.Diagnostic.find("before the processor has delivered"),
                  std::string::npos)
            << Audit.Diagnostic;
        continue;
      }
      ASSERT_TRUE(Result.Success) << Result.Error;
      EXPECT_TRUE(Audit.UnsupportedInstructions.empty());
      if (LLVM)
        continue;
      EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
      CEmitterOptions Emit;
      Emit.TheArch = GetParam();
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Image;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
      EXPECT_NE(Text.find("return 7;"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("historical"), std::string::npos) << Text;
    }
}

TEST_P(MIPSPipeline, ConditionalTrapKeepsItsNormalContinuation) {
  // A clang division checks the divisor before reading LO. A trap with
  // no division must still guard the following write on its own.
  using Words = std::array<uint32_t, 4>;
  for (const Words &Code :
       {Words{0x0085001a, 0x00a001f4, 0x03e00008, 0x00001012},
        Words{0x008501f4, 0xa0c40000, 0x03e00008, 0x24020007}})
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(Code.front());
      SCOPED_TRACE(LLVM);
      mips_test::ELFBytes File(GetParam());
      for (unsigned I = 0; I != Code.size(); ++I)
        File.put(0x100 + 4 * I, Code[I], 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.FunctionAudits.size(), 1u);
      EXPECT_TRUE(
          Result.FunctionAudits.front().UnsupportedInstructions.empty());
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        EXPECT_NE(Result.LlvmModule->getFunction("llvm.trap"), nullptr);
      } else {
        CEmitterOptions Emit;
        Emit.TheArch = GetParam();
        Emit.Format = BinaryFormat::ELF;
        Emit.Image = &*Image;
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
        EXPECT_EQ(Text.find("neverd_mips_trap_if"), std::string::npos) << Text;
        EXPECT_NE(Text.find("if (arg"), std::string::npos) << Text;
        EXPECT_NE(Text.find("__builtin_trap()"), std::string::npos) << Text;
        EXPECT_NE(Text.find("return "), std::string::npos) << Text;
        if (Code.front() == 0x0085001a) {
          EXPECT_EQ(Text.find("neverd_mips_div_word"), std::string::npos)
              << Text;
          EXPECT_LT(Text.find("if (arg"), Text.find(" / ")) << Text;
          EXPECT_NE(Text.find(" / "), std::string::npos) << Text;
        }
      }
    }
}

TEST_P(MIPSPipeline, CheckedDivisionNeedsItsOwnDivisorAndSourceView) {
  enum class Case {
    Checked,
    Prechecked,
    Both,
    OtherInput,
    NewValue,
    ChangedAfterCheck,
    Nonzero,
    InterveningStore,
    Machine
  };
  for (auto C : {Case::Checked, Case::Prechecked, Case::Both, Case::OtherInput,
                 Case::NewValue, Case::ChangedAfterCheck, Case::Nonzero,
                 Case::InterveningStore, Case::Machine})
    for (bool Unsigned : {false, true})
      for (bool Remainder : {false, true}) {
        SCOPED_TRACE(testing::Message() << int(C) << Unsigned << Remainder);
        mips_test::ELFBytes File(GetParam());
        std::vector<uint32_t> Code{
            Unsigned ? 0x0085001bu : 0x0085001au,   // div[u] a0,a1
            0x00a001f4, 0x03e00008,                 // teq a1,zero,7; jr ra
            Remainder ? 0x00001010u : 0x00001012u}; // mfhi/mflo v0
        if (C == Case::Both) {
          Code[1] = 0x000501f4; // teq zero,a1,7
          Code.insert(Code.begin() + 2, {Remainder ? 0x00001012u : 0x00001010u,
                                         0xacc20000u}); // sw v0,0(a2)
        }
        if (C == Case::OtherInput)
          Code[1] = 0x008001f4; // teq a0,zero,7
        if (C == Case::Prechecked || C == Case::ChangedAfterCheck)
          std::swap(Code[0], Code[1]);
        if (C == Case::NewValue || C == Case::ChangedAfterCheck)
          Code.insert(Code.begin() + 1, 0x38a50001); // xori a1,a1,1
        if (C == Case::Nonzero)
          Code[1] = 0x00a001f6; // tne a1,zero,7
        if (C == Case::InterveningStore)
          Code.insert(Code.begin() + 1, 0xa0c40000); // sb a0,0(a2)
        for (unsigned I = 0; I != Code.size(); ++I)
          File.put(0x100 + 4 * I, Code[I], 4);
        auto Image = ELFLoader().loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = C == Case::Machine;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
        const auto Wanted = Remainder
                                ? (Unsigned ? NdOp::INT_REM : NdOp::INT_SREM)
                                : (Unsigned ? NdOp::INT_DIV : NdOp::INT_SDIV);
        bool Packed = false, Check = false, Plain = false;
        unsigned Results = 0;
        for (const auto &Block : Result.MedFuncs.front().Blocks)
          for (const auto &Op : Block.Ops) {
            if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
                Op.Inputs[0].isConst()) {
              const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
              Packed |= mips::isWordDivision(Id);
              Check |= Id == Intrinsic::MIPSTrapIf;
            }
            if (Op.Opcode == (Unsigned ? NdOp::INT_DIV : NdOp::INT_SDIV) ||
                Op.Opcode == (Unsigned ? NdOp::INT_REM : NdOp::INT_SREM)) {
              EXPECT_TRUE(Check);
              Plain |= Op.Opcode == Wanted;
              ++Results;
            }
          }
        EXPECT_TRUE(Check);
        const bool Guarded =
            C == Case::Checked || C == Case::Prechecked || C == Case::Both;
        EXPECT_EQ(Packed, !Guarded);
        EXPECT_EQ(Plain, Guarded);
        EXPECT_EQ(Results, C == Case::Both ? 2u : unsigned(Guarded));
      }
}

TEST(MIPSWordDivision, WideCallReconversionKeepsTheSourceGuard) {
  enum class Route { HighC, LLVMC, Machine };
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL})
    for (auto View : {Route::HighC, Route::LLVMC, Route::Machine}) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(int(View));
      mips_test::ELFBytes File(Target);
      File.Bytes.resize(0x150);
      File.put(52 + 16, File.Bytes.size(), 4);
      File.put(52 + 20, File.Bytes.size(), 4);
      // Both halves of the leaf's return are read. Once its return type is
      // known the pipeline rebuilds this caller with a paired result.
      const uint32_t Caller[] = {
          0x27bdffe0, 0xafbf001c, // addiu sp,sp,-32; sw ra,28(sp)
          0x0c004050, 0,          // jal 0x10140; nop
          0x006001f4, 0x0043001b, // teq v1,zero,7; divu v0,v1
          0x00001012, 0x8fbf001c, // mflo v0; lw ra,28(sp)
          0x03e00008, 0x27bd0020};
      for (unsigned I = 0; I != std::size(Caller); ++I)
        File.put(0x100 + 4 * I, Caller[I], 4);
      File.put(0x140, 0x24820002, 4); // addiu v0,a0,2
      File.put(0x144, 0x03e00008, 4); // jr ra
      File.put(0x148, 0x24a30001, 4); // addiu v1,a1,1
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, sizeof(Caller)));
      Image->Symbols.back().Name = "consume";
      Image->Symbols.push_back(Symbol::makeFunc(0x10140, 12));
      Image->Symbols.back().Name = "pair";
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry, 0x10140};
      Options.LiftMode = View != Route::HighC;
      Options.SourceProjection = View == Route::LLVMC;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 2u);
      bool Pair = false, Guard = false, Division = false, Packed = false;
      for (const auto &Func : Result.MedFuncs)
        if (Func.Entry == Image->Entry)
          for (const auto &Block : Func.Blocks)
            for (const auto &Op : Block.Ops) {
              Pair |= Op.Opcode == NdOp::CALL && Op.Output.Size == 8;
              Division |= Op.Opcode == NdOp::INT_DIV;
              if (Op.Opcode != NdOp::INTRINSIC)
                continue;
              const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
              Guard |= Id == Intrinsic::MIPSTrapIf;
              Packed |= mips::isWordDivision(Id);
            }
      EXPECT_TRUE(Pair);
      EXPECT_TRUE(Guard);
      EXPECT_EQ(Division, View != Route::Machine);
      EXPECT_EQ(Packed, View == Route::Machine);
    }
}

TEST(MIPSJumpTables, AnArmExecutesTheShiftInItsJumpSlotBeforeReturning) {
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPSN64(A);
    mips_test::ELFBytes File(Wide                  ? A
                             : archLittleEndian(A) ? Arch::MIPS32EL
                                                   : Arch::MIPS32);
    if (!Wide)
      File.put(36, 0x80000020, 4);
    File.Bytes.resize(0x220);
    const unsigned Width = Wide ? 8 : 4;
    const unsigned Load = Wide ? 64 : 52;
    File.put(Load + (Wide ? 32 : 16), File.Bytes.size(), Width);
    File.put(Load + (Wide ? 40 : 20), File.Bytes.size(), Width);
    File.put(Load + (Wide ? 4 : 24), 5, 4); // RX
    const uint32_t Code[] = {
        0x2c810003, // sltiu at,a0,3
        0x1020000e,
        0,                                // beqz at,default
        Wide ? 0x7c83f803u : 0x00041880u, // dext v1,a0,0,32 or sll v1,a0,2
        Wide ? 0x000318f8u : 0,           // dsll v1,v1,3
        0x3c020001,                       // lui v0,1
        Wide ? 0x0043182du : 0x00431821u, // [d]addu v1,v0,v1
        Wide ? 0xdc630200u : 0x8c630200u, // load v1,0x200(v1)
        0x00600008,
        0, // jr v1
        0x08004051,
        0x24a2004d, // j done; addiu v0,a1,77
        0x08004051,
        0x34a2e85b, // j done; ori v0,a1,0xe85b
        0x08004051,
        0x000511c2, // j done; srl v0,a1,7
        0x38a20009, // default: xori v0,a1,9
        0x03e00008,
        0x00021000}; // done: jr ra; sll v0,v0,0
    for (unsigned I = 0; I < std::size(Code); ++I)
      File.put(0x100 + I * 4, Code[I], 4);
    for (unsigned I = 0; I < 3; ++I)
      File.put(0x200 + I * Width, 0x10128 + 8 * I, Width);
    auto Image = ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    auto Result = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.HighFuncs.size(), 1u);
    bool Checked = false;
    bool Shifted = false;
    auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
      if (!E)
        return;
      if (E->Op == NdOp::INT_RIGHT && E->Operands.size() == 2 &&
          E->Operands[1]->Kind == ExprKind::Const &&
          E->Operands[1]->ConstVal == 7)
        Shifted = true;
      E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
    };
    walkStmts(Result.HighFuncs.front().Body, [&](const HighStmt &S) {
      EXPECT_NE(S.Kind, StmtKind::While);
      EXPECT_NE(S.Kind, StmtKind::DoWhile);
      if (S.Kind != StmtKind::Switch)
        return;
      for (const SwitchCase &Arm : S.Cases)
        if (Arm.Value == 2)
          walkStmts(Arm.Body, [&](const HighStmt &Part) {
            if (Part.CallExpr &&
                Part.CallExpr->IntrinsicId == Intrinsic::MIPSRequireWord)
              Checked = true;
            forEachExpr(Part, [&](const ExprPtr &E) { Visit(Visit, E); });
          });
    });
    EXPECT_TRUE(Checked);
    EXPECT_TRUE(Shifted);
  }
}

TEST(MIPSEntryGP, AnExplicitWriteReachesLaterReadsAtRegisterWidth) {
  for (bool N32 : {false, true})
    for (bool Little : {false, true}) {
      SCOPED_TRACE(testing::Message()
                   << "n32=" << N32 << ", little=" << Little);
      mips_test::ELFBytes File(N32 ? (Little ? Arch::MIPS32EL : Arch::MIPS32)
                                   : (Little ? Arch::MIPS64EL : Arch::MIPS64));
      if (N32)
        File.put(36, 0x80000020, 4);
      const uint64_t GP = N32 ? 0xffffffffffff9000ull : 0x12345678ffff9000ull;
      File.globalPointer(GP);
      File.put(0x100, 0x0384e026, 4); // xor gp,gp,a0
      File.put(0x104, 0x03801025, 4); // or v0,gp,zero
      File.put(0x108, 0x03e00008, 4); // jr ra
      File.put(0x10c, 0x0384e026, 4); // restore gp in the delay slot
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      auto Symbol = Symbol::makeFunc(Image->Entry, 16);
      Symbol.Name = "gp_update";
      Image->Symbols.push_back(std::move(Symbol));
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = true;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_TRUE(Result.LlvmModule);
      Pipeline::optimizeModule(*Result.LlvmModule);
      ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      const auto *Body = Result.LlvmModule->getFunction("gp_update");
      ASSERT_NE(Body, nullptr);
      ASSERT_EQ(Body->arg_size(), 1u);
      const auto *Ret =
          llvm::dyn_cast<llvm::ReturnInst>(Body->back().getTerminator());
      ASSERT_NE(Ret, nullptr);
      const auto *Xor =
          llvm::dyn_cast<llvm::BinaryOperator>(Ret->getReturnValue());
      ASSERT_NE(Xor, nullptr);
      ASSERT_EQ(Xor->getOpcode(), llvm::Instruction::Xor);
      EXPECT_EQ(Xor->getOperand(0), Body->getArg(0));
      const auto *Seed = llvm::dyn_cast<llvm::ConstantInt>(Xor->getOperand(1));
      ASSERT_NE(Seed, nullptr);
      EXPECT_EQ(Seed->getZExtValue(), GP);
    }
}

TEST(MIPSEntryGP, N32HighDataAddressesKeepTheirELF32IdentityInAWideGPR) {
  for (bool Little : {false, true}) {
    mips_test::ELFBytes File(Little ? Arch::MIPS32EL : Arch::MIPS32);
    const uint32_t Base = 0x80040000;
    File.put(36, 0x80000020, 4);
    File.put(24, Base + 0x100, 4);
    File.put(52 + 8, Base, 4);
    File.put(52 + 12, Base, 4);
    File.globalPointer(Base + 0x8000);
    File.put(84 + 8, Base + 0xb8, 4);
    File.put(0x100, 0x8f888114, 4); // lw t0,-0x7eec(gp)
    File.put(0x104, 0xaf888118, 4); // sw t0,-0x7ee8(gp)
    File.put(0x108, 0x6782811c, 4); // daddiu v0,gp,-0x7ee4
    File.put(0x10c, 0x03e00008, 4); // jr ra
    File.put(0x110, 0, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, 20));
    Decoder Decode;
    ASSERT_TRUE(Decode.init(*Image));
    auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "gp_address");
    ASSERT_TRUE(Low.hasCompleteLiftCoverage());
    LowToMedConverter Convert;
    Convert.setBinaryImage(&*Image);
    const auto Med = Convert.convert(Low, Image->Arch, BinaryFormat::ELF);
    bool FoundLoad = false, FoundStore = false, FoundWideValue = false;
    for (const auto &Block : Med.Blocks)
      for (const auto &Op : Block.Ops) {
        if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
          const auto &Address = Op.Inputs[0];
          ASSERT_TRUE(Address.isConst()) << getArchName(Image->Arch);
          EXPECT_EQ(Address.Size, 4);
          EXPECT_EQ(Address.Provenance, ConstantAddressProvenance::Address);
          if (Op.Opcode == NdOp::LOAD) {
            EXPECT_EQ(Address.ConstVal, Base + 0x114);
            FoundLoad = true;
          } else {
            EXPECT_EQ(Address.ConstVal, Base + 0x118);
            EXPECT_FALSE(Op.Inputs[1].isConst());
            FoundStore = true;
          }
        }
        if (Op.Opcode == NdOp::INT_SEXT && Op.Output.Size == 8 &&
            Op.Inputs[0].isConst() && Op.Inputs[0].Size == 4 &&
            Op.Inputs[0].ConstVal == Base + 0x11c &&
            Op.Inputs[0].Provenance == ConstantAddressProvenance::Address)
          FoundWideValue = true;
      }
    EXPECT_TRUE(FoundLoad && FoundStore && FoundWideValue)
        << getArchName(Image->Arch);
  }
}

bool hasExactAddress(const MedFunc &Function, va_t Address) {
  for (const auto &Block : Function.Blocks)
    for (const auto &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I) {
        const auto &V = Op.Inputs[I];
        if (V.isConst() && V.ConstVal == Address &&
            isExactAddressProvenance(V.Provenance))
          return true;
      }
  return false;
}

TEST(MIPSEntryGP, PICRequiresEntryT9AndTheLinkedGPAtTheCompletedWrite) {
  for (bool N32 : {false, true})
    for (bool Little : {false, true})
      for (bool LowFirst : {false, true})
        for (unsigned Case = 0; Case != 3; ++Case) {
          SCOPED_TRACE(testing::Message() << N32 << Little << LowFirst << Case);
          mips_test::ELFBytes File(
              N32 ? (Little ? Arch::MIPS32EL : Arch::MIPS32)
                  : (Little ? Arch::MIPS64EL : Arch::MIPS64));
          File.put(N32 ? 36 : 48, N32 ? 0x80000024 : 0x80000004, 4);
          File.globalPointer(0x18100 + (Case == 1 ? 4 : 0));
          File.put(0x100, Case == 2 ? 0x0080c825 : 0, 4); // move t9,a0
          File.put(0x104, 0x3c080001, 4);                 // lui t0,1
          const uint32_t AddEntry = N32 ? 0x01194021 : 0x0119402d;
          const uint32_t AddLow = LowFirst || N32 ? 0x25088000 : 0x65088000;
          File.put(0x108, LowFirst ? AddLow : AddEntry, 4);
          File.put(0x10c, LowFirst ? AddEntry : AddLow, 4);
          File.put(0x110, 0x6502801c, 4); // daddiu v0,t0,-0x7fe4
          File.put(0x114, 0x03e00008, 4); // jr ra
          File.put(0x118, 0, 4);
          ELFLoader Loader;
          auto Image = Loader.loadBuffer(File.buffer());
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, 28));
          Decoder Decode;
          ASSERT_TRUE(Decode.init(*Image));
          const auto Low =
              CFGBuilder().build(*Image, Decode, Image->Entry, "pic_address");
          ASSERT_TRUE(Low.hasCompleteLiftCoverage());
          LowToMedConverter Convert;
          Convert.setBinaryImage(&*Image);
          const auto Med = Convert.convert(Low, Image->Arch, BinaryFormat::ELF);
          EXPECT_EQ(hasExactAddress(Med, 0x1011c), Case == 0);
        }
}

TEST(MIPSEntryGP, MicroR6UsesTheTaggedEntryAtRegisterWidth) {
  using namespace llvm::ELF;
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(Target));
    const bool N32 = isMIPSN32(Target);
    mips_test::ELFBytes File(
        N32 ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
            : Target);
    const uint32_t Flags =
        (isMIPS64(Target) ? EF_MIPS_ARCH_64R6 : EF_MIPS_ARCH_32R6) |
        (N32                 ? EF_MIPS_ABI2
         : isMIPSO32(Target) ? EF_MIPS_ABI_O32
                             : 0) |
        EF_MIPS_MICROMIPS | EF_MIPS_NAN2008 | EF_MIPS_PIC;
    File.put(File.Is64 ? 48 : 36, Flags, 4);
    File.put(24, 0x10101, File.Is64 ? 8 : 4);
    File.put(0x100, isMIPSN64(Target) ? 0x5c59 : 0x3059, 2);
    File.put(0x102, 31, 2); // [d]addiu v0,t9,31
    File.put(0x104, isMIPS64(Target) ? 0x5c42 : 0x3042, 2);
    File.put(0x106, 0xfff8, 2); // [d]addiu v0,v0,-8
    File.put(0x108, 0x47e3, 2); // jrc16 ra

    for (uint64_t GP : {0x10120u, 0x1011fu}) {
      SCOPED_TRACE(GP);
      File.globalPointer(GP);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      const auto Low =
          CFGBuilder().build(*Image, Decode, Image->Entry, "pic_address");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      const auto Med = Convert.convert(Low, Target, BinaryFormat::ELF);
      EXPECT_EQ(hasExactAddress(Med, 0x10118), GP == 0x10120);
    }
  }
}

TEST(MIPSPageSwitch, ALinkedGOTPageNamesTheTableOnlyWithItsSignedDisplacement) {
  using namespace llvm::ELF;
  enum class Storage {
    AtPage,
    BeforePage,
    Writable,
    Patched,
    Overlap,
    WrongBase,
    Duplicate,
    Missing,
    Partial,
    RawInSlot,
    RawInArm,
    ReusedIndex,
    RawViaCopy,
    WrongOwner,
    HeaderPatch,
    Interior,
    AfterPage
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool N32 = isMIPSN32(A);
    const bool Wide = isMIPSN64(A);
    const unsigned W = Wide ? 8 : 4;
    for (Storage S :
         {Storage::AtPage, Storage::BeforePage, Storage::Writable,
          Storage::Patched, Storage::Overlap, Storage::WrongBase,
          Storage::Duplicate, Storage::Missing, Storage::Partial,
          Storage::RawInSlot, Storage::RawInArm, Storage::ReusedIndex,
          Storage::RawViaCopy, Storage::WrongOwner, Storage::HeaderPatch,
          Storage::Interior, Storage::AfterPage}) {
      SCOPED_TRACE(int(S));
      // The jump uses a temporary as GP. Its pointer-sized GOT load
      // holds the rounded page, not necessarily a mapped address.
      const va_t GP = 0x181b0;
      const unsigned Prefix = S == Storage::Interior ? 16 : 0;
      const va_t Owner = (S == Storage::AtPage || S == Storage::WrongOwner)
                             ? 0x20000
                         : S == Storage::Interior  ? 0x19000
                         : S == Storage::AfterPage ? 0x21000
                                                   : 0x18000;
      const va_t Table = Owner + Prefix;
      const va_t Slot = 0x101c0 + 2 * W;
      mips_test::ELFBytes File(
          N32 ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32) : A);
      const unsigned ABI = N32 ? EF_MIPS_ABI2 : Wide ? 0 : EF_MIPS_ABI_O32;
      File.put(Wide ? 48 : 36,
               (isMIPS64(A) ? EF_MIPS_ARCH_64R2 : EF_MIPS_ARCH_32R2) | ABI |
                   EF_MIPS_CPIC,
               4);
      File.globalPointer(GP);
      File.Bytes.resize(0x480);
      const unsigned P = Wide ? 64 : 52, Step = Wide ? 56 : 32;
      // Make space for the third program header before the text.
      std::copy_n(File.Bytes.begin() + 0xb8, Wide ? 48 : 24,
                  File.Bytes.begin() + 0x180);
      std::fill(File.Bytes.begin() + 0xb8, File.Bytes.begin() + 0x100, 0);
      File.put(P + Step + W, 0x180, W);
      File.put(P + Step + 2 * W, 0x10180, W);
      File.put(Wide ? 56 : 44, 3, 2);
      File.put(P + (Wide ? 4 : 24), S == Storage::Writable ? 7 : 5, 4);
      File.put(P + 4 * W, 0x200, W);
      File.put(P + 5 * W, 0x200, W);
      const unsigned R = P + 2 * Step;
      File.put(R, PT_LOAD, 4);
      File.put(R + (Wide ? 4 : 24), PF_R, 4);
      File.put(R + W, 0x200, W);
      File.put(R + 2 * W, Owner, W);
      File.put(R + 3 * W, Owner, W);
      File.put(R + 4 * W, Prefix + 3 * W, W);
      File.put(R + 5 * W, Prefix + 3 * W, W);
      File.put(R + (Wide ? 48 : 28), W, W);
      const char Names[] = "\0.got\0.shstrtab\0.text\0.rodata";
      std::copy(std::begin(Names), std::end(Names), File.Bytes.begin() + 0x240);
      File.put(Wide ? 40 : 32, 0x300, W);
      File.put(Wide ? 60 : 48, 5, 2);
      File.put(Wide ? 62 : 50, 2, 2);
      auto SectionAt = [&](unsigned Index, unsigned Name, unsigned Flags,
                           va_t VA, unsigned Offset, unsigned Bytes) {
        const unsigned H = 0x300 + Index * (Wide ? 64 : 40);
        File.put(H, Name, 4);
        File.put(H + 4, Index == 2 ? SHT_STRTAB : SHT_PROGBITS, 4);
        File.put(H + 8, Flags, W);
        File.put(H + 8 + W, VA, W);
        File.put(H + 8 + 2 * W, Offset, W);
        File.put(H + 8 + 3 * W, Bytes, W);
      };
      SectionAt(1, 1, SHF_ALLOC, 0x101c0, 0x1c0, 3 * W);
      SectionAt(2, 6, 0, 0, 0x240, sizeof(Names));
      SectionAt(3, 16, SHF_ALLOC | SHF_EXECINSTR, 0x10100, 0x100, 0x58);
      SectionAt(4, 22, SHF_ALLOC, Owner, 0x200, Prefix + 3 * W);
      File.put(0x1c0 + W, uint64_t{1} << (8 * W - 1), W);
      File.put(0x1c0 + 2 * W, 0x20000, W);
      uint32_t Code[] = {0x3c010001,                       // lui at,1
                         Wide ? 0x0039102du : 0x00391021u, // [d]addu v0,at,t9
                         0x2c810003,                       // sltiu at,a0,3
                         0x10200010,
                         0, // beqz at,default
                         Wide ? 0x644180b0u
                              : 0x244180b0u, // [d]addiu at,v0,-0x7f50
                         Wide ? 0x7c82f803u : 0x00041080u, // dext or sll
                         Wide ? 0x000210f8u : 0,           // dsll v0,v0,3
                         Wide ? 0xdc238020u : 0x8c238018u, // load v1 from GOT
                         Wide ? 0x0043102du : 0x00431021u, // [d]addu v0,v0,v1
                         (Wide ? 0xdc420000u : 0x8c420000u) | uint16_t(Table),
                         Wide ? 0x0022082du : 0x00220821u, // [d]addu at,at,v0
                         0x00200008,
                         0, // jr at
                         0x03e00008,
                         0x2402000a, // return 10
                         0x03e00008,
                         0x24020014, // return 20
                         0x03e00008,
                         0x2402001e, // return 30
                         0x03e00008,
                         0x24020000}; // default returns 0
      if (S == Storage::ReusedIndex) {
        Code[4] = 0x00801825; // copy a0 to v1 before overwriting it
        Code[6] = Wide ? 0x7c62f803u : 0x00031080u; // index through v1
      }
      if (S == Storage::RawViaCopy)
        Code[13] = 0x00601025; // carry v1 past the table read
      if (S == Storage::WrongBase)
        Code[11] = Wide ? 0x00a2082du : 0x00a20821u; // a1 instead of GP
      if (S == Storage::RawInSlot)
        Code[13] = Wide ? 0xfca30000u : 0xaca30000u; // store page via a1
      if (S == Storage::RawInArm)
        Code[15] = 0x00601025; // return the page in v0
      for (unsigned I = 0; I < std::size(Code); ++I)
        File.put(0x100 + I * 4, Code[I], 4);
      for (unsigned I = 0; I < 3; ++I)
        File.put(0x200 + Prefix + I * W, 0x10138 + I * 8 - GP, W);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->MIPS);
      EXPECT_EQ(Image->MIPS->PICGP, GP);
      if (S == Storage::Patched)
        Image->BytePatchRanges.emplace_back(Slot + W - 1, 1);
      if (S == Storage::Overlap)
        Image->DataPtrRelocSlots.insert(Slot - 1);
      if (S == Storage::Duplicate)
        Image->BaseRelocations.push_back(BaseRelocation{Slot, 0});
      if (S == Storage::Missing)
        Image->BaseRelocations.clear();
      if (S == Storage::Partial)
        Image->BaseRelocations.push_back(BaseRelocation{Slot + W - 1, 0});
      if (S == Storage::WrongOwner)
        Image->DataPtrRelocTargetOwners[Slot] = 0x101c0;
      if (S == Storage::HeaderPatch)
        Image->BytePatchRanges.emplace_back(Slot - W, 1);
      const bool PageCell = S != Storage::Writable && S != Storage::Patched &&
                            S != Storage::Overlap && S != Storage::Missing &&
                            S != Storage::Duplicate && S != Storage::Partial &&
                            S != Storage::WrongOwner &&
                            S != Storage::HeaderPatch;
      const auto Page = readImmutableMIPSGOTPage(*Image, Slot);
      EXPECT_EQ(Page.has_value(), PageCell);
      if (Page) {
        EXPECT_EQ(*Page, 0x20000u);
        EXPECT_FALSE(readImmutableMIPSGOTPage(*Image, Slot - W));
        EXPECT_FALSE(readImmutableMIPSGOTPage(*Image, Slot + 1));
        size_t Remaining = std::numeric_limits<size_t>::max();
        EXPECT_EQ(readImmutableMIPSGOTPage(*Image, Slot, &Remaining), Page);
        const size_t Cost = std::numeric_limits<size_t>::max() - Remaining;
        ASSERT_GT(Cost, 0u);
        Remaining = Cost - 1;
        EXPECT_FALSE(readImmutableMIPSGOTPage(*Image, Slot, &Remaining));
        EXPECT_EQ(Remaining, Cost - 1);
        Remaining = Cost;
        EXPECT_EQ(readImmutableMIPSGOTPage(*Image, Slot, &Remaining), Page);
        EXPECT_EQ(Remaining, 0u);
      }
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      CFGBuilder Builder;
      const auto Low = Builder.build(*Image, Decode, Image->Entry, "pick");
      if (S == Storage::RawInSlot || S == Storage::RawInArm ||
          S == Storage::RawViaCopy) {
        EXPECT_EQ(Low.JumpTables.size(), 1u);
        std::optional<LowFunc> Projected;
        EXPECT_EQ(mips::analyzePICGlobalPointer(Low, *Image, nullptr, nullptr,
                                                nullptr, &Projected),
                  mips::PICStatus::UnmappedGOTPage);
        EXPECT_FALSE(Projected);
        continue;
      }
      if (S != Storage::AtPage && S != Storage::BeforePage &&
          S != Storage::ReusedIndex && S != Storage::Interior &&
          S != Storage::AfterPage) {
        for (const auto &JT : Low.JumpTables)
          EXPECT_TRUE(!JT.IndexDomainAuthenticated || JT.AnalysisOnly ||
                      JT.MutatedUnsafe);
        continue;
      }
      EXPECT_EQ(Low.JumpTables.size(), 1u);
      if (Low.JumpTables.empty())
        continue;
      const auto &JT = Low.JumpTables.front();
      EXPECT_EQ(JT.BaseAddr, Table);
      EXPECT_EQ(JT.TargetBase, GP);
      EXPECT_TRUE(JT.IndexDomainAuthenticated);
      EXPECT_FALSE(JT.AnalysisOnly);
      EXPECT_EQ(JT.Targets, (std::vector<va_t>{0x10138, 0x10140, 0x10148}));
      std::optional<LowFunc> Projected;
      EXPECT_EQ(mips::analyzePICGlobalPointer(Low, *Image, nullptr, nullptr,
                                              nullptr, &Projected),
                mips::PICStatus::OK);
      ASSERT_TRUE(Projected);
      unsigned Pages = 0, Entries = 0;
      for (const auto &B : Projected->Blocks)
        for (const auto &Op : B.Ops) {
          if (Op.Addr == 0x10120 && Op.Inputs[0].isConst() &&
              Op.Inputs[0].Offset == Table) {
            ++Pages;
            EXPECT_EQ(Op.Inputs[0].AddressOwnerVA, Owner);
            if (S == Storage::AtPage) {
              EXPECT_EQ(Op.Opcode, NdOp::COPY);
            } else {
              EXPECT_EQ(Op.Opcode, NdOp::INT_ADD);
              EXPECT_EQ(Op.Inputs[1].Offset, 0x20000u - Table);
            }
          }
          if (Op.Addr == 0x10128 && Op.Opcode == NdOp::LOAD)
            ++Entries;
        }
      EXPECT_EQ(Pages, 1u);
      EXPECT_EQ(Entries, 1u);
      if (S == Storage::BeforePage) {
        auto Invalid = Low;
        ASSERT_EQ(Invalid.JumpTables.front().AuthenticatedTableLoads.size(),
                  1u);
        auto Refused = [&] {
          EXPECT_EQ(mips::analyzePICGlobalPointer(Invalid, *Image, nullptr,
                                                  nullptr, nullptr, &Projected),
                    mips::PICStatus::UnmappedGOTPage);
          EXPECT_FALSE(Projected);
        };
        ++Invalid.JumpTables.front().AuthenticatedTableLoads.front().Seq;
        Refused();
        Invalid = Low;
        Invalid.JumpTables.push_back(JT);
        Refused();
        Invalid = Low;
        for (auto &B : Invalid.Blocks)
          for (auto &Op : B.Ops)
            if (Op.Opcode == NdOp::LOAD && Op.Addr == 0x10128)
              Op.MemoryOrdering = NdMemoryOrdering::Acquire;
        Refused();
      }
      Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, sizeof(Code)));
      Image->Symbols.back().Name = "pick";
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = true;
      Options.SourceProjection = true;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      EXPECT_TRUE(Result.Success) << Result.Error;
      ASSERT_TRUE(Result.LlvmModule);
      EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      auto *Function = Result.LlvmModule->getFunction("pick");
      ASSERT_NE(Function, nullptr);
      EXPECT_FALSE(Function->isDeclaration());
    }
  }
}

TEST(MIPSEntryGP, AnUnmappedDynamicLocalGOTPageNeedsStorageToo) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPSN64(A);
    const unsigned W = Wide ? 8 : 4;
    mips_test::ELFBytes File(
        isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32)
                     : A);
    File.dynamicGOT();
    if (isMIPSN32(A))
      File.put(36, 0x80000020, 4);
    File.put(24, 0x10140, W);
    File.put(0x180 + 13 * W, 4, W); // DT_MIPS_LOCAL_GOTNO
    File.put(0x380 + 2 * W, 0x30000, W);
    File.put(0x380 + 3 * W, 0x10310, W);
    // Set up gp in t0 from the procedure address in t9.
    File.put(0x140, 0x3c080001, 4);
    File.put(0x144, Wide ? 0x65088230 : 0x25088230, 4);
    File.put(0x148, Wide ? 0x0119402d : 0x01194021, 4);
    File.put(0x14c, 0x03e00008, 4);
    for (bool Page : {false, true}) {
      SCOPED_TRACE(Page);
      const unsigned Offset = 0x8010 + (Page ? 2 : 3) * W;
      File.put(0x150, (Wide ? 0xdd020000 : 0x8d020000) | Offset, 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->MIPS);
      Image->MIPS->PICGP = 0x18370;
      EXPECT_EQ(Image->MIPS->UnmappedGOTPageSlots,
                std::vector<va_t>{0x10380 + 2 * W});
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      const auto Low =
          CFGBuilder().build(*Image, Decode, Image->Entry, "local_got");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      if (Page)
        EXPECT_THROW(Convert.convert(Low, A, BinaryFormat::ELF),
                     LowToMedConversionError);
      else
        EXPECT_NO_THROW(Convert.convert(Low, A, BinaryFormat::ELF));
    }
  }
}

static mips_test::ELFBytes pageInWritableData(Arch A, va_t Base) {
  using namespace llvm::ELF;
  const bool Wide = isMIPSN64(A);
  const unsigned W = Wide ? 8 : 4;
  mips_test::ELFBytes File(
      isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32) : A);
  const unsigned ABI = isMIPSN32(A) ? EF_MIPS_ABI2 : Wide ? 0 : EF_MIPS_ABI_O32;
  File.put(Wide ? 48 : 36,
           (isMIPS64(A) ? EF_MIPS_ARCH_64R2 : EF_MIPS_ARCH_32R2) | ABI |
               EF_MIPS_CPIC,
           4);
  const va_t GP = Base + 0x8010;
  File.globalPointer(GP);
  File.Bytes.resize(0x500);
  const unsigned P = Wide ? 64 : 52, Step = Wide ? 56 : 32;
  // Move the ABI record past the third program header.
  std::copy_n(File.Bytes.begin() + 0xb8, Wide ? 48 : 24,
              File.Bytes.begin() + 0x180);
  std::fill(File.Bytes.begin() + 0xb8, File.Bytes.begin() + 0x100, 0);
  File.put(P + Step + W, 0x180, W);
  File.put(P + Step + 2 * W, 0x10180, W);
  File.put(Wide ? 56 : 44, 3, 2);
  File.put(P + (Wide ? 4 : 24), PF_R | PF_X, 4);
  File.put(P + 4 * W, 0x200, W);
  File.put(P + 5 * W, 0x200, W);
  const unsigned R = P + 2 * Step;
  File.put(R, PT_LOAD, 4);
  File.put(R + (Wide ? 4 : 24), PF_R | PF_W, 4);
  File.put(R + W, 0x200, W);
  File.put(R + 2 * W, Base, W);
  File.put(R + 3 * W, Base, W);
  File.put(R + 4 * W, 0x40, W);
  File.put(R + 5 * W, 0x40, W);
  File.put(R + (Wide ? 48 : 28), 16, W);

  const char Names[] = "\0.text\0.data\0.got\0.shstrtab";
  std::copy(std::begin(Names), std::end(Names), File.Bytes.begin() + 0x240);
  File.put(Wide ? 40 : 32, 0x300, W);
  File.put(Wide ? 60 : 48, 5, 2);
  File.put(Wide ? 62 : 50, 4, 2);
  const auto Section = [&](unsigned Index, unsigned Name, unsigned Flags,
                           va_t Address, unsigned Offset, unsigned Size) {
    const unsigned S = 0x300 + Index * (Wide ? 64 : 40);
    File.put(S, Name, 4);
    File.put(S + 4, Flags ? SHT_PROGBITS : SHT_STRTAB, 4);
    File.put(S + 8, Flags, W);
    File.put(S + 8 + W, Address, W);
    File.put(S + 8 + 2 * W, Offset, W);
    File.put(S + 8 + 3 * W, Size, W);
  };
  Section(1, 1, SHF_ALLOC | SHF_EXECINSTR, 0x10100, 0x100, 24);
  Section(2, 7, SHF_ALLOC | SHF_WRITE, Base, 0x200, 0x20);
  Section(3, 13, SHF_ALLOC | SHF_WRITE, Base + 0x20, 0x220, 4 * W);
  Section(4, 18, 0, 0, 0x240, sizeof(Names));
  File.put(0x204, 47, 4);
  File.put(0x220 + W, uint64_t{1} << (8 * W - 1), W);
  File.put(0x220 + 2 * W, 0x20000, W);

  // gp = t9 + (gp - entry); v0 = *GOT; return *(v0 + signed_lo).
  const unsigned D = GP - 0x10100;
  File.put(0x100, 0x3c080000 | ((D + 0x8000) >> 16), 4);
  File.put(0x104, (Wide ? 0x65080000 : 0x25080000) | (D & 0xffff), 4);
  File.put(0x108, Wide ? 0x0119402d : 0x01194021, 4);
  File.put(0x10c, (Wide ? 0xdd028010 : 0x8d028010) + 2 * W, 4);
  File.put(0x110, 0x03e00008, 4);
  File.put(0x114, 0x8c420000 | ((Base + 4) & 0xffff), 4);
  return File;
}

TEST(MIPSEntryGP, ALocalPageRetainsTheWritableWordAndItsStorage) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (va_t Base : {0x1fe00, 0x20200}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << '/' << Base);
      auto File = pageInWritableData(A, Base);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      const auto W = Image->getPointerSize();
      const va_t Slot = Base + 0x20 + 2 * W;
      ASSERT_EQ(Image->MIPS->UnmappedGOTPageSlots, std::vector<va_t>{Slot});
      EXPECT_FALSE(readImmutableMIPSGOTPage(*Image, Slot));
      const auto Bindings = collectDataSymbolBindings(*Image);
      ASSERT_TRUE(Bindings.count(Slot));
      const auto &Binding = Bindings.at(Slot);
      EXPECT_EQ(Binding.Definition, Base);
      EXPECT_EQ(Binding.Addend, 0x20000 - static_cast<int64_t>(Base));
      EXPECT_FALSE(Binding.Immutable);
      EXPECT_FALSE(Image->BoundObjectCells.count(Slot));

      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      const auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "peek");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      EXPECT_NO_THROW(Convert.convert(Low, A, BinaryFormat::ELF));

      const auto Refused = [&] {
        EXPECT_FALSE(collectDataSymbolBindings(*Image).count(Slot));
        EXPECT_THROW(Convert.convert(Low, A, BinaryFormat::ELF),
                     LowToMedConversionError);
      };
      Image->BytePatchRanges.emplace_back(Slot + W - 1, 1);
      Refused();
      Image->BytePatchRanges.clear();
      Image->BytePatchRanges.emplace_back(Base + 3, 1);
      Refused();
      Image->BytePatchRanges.clear();
      Image->CodePtrRelocSlots.insert(Slot);
      Refused();
      Image->CodePtrRelocSlots.erase(Slot);
      Segment Other;
      Other.VA = 0x21000;
      Other.Size = W;
      Image->Segments.push_back(std::move(Other));
      Refused();
    }
}

TEST(MIPSEntryGP, RebasedPageHasAnInitializerInEachSourceView) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    const bool Wide = isMIPSN64(A);
    const unsigned W = Wide ? 8 : 4;
    for (bool Dynamic : {false, true}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << '/' << Dynamic);
      auto File = pageInWritableData(A, 0x20200);
      if (Dynamic) {
        // A second local word points directly at the page-relative datum.
        // Both paths must address the same bytes after splitting the GOT.
        File.put(0x220 + 3 * W, 0x20204, W);
        File.put(0x300 + (Wide ? 64 : 40) + 8 + 3 * W, 36, W);
        File.put(0x110, 0x8c490204, 4); // lw t1,0x204(v0)
        File.put(0x114, (Wide ? 0xdd028010 : 0x8d028010) + 3 * W, 4);
        File.put(0x118, 0x8c420000, 4); // lw v0,0(v0)
        File.put(0x11c, 0x03e00008, 4); // jr ra
        File.put(0x120, 0x00491021, 4); // addu v0,v0,t1

        // Replace the ABI record with a dynamic table for four local words.
        const unsigned H = Wide ? 120 : 84;
        File.put(16, llvm::ELF::ET_DYN, 2);
        File.put(H, llvm::ELF::PT_DYNAMIC, 4);
        File.put(H + (Wide ? 4 : 24), llvm::ELF::PF_R, 4);
        File.put(H + W, 0x130, W);
        File.put(H + 2 * W, 0x10130, W);
        File.put(H + 3 * W, 0x10130, W);
        File.put(H + 4 * W, 10 * W, W);
        File.put(H + 5 * W, 10 * W, W);
        File.put(H + (Wide ? 48 : 28), W, W);
        const uint64_t Tags[] = {llvm::ELF::DT_PLTGOT,
                                 0x20220,
                                 llvm::ELF::DT_MIPS_LOCAL_GOTNO,
                                 4,
                                 llvm::ELF::DT_MIPS_GOTSYM,
                                 1,
                                 llvm::ELF::DT_MIPS_SYMTABNO,
                                 1,
                                 llvm::ELF::DT_NULL,
                                 0};
        for (size_t I = 0; I < std::size(Tags); ++I)
          File.put(0x130 + I * W, Tags[I], W);
      }
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      if (Dynamic)
        Image->MIPS->PICGP = 0x28210;
      Image->Symbols.push_back(
          Symbol::makeFunc(Image->Entry, Dynamic ? 36 : 24));
      Image->Symbols.back().Name = "peek";
      Image->ExactDataObjects = {{0x20200, 4}, {0x20204, 4}};
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.SourceProjection = true;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        CEmitterOptions C;
        C.TheArch = A;
        C.Format = BinaryFormat::ELF;
        C.Image = &*Image;
        C.WholeProgram = true;
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        if (LLVM) {
          ASSERT_TRUE(Result.LlvmModule);
          ASSERT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          ASSERT_TRUE(LLVMCEmitter().emit(*Result.LlvmModule, Out, C));
          EXPECT_NE(Text.find("volatile"), std::string::npos) << Text;
        } else {
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, C));
        }
        if (Dynamic) {
          EXPECT_NE(Text.find("[32]"), std::string::npos) << Text;
          EXPECT_EQ(Text.find("unk_20204"), std::string::npos) << Text;
        }
        EXPECT_NE(Text.find("peek("), std::string::npos) << Text;
        EXPECT_NE(Text.find("-512"), std::string::npos) << Text;
      }
      // Neither the resolver nor the raw page may become a local
      // constant. An unknown displacement has no proved storage either.
      File.put(0x110, 0x03e00008, 4); // jr ra
      for (uint32_t Bad : {0x8c420220u, 0u, Wide ? 0x0044102du : 0x00441021u}) {
        SCOPED_TRACE(Bad);
        File.put(0x114, Bad, 4);
        auto Other = ELFLoader().loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Other)) << llvm::toString(Other.takeError());
        if (Dynamic)
          Other->MIPS->PICGP = 0x28210;
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Other));
        const auto Low =
            CFGBuilder().build(*Other, Decode, Other->Entry, "bad");
        ASSERT_TRUE(Low.hasCompleteLiftCoverage());
        LowToMedConverter Convert;
        Convert.setBinaryImage(&*Other);
        EXPECT_THROW(Convert.convert(Low, A, BinaryFormat::ELF),
                     LowToMedConversionError);
      }
    }
  }
}

TEST(MIPSEntryGP, StaticGOTPageMustBeRebasedWhenItsCellIsRead) {
  using namespace llvm::ELF;
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool N32 = isMIPSN32(A);
    mips_test::ELFBytes File(
        N32 ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32) : A);
    const unsigned W = File.Is64 ? 8 : 4;
    const uint32_t ABI = N32 ? EF_MIPS_ABI2 : File.Is64 ? 0 : EF_MIPS_ABI_O32;
    File.put(File.Is64 ? 48 : 36,
             (isMIPS64(A) ? EF_MIPS_ARCH_64R2 : EF_MIPS_ARCH_32R2) | ABI |
                 EF_MIPS_CPIC,
             4);
    File.globalPointer(0x18130);
    File.Bytes.resize(0x400);
    const unsigned P = File.Is64 ? 64 : 52;
    File.put(P + (File.Is64 ? 32 : 16), 0x180, W);
    File.put(P + (File.Is64 ? 40 : 20), 0x180, W);
    File.put(File.Is64 ? 40 : 32, 0x200, W);
    File.put(File.Is64 ? 60 : 48, 4, 2);
    File.put(File.Is64 ? 62 : 50, 2, 2);
    const char Names[] = "\0.got\0.shstrtab\0.text";
    std::copy(std::begin(Names), std::end(Names), File.Bytes.begin() + 0x1a0);
    const unsigned SH = File.Is64 ? 64 : 40, Got = 0x200 + SH, Str = Got + SH;
    File.put(Got, 1, 4);
    File.put(Got + 4, SHT_PROGBITS, 4);
    File.put(Got + 8, SHF_ALLOC | SHF_WRITE, W);
    File.put(Got + 8 + W, 0x10140, W);
    File.put(Got + 8 + 2 * W, 0x140, W);
    File.put(Got + 8 + 3 * W, 4 * W, W);
    File.put(Str, 6, 4);
    File.put(Str + 4, SHT_STRTAB, 4);
    File.put(Str + 8 + 2 * W, 0x1a0, W);
    File.put(Str + 8 + 3 * W, sizeof(Names), W);
    const unsigned Text = Str + SH;
    File.put(Text, 16, 4);
    File.put(Text + 4, SHT_PROGBITS, 4);
    File.put(Text + 8, SHF_ALLOC | SHF_EXECINSTR, W);
    File.put(Text + 8 + W, 0x10100, W);
    File.put(Text + 8 + 2 * W, 0x100, W);
    File.put(Text + 8 + 3 * W, 0x18, W);
    File.put(0x140 + W, uint64_t{1} << (8 * W - 1), W);
    File.put(0x140 + 2 * W, 0x200000, W); // unmapped page base
    File.put(0x140 + 3 * W, 0x10100, W);  // ordinary mapped pointer

    File.put(0x100, 0x3c080001, 4); // lui t0,1
    File.put(0x104, (File.Is64 ? 0x65088030 : 0x25088030), 4);
    File.put(0x108, (File.Is64 ? 0x0119402d : 0x01194021), 4);
    for (bool Page : {false, true})
      for (unsigned Form : {0u, 1u, 2u}) {
        const bool InSlot = Form == 1, Byte = Form == 2;
        SCOPED_TRACE(testing::Message() << Page << '/' << Form);
        const unsigned Offset = 0x8010 + (Page ? 2 : 3) * W;
        const uint32_t Load =
            Byte ? (0x91020000 | (Offset + 1))
                 : ((File.Is64 ? 0xdd020000 : 0x8d020000) | Offset);
        File.put(0x10c, InSlot ? 0x03e00008 : Load, 4);
        File.put(0x110, InSlot ? Load : 0x03e00008, 4);
        File.put(0x114, 0, 4);
        auto Image = ELFLoader().loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        ASSERT_EQ(Image->MIPS->UnmappedGOTPageSlots,
                  std::vector<va_t>{0x10140 + 2 * W});
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        const auto Low =
            CFGBuilder().build(*Image, Decode, Image->Entry, "static_got_page");
        ASSERT_TRUE(Low.hasCompleteLiftCoverage());
        LowToMedConverter Convert;
        Convert.setBinaryImage(&*Image);
        if (Page)
          EXPECT_THROW(Convert.convert(Low, A, BinaryFormat::ELF),
                       LowToMedConversionError);
        else
          EXPECT_NO_THROW(Convert.convert(Low, A, BinaryFormat::ELF));
      }
  }
}

void expectPICAddress(bool N32, bool Little, llvm::ArrayRef<uint32_t> Words,
                      bool Expected, unsigned MinBlocks = 2,
                      std::optional<unsigned> Independent = {}) {
  mips_test::ELFBytes File(N32 ? (Little ? Arch::MIPS32EL : Arch::MIPS32)
                               : (Little ? Arch::MIPS64EL : Arch::MIPS64));
  File.Bytes.resize(0x180);
  File.put(N32 ? 52 + 16 : 64 + 32, File.Bytes.size(), N32 ? 4 : 8);
  File.put(N32 ? 52 + 20 : 64 + 40, File.Bytes.size(), N32 ? 4 : 8);
  File.put(N32 ? 36 : 48, N32 ? 0x80000024 : 0x80000004, 4);
  File.globalPointer(0x18100);
  for (unsigned I = 0; I != std::size(Words); ++I)
    File.put(0x100 + 4 * I, Words[I], 4);
  File.put(0x150, 0x00806025, 4); // or $12,$a0,$zero
  File.put(0x154, 0x03e00008, 4); // jr ra; nop
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, Words.size() * 4));
  Image->Symbols.push_back(Symbol::makeFunc(Image->Entry + 0x50, 12));
  Decoder Decode;
  ASSERT_TRUE(Decode.init(*Image));
  auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "pic_join");
  ASSERT_TRUE(Low.hasCompleteLiftCoverage());
  ASSERT_GE(Low.Blocks.size(), MinBlocks);
  if (Independent)
    Low.ModuleAnalysisRoots.insert(Image->Entry + *Independent);
  LowToMedConverter Convert;
  Convert.setBinaryImage(&*Image);
  const auto Med = Convert.convert(Low, Image->Arch, BinaryFormat::ELF);
  EXPECT_EQ(hasExactAddress(Med, 0x10170), Expected);
}

TEST(MIPSEntryGP, PICJoinsRequireTheSameEntryValueOnEveryIncomingPath) {
  enum class Path {
    BothSave,
    OneClobbers,
    CallsOut,
    IndependentEntry,
    AnnulledSave
  };
  for (bool N32 : {false, true})
    for (bool Little : {false, true})
      for (auto Case : {Path::BothSave, Path::OneClobbers, Path::CallsOut,
                        Path::IndependentEntry, Path::AnnulledSave}) {
        SCOPED_TRACE(testing::Message() << N32 << Little << int(Case));
        const bool Likely = Case == Path::AnnulledSave;
        const uint32_t Save = 0x03206025; // or $12,$t9,$zero
        // The right arm uses a full-width DADDU move, or replaces the saved
        // value with a0. The likely branch saves only in its taken slot.
        const uint32_t Right =
            Case == Path::OneClobbers ? 0x00806025 : 0x0320602d;
        const uint32_t Words[] = {
            0x3c080001,                               // lui $8,1
            Likely ? 0x50800006u : 0x10800006u,       // beq[l] a0,zero,right
            Likely ? Save : 0,                        // delay slot
            Likely ? 0 : Save,                        // left
            Case == Path::CallsOut ? 0x0c004054u : 0, // jal 0x10150
            0,                                        // delay slot
            0x10000002,                               // b join
            0,                                        // delay slot
            Likely ? 0 : Right,                       // right
            0x0080c825,                               // join: or t9,a0,zero
            0x25088000,                               // addiu $8,$8,-0x8000
            N32 ? 0x010c4021u : 0x010c402du,          // (d)addu $8,$8,$12
            0x65028070,                               // daddiu $v0,$8,-0x7f90
            0x03e00008,                               // jr ra
            0};                                       // delay slot
        expectPICAddress(N32, Little, Words, Case == Path::BothSave, 4,
                         Case == Path::IndependentEntry ? std::optional(0x20u)
                                                        : std::nullopt);
      }
}

TEST(MIPSEntryGP, CallResumesWithOnlyThePreservedEntryCarrier) {
  enum class Slot { Empty, Save, ClobberCarrier, ClobberLink };
  for (bool N32 : {false, true})
    for (bool Little : {false, true})
      for (bool Indirect : {false, true})
        for (unsigned Carrier : {12u, 16u, 25u})
          for (Slot Effect : {Slot::Empty, Slot::Save, Slot::ClobberCarrier,
                              Slot::ClobberLink}) {
            SCOPED_TRACE(testing::Message() << N32 << Little << Indirect
                                            << Carrier << int(Effect));
            const uint32_t Save = 0x03200025u | (Carrier << 11);
            uint32_t Delay = 0;
            if (Effect == Slot::Save)
              Delay = Save;
            else if (Effect == Slot::ClobberCarrier)
              Delay = 0x00a00025u | (Carrier << 11);
            else if (Effect == Slot::ClobberLink)
              Delay = 0x00a0f825; // or ra,a1,zero
            const uint32_t Words[] = {
                0x03e08825,                           // or s1,ra,zero
                Effect == Slot::Save ? 0u : Save,     // or carrier,t9,zero
                Indirect ? 0x0080f809u : 0x0c004054u, // jalr a0 / jal 0x10150
                Delay,
                0x3c080001, // lui $8,1
                0x25088000, // addiu $8,$8,-0x8000
                0x01004000u | (Carrier << 16) | (N32 ? 0x21u : 0x2du),
                0x65028070, // daddiu v0,$8,-0x7f90
                0x0220f825, // or ra,s1,zero
                0x03e00008,
                0};
            expectPICAddress(N32, Little, Words,
                             Carrier == 16 && (Effect == Slot::Save ||
                                               Effect == Slot::Empty),
                             1);
          }
}

TEST(MIPSEntryGP, LoopProjectionsHoldOnEveryVisit) {
  for (bool N32 : {false, true})
    for (bool Little : {false, true})
      for (bool AtEntry : {false, true})
        for (bool Clobber : {false, true}) {
          SCOPED_TRACE(testing::Message()
                       << N32 << Little << AtEntry << Clobber);
          std::vector<uint32_t> Words;
          if (!AtEntry)
            Words.push_back(0x03206025); // or $12,$t9,$zero
          const unsigned Carrier = AtEntry ? 25 : 12;
          Words.insert(Words.end(),
                       {0x3c080001, // loop: lui $8,1
                        0x25088000, // addiu $8,$8,-0x8000
                        (0x01004000u | (Carrier << 16) | (N32 ? 0x21u : 0x2du)),
                        0x65028070, // daddiu $v0,$8,-0x7f90
                        0x1480fffb, // bne $a0,$zero,loop
                        Clobber ? (0x00a00025u | (Carrier << 11)) : 0,
                        0x03e00008, 0});
          expectPICAddress(N32, Little, Words, !Clobber);
        }
}

TEST(MIPSEntryGP, ASecondVisitCanLoseTheLastCarrierAcrossACall) {
  for (bool N32 : {false, true})
    for (bool Little : {false, true})
      for (bool Clobber : {false, true}) {
        SCOPED_TRACE(testing::Message() << N32 << Little << Clobber);
        const uint32_t Words[] = {0x03e08825, // or s1,ra,zero
                                  0x03208025, // or s0,t9,zero
                                  0x0c004054, // loop: jal 0x10150
                                  0,
                                  0x10400003, // beq v0,zero,exit
                                  0,
                                  0x1000fffb,                 // b loop
                                  Clobber ? 0x00408025u : 0u, // or s0,v0,zero
                                  0x3c080001,                 // exit: lui $8,1
                                  0x25088000, // addiu $8,$8,-0x8000
                                  0x01104000u | (N32 ? 0x21u : 0x2du),
                                  0x65028070, // daddiu v0,$8,-0x7f90
                                  0x0220f825, // or ra,s1,zero
                                  0x03e00008,
                                  0};
        expectPICAddress(N32, Little, Words, !Clobber, 4);
      }
}

TEST(MIPSEntryGP, BranchLikelyToItsResumeMergesBothSlotStates) {
  for (bool N32 : {false, true})
    for (bool Little : {false, true})
      for (bool Clobber : {false, true}) {
        SCOPED_TRACE(testing::Message() << N32 << Little << Clobber);
        const uint32_t Words[] = {
            0x03206025, // or $12,$t9,$zero
            0x50800001, // beql $a0,$zero,resume
            Clobber ? 0x00a06025u
                    : 0x0320602du, // or $12,$a1,$zero / daddu $12,$t9,$zero
            0x0080c825,            // resume: or $t9,$a0,$zero
            0x3c080001,
            0x25088000,
            N32 ? 0x010c4021u : 0x010c402du,
            0x65028070,
            0x03e00008,
            0};
        expectPICAddress(N32, Little, Words, !Clobber);
      }
}

TEST(MIPSFloatingResult, ComplexResultsKeepTheirClassAndBothRegisters) {
  for (const auto Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                            Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    for (const uint16_t Bytes : {4, 8}) {
      for (const auto Mode :
           {InstructionMode::MIPSClassic, InstructionMode::MIPS16,
            InstructionMode::MicroMIPS}) {
        SCOPED_TRACE(testing::Message() << getArchName(Target) << ':' << Bytes
                                        << ':' << static_cast<unsigned>(Mode));
        auto Pointer = NdType::makePtr();
        Pointer->Size = getTargetRegInfo(Target).PointerSize;
        const auto Result = NdType::makeComplex(Bytes);
        const auto Signature = floatingCallArguments(
            Target, BinaryFormat::ELF, Result, {Pointer}, std::nullopt, Mode);
        if (isMIPS64(Target) && Mode == InstructionMode::MIPS16) {
          EXPECT_FALSE(Signature);
          continue;
        }
        ASSERT_TRUE(Signature);
        EXPECT_TRUE(Signature->ReturnComplex);
        EXPECT_EQ(Signature->ReturnElements, 2u);
        const auto Types =
            floatingCallTypes(Target, BinaryFormat::ELF, *Signature);
        ASSERT_TRUE(Types);
        EXPECT_TRUE(equalSourceTypes(Result, Types->Result));
        EXPECT_EQ(Types->Parameters.size(), 1u);
        auto Corrupt = *Signature;
        Corrupt.ReturnComplex = false;
        EXPECT_FALSE(floatingCallTypes(Target, BinaryFormat::ELF, Corrupt));
        Corrupt = *Signature;
        Corrupt.ReturnElements = 1;
        EXPECT_FALSE(floatingCallTypes(Target, BinaryFormat::ELF, Corrupt));
        SourceCallTypeHint Call;
        Call.Signature.ReturnType = Result;
        Call.Signature.Parameters = {{"input", Pointer}};
        std::string Error;
        ASSERT_TRUE(
            assignAnalystCallABI(Call, Target, BinaryFormat::ELF, Error, Mode))
            << Error;
        ASSERT_EQ(Call.Signature.ReturnComponents.size(), 2u);
        for (unsigned I = 0; I != 2; ++I) {
          const auto &Part = Call.Signature.ReturnComponents[I];
          EXPECT_EQ(Part.Kind, SourceABICarrierKind::FloatingRegister);
          EXPECT_EQ(Part.RegisterOffset, mipsreg::w(2 * I));
          EXPECT_EQ(Part.ValueBytes, Bytes);
        }
        Call.Signature.ReturnComponents[1].RegisterOffset = mipsreg::w(1);
        EXPECT_FALSE(validateSourceABI(Call.Signature, Error));
        auto Record = NdType::makeStruct(
            {NdType::makeFloat(Bytes), NdType::makeFloat(Bytes)});
        Record->Passing = NdRecordPassing::ByValue;
        EXPECT_FALSE(floatingCallArguments(Target, BinaryFormat::ELF, Record,
                                           {Pointer}));
        EXPECT_FALSE(
            floatingCallArguments(Target, BinaryFormat::ELF, Result, {Result}));
        EXPECT_FALSE(floatingCallArguments(Target, BinaryFormat::ELF, Result,
                                           {NdType::makeFloat(8)}, 1, Mode));
      }
    }
  }
}

TEST(MIPSFloatingResult, DeclaredComplexCallsRequireCompleteFloatingCarriers) {
  for (const auto Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                            Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (const uint16_t Bytes : {4, 8})
      for (unsigned Variant = 0; Variant != 4; ++Variant) {
        SCOPED_TRACE(getArchName(Target));
        SCOPED_TRACE(Bytes);
        SCOPED_TRACE(Variant);
        auto Hint = std::make_shared<SourceCallTypeHint>();
        Hint->CallKind = SourceCallTypeHint::Kind::Analyst;
        Hint->AnalystSite =
            SourceCallOccurrenceKey{0x10010, 0, NdOp::INDIR_CALL, 0};
        Hint->Signature.ReturnType = NdType::makeComplex(Bytes);
        std::string Error;
        ASSERT_TRUE(
            assignAnalystCallABI(*Hint, Target, BinaryFormat::ELF, Error))
            << Error;
        const uint16_t CarrierBytes = Variant == 2 ? 12 - Bytes : Bytes;
        auto Carrier = NdType::makeStruct(
            {NdType::makeFloat(CarrierBytes),
             Variant == 1 ? NdType::makeInt(CarrierBytes)
                          : NdType::makeFloat(CarrierBytes)});
        ASSERT_TRUE(Carrier);
        Carrier->RegisterReturnRecord = Variant != 3;
        auto Pointer =
            NdType::makePtr(NdType::makeFunc(Hint->Signature.ReturnType, {}));
        Pointer->Size = getTargetRegInfo(Target).PointerSize;
        MedVar Parameter;
        Parameter.Kind = MedVar::Param;
        Parameter.Id = 0;
        Parameter.Size = Pointer->Size;
        Parameter.TheArch = Target;
        auto Call = HighExpr::makeCall("indirect", 0, {});
        Call->Type = Carrier;
        Call->IsIndirectCall = true;
        Call->IndirectTarget = HighExpr::makeVar(Parameter, Pointer);
        Call->CallSiteAddr = 0x10010;
        Call->SourceCallHint = Hint;
        HighFunc Function;
        Function.Name = "complex_callback";
        Function.Entry = 0x10000;
        Function.ReturnType = Carrier;
        Function.Params.push_back({"callback", Pointer});
        HighStmt Return;
        Return.Kind = StmtKind::Return;
        Return.RetVal = Call;
        if (Variant == 0) {
          // Keep two field reads of the same call result. Its local must
          // retain the emitted register record, not the callee's complex type.
          MedVar Temporary;
          Temporary.Kind = MedVar::Temp;
          Temporary.Id = 33;
          Temporary.Size = Carrier->Size;
          Temporary.TheArch = Target;
          auto Value = HighExpr::makeVar(Temporary, Carrier);
          HighStmt Assign;
          Assign.Kind = StmtKind::Assign;
          Assign.Dst = Value;
          Assign.Val = Call;
          Function.Body.push_back(std::move(Assign));
          Return.RetVal = HighExpr::makeBinop(
              NdOp::FLOAT_ADD, HighExpr::makeRecordField(Value, 0, Bytes),
              HighExpr::makeRecordField(Value, Bytes, Bytes));
          Function.ReturnType = NdType::makeFloat(Bytes);
        }
        Function.Body.push_back(std::move(Return));
        CEmitterOptions Options;
        Options.TheArch = Target;
        Options.Format = BinaryFormat::ELF;
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        if (Variant == 0) {
          ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options));
          EXPECT_NE(Text.find("__real__"), std::string::npos) << Text;
          EXPECT_NE(Text.find("__imag__"), std::string::npos) << Text;
          EXPECT_NE(Text.find("struct nd_record_r2_"), std::string::npos)
              << Text;
          EXPECT_EQ(Text.find("_Complex t33"), std::string::npos) << Text;
        } else {
          EXPECT_THROW(HighCEmitter().emit({Function}, Out, Options),
                       std::invalid_argument);
        }
      }
}

TEST(MIPSRecordSource, DebugLayoutAloneCannotChangeThePhysicalReturnClass) {
  // These words are returned in v0/v1. A complete debug declaration of two
  // doubles would return in f0/f2; retaining its fields must not silently
  // change that calling convention without a bound source entry contract.
  const auto Carrier = NdType::makeStruct(
      {NdType::makeInt(8, false), NdType::makeInt(8, false)});
  Carrier->RegisterReturnRecord = true;
  const auto Declared =
      NdType::makeStruct({NdType::makeFloat(8), NdType::makeFloat(8)});
  Declared->Passing = NdRecordPassing::ByValue;
  Declared->SourceName = "declared_floating_result";
  class RecordDebug final : public NullDebugContext {
  public:
    FunctionSym Function;
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      return Address == Function.Addr ? std::optional(Function) : std::nullopt;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  Debug.Function.Addr = 0x10000;
  Debug.Function.Name = "record_result";
  Debug.Function.ReturnType = Declared;
  Debug.Function.PlatformConvention = true;
  HighFunc Function;
  Function.Entry = Debug.Function.Addr;
  Function.Name = Debug.Function.Name;
  Function.ReturnType = Carrier;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeRecord(
      Carrier, {HighExpr::makeConst(0x3ff0000000000000, 8),
                HighExpr::makeConst(0x4000000000000000, 8)});
  Function.Body.push_back(std::move(Return));
  for (Arch Target :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(Target));
    CEmitterOptions Options;
    Options.TheArch = Target;
    Options.Format = BinaryFormat::ELF;
    Options.EmitComments = false;
    std::string RawText, DeclaredText;
    llvm::raw_string_ostream Raw(RawText), WithDeclaration(DeclaredText);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Raw, Options));
    try {
      ASSERT_TRUE(
          HighCEmitter().emit({Function}, WithDeclaration, Options, &Debug));
      EXPECT_EQ(DeclaredText, RawText);
    } catch (const std::invalid_argument &Error) {
      // An unsupported value bridge may refuse emission. It may not publish
      // C whose declared result uses another register bank.
      EXPECT_NE(std::string(Error.what()).find("record"), std::string::npos)
          << Error.what();
    }
  }
}

TEST(MIPSFloatingResult, IntegerExtensionRequiresAnEntryDeclarationAndFP64) {
  for (const auto Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                            Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(Target));
    BinaryImage Image;
    Image.Arch = Target;
    Image.MIPS.emplace();
    Image.MIPS->ISARevision = 6;
    const auto Signature =
        floatingCallArguments(Target, BinaryFormat::ELF,
                              NdType::makeInt(1, true), {NdType::makeFloat(8)});
    ASSERT_TRUE(Signature);
    MedFunc Function;
    Function.Entry = 0x10000;
    const auto Inferred = NdType::makeInt(4, true);
    Function.ReturnType = Inferred;
    const std::map<va_t, FloatingCallArguments> Declared{
        {Function.Entry, *Signature}};
    discardUnobservedMIPSFPUpperBits(Function, Image, Declared, nullptr);
    EXPECT_FALSE(Function.HasDeclaredMIPSIntegerResult);
    EXPECT_EQ(Function.ReturnType, Inferred);
    Image.MIPS->FPABI = isMIPS64(Target) ? 1 : 6;
    discardUnobservedMIPSFPUpperBits(Function, Image, {}, nullptr);
    EXPECT_FALSE(Function.HasDeclaredMIPSIntegerResult);
    EXPECT_EQ(Function.ReturnType, Inferred);
    discardUnobservedMIPSFPUpperBits(Function, Image, Declared, nullptr);
    EXPECT_TRUE(Function.HasDeclaredMIPSIntegerResult);
    ASSERT_TRUE(Function.ReturnType);
    EXPECT_EQ(Function.ReturnType->Size, 1u);
    EXPECT_TRUE(Function.ReturnType->IsSigned);
  }
}

TEST_P(MIPSPipeline, ScalarFPBitReturnRetainsObservedUnknownUpperWords) {
  for (unsigned Revision : {2u, 6u})
    for (bool HighWord : {false, true}) {
      SCOPED_TRACE(Revision);
      SCOPED_TRACE(HighWord);
      mips_test::ELFBytes File(GetParam());
      File.abiFlags();
      if (Revision == 6)
        File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000 : 0x90001000, 4);
      File.Bytes[0xe3] = Revision;
      File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = File.Is64 ? 1 : 6;
      // mtc1 a0,f0; mtc1 a1,f2; add.s f4,f0,f2; mfc1/mfhc1 v0,f4; jr; nop
      const uint32_t Words[] = {0x44840000,
                                0x44851000,
                                0x46020100,
                                HighWord ? 0x44622000u : 0x44022000u,
                                Revision == 6 ? 0x03e00009u : 0x03e00008u,
                                0};
      for (unsigned I = 0; I < std::size(Words); ++I)
        File.put(0x100 + I * 4, Words[I], 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      auto Symbol = Symbol::makeFunc(Image->Entry, sizeof(Words));
      Symbol.Name = "fp_bits";
      Image->Symbols.push_back(std::move(Symbol));
      for (bool LLVM : {false, true}) {
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        if (LLVM) {
          EXPECT_EQ(Result.Success, !HighWord) << Result.Error;
          if (Result.Success)
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        } else {
          ASSERT_TRUE(Result.Success) << Result.Error;
          CEmitterOptions C;
          C.TheArch = GetParam();
          C.Format = BinaryFormat::ELF;
          C.Image = &*Image;
          std::string Text;
          llvm::raw_string_ostream Output(Text);
          if (HighWord)
            EXPECT_THROW(HighCEmitter().emit(Result.HighFuncs, Output, C),
                         std::runtime_error);
          else
            EXPECT_NO_THROW(HighCEmitter().emit(Result.HighFuncs, Output, C));
        }
      }
    }
}

TEST_P(MIPSPipeline, DoubleResultDiscardsOnlyOverwrittenUnknownFPRWords) {
  for (unsigned Revision : {2u, 6u})
    for (bool HighWord : {false, true}) {
      SCOPED_TRACE(Revision);
      SCOPED_TRACE(HighWord);
      mips_test::ELFBytes File(GetParam());
      File.abiFlags();
      if (Revision == 6)
        File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000 : 0x90001000, 4);
      File.Bytes[0xe3] = Revision;
      File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = File.Is64 ? 1 : 6;
      // MTC1 leaves f0's upper word unpredictable. CVT.D.W reads only the
      // defined low word, then replaces all of f0; ADD.D observes both words.
      const uint32_t Words[] = {0x44840000,
                                HighWord ? 0x46200000u : 0x46800021u,
                                Revision == 6 ? 0x03e00009u : 0x03e00008u, 0};
      for (unsigned I = 0; I < std::size(Words); ++I)
        File.put(0x100 + I * 4, Words[I], 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      auto Symbol = Symbol::makeFunc(Image->Entry, sizeof(Words));
      Symbol.Name = "fp_double";
      Image->Symbols.push_back(std::move(Symbol));
      for (bool LLVM : {false, true}) {
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        if (LLVM) {
          EXPECT_EQ(Result.Success, !HighWord) << Result.Error;
          if (Result.Success)
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        } else {
          ASSERT_TRUE(Result.Success) << Result.Error;
          CEmitterOptions C;
          C.TheArch = GetParam();
          C.Format = BinaryFormat::ELF;
          C.Image = &*Image;
          std::string Text;
          llvm::raw_string_ostream Output(Text);
          if (HighWord)
            EXPECT_THROW(HighCEmitter().emit(Result.HighFuncs, Output, C),
                         std::runtime_error);
          else
            EXPECT_NO_THROW(HighCEmitter().emit(Result.HighFuncs, Output, C));
        }
      }
    }
}

TEST_P(MIPSPipeline, MixedFloatingEntryKeepsSourceParameterOrder) {
  mips_test::ELFBytes File(GetParam());
  File.abiFlags();
  File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000 : 0x90001000, 4);
  File.Bytes[0xe3] = 6;
  File.Bytes[0xe5] = 2;
  File.Bytes[0xe7] = File.Is64 ? 1 : 6;
  // double kernel(double value, int bias): value + (double)bias.
  // The double consumes one n64 position, or two o32 word positions.
  const uint32_t Words[] = {File.Is64 ? 0x44851000u : 0x44861000u, 0x468010a1,
                            0x46226000, 0x03e00009, 0};
  for (size_t I = 0; I != std::size(Words); ++I)
    File.put(0x100 + I * 4, Words[I], 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto Symbol = Symbol::makeFunc(Image->Entry, sizeof(Words));
  Symbol.Name = "fp_mixed_entry";
  Image->Symbols.push_back(std::move(Symbol));
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {Image->Entry};
  Options.LiftMode = true;
  Options.EmitDumpOutput = false;
  auto Result = Pipeline().run(*Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_EQ(Result.MedFuncs.size(), 1u);
  const auto &Function = Result.MedFuncs.front();
  ASSERT_EQ(Function.Params.size(), 2u);
  EXPECT_EQ(Function.Params[0].RegOff, mipsreg::w(12));
  EXPECT_EQ(Function.Params[0].Size, 8);
  EXPECT_EQ(Function.Params[1].RegOff, mipsreg::r(File.Is64 ? 5 : 6));
  ASSERT_NE(Result.LlvmModule, nullptr);
  EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
  const auto *Body = Result.LlvmModule->getFunction("fp_mixed_entry");
  ASSERT_NE(Body, nullptr);
  ASSERT_EQ(Body->arg_size(), 2u);
  EXPECT_TRUE(Body->getArg(0)->getType()->isDoubleTy());
  EXPECT_TRUE(Body->getArg(1)->getType()->isIntegerTy());
}

TEST_P(MIPSPipeline, ScalarFloatingEntryAndResultFollowHardFloatABI) {
  for (unsigned Bytes : {4u, 8u}) {
    SCOPED_TRACE(Bytes);
    mips_test::ELFBytes File(GetParam());
    File.abiFlags();
    File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000 : 0x90001000, 4);
    File.Bytes[0xe3] = 6;
    File.Bytes[0xe5] = 2;
    File.Bytes[0xe7] = File.Is64 ? 1 : 6;
    // ADD.S/D f0,f12,f13 (n64), or f14 (o32); JR ra; NOP.
    File.put(
        0x100,
        (File.Is64 ? 0x460d6000 : 0x460e6000) | (Bytes == 8 ? 0x200000 : 0), 4);
    File.put(0x104, 0x03e00009, 4);
    File.put(0x108, 0, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Symbol = Symbol::makeFunc(Image->Entry, 12);
    Symbol.Name = "fp_entry";
    Image->Symbols.push_back(std::move(Symbol));
    for (bool LLVM : {false, true}) {
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Function = Result.MedFuncs.front();
      ASSERT_EQ(Function.Params.size(), 2u);
      EXPECT_EQ(Function.Params[0].RegOff, mipsreg::w(12));
      EXPECT_EQ(Function.Params[1].RegOff, mipsreg::w(File.Is64 ? 13 : 14));
      ASSERT_NE(Function.ReturnType, nullptr);
      EXPECT_EQ(Function.ReturnType->Kind, NdTypeKind::Float);
      EXPECT_EQ(Function.ReturnType->Size, Bytes);
      if (LLVM) {
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        const auto *Body = Result.LlvmModule->getFunction("fp_entry");
        ASSERT_NE(Body, nullptr);
        EXPECT_TRUE(Bytes == 8 ? Body->getReturnType()->isDoubleTy()
                               : Body->getReturnType()->isFloatTy());
        ASSERT_EQ(Body->arg_size(), 2u);
        for (const auto &Argument : Body->args())
          EXPECT_TRUE(Bytes == 8 ? Argument.getType()->isDoubleTy()
                                 : Argument.getType()->isFloatTy());
      }
    }
  }
}

TEST_P(MIPSPipeline, PairedFR0EntryAndResultFollowO32ABI) {
  if (isMIPS64(GetParam()))
    return;
  for (unsigned Bytes : {4u, 8u}) {
    SCOPED_TRACE(Bytes);
    mips_test::ELFBytes File(GetParam());
    File.abiFlags();
    File.Bytes[0xe3] = 2;
    File.Bytes[0xe5] = 1;
    File.Bytes[0xe7] = 1;
    // ADD.S/D f0,f12,f13 (n64), or f14 (o32); JR ra; NOP.
    File.put(
        0x100,
        (File.Is64 ? 0x460d6000 : 0x460e6000) | (Bytes == 8 ? 0x200000 : 0), 4);
    File.put(0x104, 0x03e00008, 4);
    File.put(0x108, 0, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Symbol = Symbol::makeFunc(Image->Entry, 12);
    Symbol.Name = "fp_entry";
    Image->Symbols.push_back(std::move(Symbol));
    for (bool LLVM : {false, true}) {
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Function = Result.MedFuncs.front();
      ASSERT_EQ(Function.Params.size(), 2u);
      EXPECT_EQ(Function.Params[0].RegOff, mipsreg::w(12));
      EXPECT_EQ(Function.Params[1].RegOff, mipsreg::w(File.Is64 ? 13 : 14));
      ASSERT_NE(Function.ReturnType, nullptr);
      EXPECT_EQ(Function.ReturnType->Kind, NdTypeKind::Float);
      EXPECT_EQ(Function.ReturnType->Size, Bytes);
      if (LLVM) {
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        const auto *Body = Result.LlvmModule->getFunction("fp_entry");
        ASSERT_NE(Body, nullptr);
        EXPECT_TRUE(Bytes == 8 ? Body->getReturnType()->isDoubleTy()
                               : Body->getReturnType()->isFloatTy());
        ASSERT_EQ(Body->arg_size(), 2u);
        for (const auto &Argument : Body->args())
          EXPECT_TRUE(Bytes == 8 ? Argument.getType()->isDoubleTy()
                                 : Argument.getType()->isFloatTy());
      }
    }
  }
}

TEST_P(MIPSPipeline, FR0ScratchPairDoesNotConsumeAnIncomingArgument) {
  if (isMIPS64(GetParam()))
    return;
  for (const auto &Words : std::vector<std::vector<uint32_t>>{
           // Linear scratch pair, then use both physical words.
           {0x46206386, 0x44861000, 0x468010a1, 0x46227000, 0x03e00008, 0},
           // Both sides of a diamond define f14/f15 from the incoming f12/f13.
           {0x44861000, 0x468010a1, 0x04c10004, 0, 0x46206386, 0x10000002, 0,
            0x46206386, 0x46227000, 0x03e00008, 0}}) {
    SCOPED_TRACE(Words.size());
    mips_test::ELFBytes File(GetParam());
    File.Bytes.resize(0x140);
    File.put(52 + 16, File.Bytes.size(), 4);
    File.put(52 + 20, File.Bytes.size(), 4);
    File.abiFlags();
    File.Bytes[0xe3] = 2;
    File.Bytes[0xe5] = 1;
    File.Bytes[0xe7] = 1;
    for (unsigned I = 0; I < std::size(Words); ++I)
      File.put(0x100 + I * 4, Words[I], 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, Words.size() * 4));
    for (bool LLVM : {false, true}) {
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      const auto &Function = Result.MedFuncs.front();
      ASSERT_EQ(Function.Params.size(), 2u);
      EXPECT_EQ(Function.Params[0].RegOff, mipsreg::w(12));
      EXPECT_EQ(Function.Params[1].RegOff, mipsreg::r(6));
      EXPECT_EQ(Function.FPParamScalarBytes.at(mipsreg::w(12)), 8u);
      ASSERT_NE(Function.ReturnType, nullptr);
      EXPECT_EQ(Function.ReturnType->Kind, NdTypeKind::Float);
      EXPECT_EQ(Function.ReturnType->Size, 8u);
      if (LLVM)
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    }
  }
}

TEST_P(MIPSPipeline, SinglePrecisionUpperWordCannotEscapeToMemory) {
  mips_test::ELFBytes File(GetParam());
  File.abiFlags();
  File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000 : 0x90001000, 4);
  File.Bytes[0xe3] = 6;
  File.Bytes[0xe5] = 2;
  File.Bytes[0xe7] = File.Is64 ? 1 : 6;
  // ADD.S f0,f12,f12; MFHC1 $8,f0; SW $8,0(a2); JR ra; NOP.
  // Only the low word is returned, but memory observes the unknown high word.
  const uint32_t Words[] = {0x460c6000, 0x44680000, 0xacc80000, 0x03e00009, 0};
  for (size_t I = 0; I < std::size(Words); ++I)
    File.put(0x100 + I * 4, Words[I], 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, sizeof(Words)));
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {Image->Entry};
  Options.LiftMode = true;
  Options.EmitDumpOutput = false;
  auto Result = Pipeline().run(*Image, Context, Options);
  EXPECT_FALSE(Result.Success);
  EXPECT_NE(Result.Error.find("architecturally unpredictable"),
            std::string::npos)
      << Result.Error;
}

TEST(MIPSScalarCalls, IntegerCallsDoNotRequireFloatingPointProfiles) {
  for (const Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                            Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(Target));
    const bool Wide = isMIPS64(Target);
    const bool NarrowPointer =
        Target == Arch::MIPS64N32 || Target == Arch::MIPS64N32EL;
    mips_test::ELFBytes File(
        NarrowPointer
            ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
            : Target);
    File.abiFlags();
    if (NarrowPointer) {
      File.put(36, 0x80000020, 4);
      File.Bytes[0xe2] = 64;
      File.Bytes[0xe4] = 2;
    }
    const uint32_t Words[] = {
        Wide ? 0x67bdffe0u : 0x27bdffe0u, // allocate 32 bytes
        Wide ? 0xffbf0018u : 0xafbf001cu, // save the incoming link
        0x0c004080u,
        0,           // call 0x10200; nop
        0x24020007u, // return a constant after the call
        Wide ? 0xdfbf0018u : 0x8fbf001cu,
        0x03e00008u,
        Wide ? 0x67bd0020u : 0x27bd0020u};
    for (unsigned I = 0; I < std::size(Words); ++I)
      File.put(0x100 + I * 4, Words[I], 4);
    auto Pointer = NdType::makePtr();
    Pointer->Size = getTargetRegInfo(Target).PointerSize;
    struct SignatureCase {
      TypeRef Result;
      std::vector<TypeRef> Parameters;
      bool NeedsFloating;
    };
    const SignatureCase Signatures[] = {
        {NdType::makeVoid(), {}, false},
        {NdType::makeInt(4), {NdType::makeInt(4)}, false},
        {Pointer, {Pointer}, false},
        {NdType::makeVoid(), {NdType::makeFloat(4)}, true},
        {NdType::makeFloat(8), {}, true}};
    // Unspecified, soft-float and o32 FPXX do not establish the scalar FPR
    // profile. None is needed by a complete integer/pointer/void call.
    for (const uint8_t Profile : {0, 3, 5}) {
      SCOPED_TRACE(Profile);
      File.Bytes[0xe7] = Profile;
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      const auto Low =
          CFGBuilder().build(*Image, Decode, Image->Entry, "scalar_call");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      for (const auto &Case : Signatures) {
        SCOPED_TRACE(Case.NeedsFloating);
        SCOPED_TRACE(static_cast<int>(Case.Result->Kind));
        const auto Signature = floatingCallArguments(
            Target, BinaryFormat::ELF, Case.Result, Case.Parameters);
        ASSERT_TRUE(Signature);
        const std::map<va_t, FloatingCallArguments> Calls{
            {0x10200, *Signature}};
        Convert.setCallEntryFloatingArguments(&Calls);
        if (Case.NeedsFloating)
          EXPECT_THROW(Convert.convert(Low, Target, BinaryFormat::ELF),
                       LowToMedConversionError);
        else {
          EXPECT_NO_THROW(Convert.convert(Low, Target, BinaryFormat::ELF));
          auto Invalid = Calls;
          Invalid.begin()->second.ReturnBytes = 3;
          EXPECT_THROW(
              requireMIPSSourceVectors(Low, Target, &*Image, &Invalid, nullptr),
              LowToMedConversionError);
        }
      }
    }
  }
}

TEST(MIPSScalarCalls, LargeFileSeekUsesAnAlignedPairAndAStackArgument) {
  enum class Call {
    Stub,
    Slot,
    PIC,
    ChangedGP,
    OtherSlot,
    OtherName,
    PatchedSlot,
    PatchedBody
  };
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL})
    for (Call Via :
         {Call::Stub, Call::Slot, Call::PIC, Call::ChangedGP, Call::OtherSlot,
          Call::OtherName, Call::PatchedSlot, Call::PatchedBody}) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(int(Via));
      const bool ThroughSlot = Via != Call::Stub;
      const bool PIC = ThroughSlot && Via != Call::Slot;
      const bool Known =
          Via == Call::Stub || Via == Call::Slot || Via == Call::PIC;
      const unsigned Load = PIC ? 0x8f99ff00 : 0x8c194000; // gp-256 or 0x4000
      mips_test::ELFBytes File(Target);
      File.Bytes.resize(0x180);
      File.put(52 + 16, File.Bytes.size(), 4);
      File.put(52 + 20, File.Bytes.size(), 4);
      const uint32_t Caller[] = {
          0x3c1cffff,
          0x279c4000,
          0x0399e021, // gp = t9 - 0xc000
          0x10800002,
          0,                                         // beqz a0,join; nop
          Via == Call::ChangedGP ? 0x0000e025u : 0u, // one path zeroes gp
          0x27bdffe0,
          0xafbf001c, // frame and saved link
          0x24040007,
          0x24050008, // fd and a spare word in a1
          0x2406fffe,
          0x2407fffd, // a2, a3 hold the offset
          0x24080002,
          0xafa80010, // whence at sp+16
          ThroughSlot ? Load : 0u,
          ThroughSlot ? 0x0320f809u : 0x0c004058u,
          0,          // jalr t9 or jal stub
          0x00431026, // xor v0,v0,v1 observes both result registers
          0x8fbf001c,
          0x03e00008,
          0x27bd0020};
      for (unsigned I = 0; I < std::size(Caller); ++I)
        File.put(0x100 + I * 4, Caller[I], 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, sizeof(Caller)));
      Import Seek;
      Seek.Name = Via == Call::OtherName ? "other" : "lseek64";
      Seek.IATAddr = Via == Call::OtherSlot ? 0x4004 : 0x4000;
      Image->Imports.push_back(Seek);
      if (PIC)
        Image->MIPS->PICGP = 0x4100;
      if (Via == Call::PatchedSlot)
        Image->BytePatchRanges.emplace_back(Seek.IATAddr + 1, 1);
      if (Via == Call::PatchedBody)
        Image->BytePatchRanges.emplace_back(Image->Entry + 4, 1);
      if (!ThroughSlot)
        Image->ImportStubIndices[0x10160] = 0;
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      unsigned Seen = 0;
      for (const auto &Block : Result.MedFuncs.front().Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
            continue;
          ++Seen;
          EXPECT_EQ(bool(Op.ScalarCallSignature), Known);
          if (!Op.ScalarCallSignature)
            continue;
          ASSERT_EQ(Op.NumInputs, 4u);
          EXPECT_EQ(Op.Output.Size, 8u);
          EXPECT_EQ(Op.Inputs[1].Size, 4u);
          EXPECT_EQ(Op.Inputs[2].Size, 8u);
          EXPECT_EQ(Op.Inputs[3].Size, 4u);
          const auto &Params = Op.ScalarCallSignature->Scalars;
          const auto GPRs =
              getTargetRegInfo(Target).integerArgumentLayout(BinaryFormat::ELF);
          ASSERT_EQ(Params.size(), 3u);
          EXPECT_EQ(Params[0].Register, GPRs.Registers[0]);
          EXPECT_EQ(Params[1].Register, GPRs.Registers[2]);
          EXPECT_EQ(Params[2].Kind, SourceABICarrierKind::Stack);
          EXPECT_EQ(Params[2].StackOffset, 16);
        }
      EXPECT_EQ(Seen, 1u);
    }
}

llvm::Expected<BinaryImage>
scalarImportImage(Arch A, const char *Name, llvm::ArrayRef<uint32_t> Caller,
                  llvm::ArrayRef<uint32_t> Wrapper = {}) {
  mips_test::ELFBytes File(
      isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32) : A);
  if (isMIPSN32(A))
    File.put(36, llvm::ELF::EF_MIPS_ARCH_64R2 | llvm::ELF::EF_MIPS_ABI2, 4);
  File.Bytes.resize(0x180 + Wrapper.size() * sizeof(uint32_t));
  const unsigned Pointer = File.Is64 ? 8 : 4;
  const unsigned PH = File.Is64 ? 64 : 52;
  File.put(PH + 4 * Pointer, File.Bytes.size(), Pointer);
  File.put(PH + 5 * Pointer, File.Bytes.size(), Pointer);
  for (unsigned I = 0; I < Caller.size(); ++I)
    File.put(0x100 + I * 4, Caller[I], 4);
  for (unsigned I = 0; I < Wrapper.size(); ++I)
    File.put(0x180 + I * 4, Wrapper[I], 4);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  if (!Image)
    return Image.takeError();
  Image->Symbols.push_back(
      Symbol::makeFunc(Image->Entry, Caller.size() * sizeof(uint32_t)));
  if (!Wrapper.empty()) {
    Image->Symbols.back().Name = "publish";
    Image->Symbols.push_back(
        Symbol::makeFunc(0x10180, Wrapper.size() * sizeof(uint32_t)));
    Image->Symbols.back().Name = "provide";
  }
  Import Entry;
  Entry.Name = Name;
  Entry.IATAddr = 0x4000;
  Image->Imports.push_back(Entry);
  Image->ImportStubIndices[0x10160] = 0;
  return Image;
}

TEST(MIPSScalarCalls, VoidCallClobbersTheResultOnlyOnItsOwnEdge) {
  enum class ResultPath { Unwritten, Incidental, Explicit };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const bool Wide = isMIPS64(A);
    for (auto Path : {ResultPath::Unwritten, ResultPath::Incidental,
                      ResultPath::Explicit}) {
      SCOPED_TRACE(int(Path));
      const uint32_t Caller[] = {
          Wide ? 0x67bdffd0u : 0x27bdffd0u,
          Wide ? 0xffbf0028u : 0xafbf0028u,
          0x10800003,                                       // beqz a0,restore
          Path == ResultPath::Unwritten ? 0u : 0x2402000bu, // li v0,11
          0x0c004058,                                       // jal free
          0,
          Wide ? 0xdfbf0028u : 0x8fbf0028u,
          Path == ResultPath::Explicit ? 0x24020007u : 0u, // li v0,7
          0x03e00008,
          Wide ? 0x67bd0030u : 0x27bd0030u};
      auto Image = scalarImportImage(A, "free", Caller);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_EQ(Image->Arch, A);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        EXPECT_EQ(Result.MedFuncs.front().ReturnsNoValue,
                  Path != ResultPath::Explicit);
      }
    }
  }
}

TEST(MIPSScalarCalls, ReturnedDestinationKeepsTheOriginOfItsArgument) {
  enum class Input { Incoming, Frame, Other, Patched };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (Input Case :
         {Input::Incoming, Input::Frame, Input::Other, Input::Patched}) {
      SCOPED_TRACE(int(Case));
      // Publish the returned destination and continue reading it. The
      // store is not the last operation before the link reload.
      const uint32_t Caller[] = {
          0x67bdffd0,
          0xffbf0028,
          0xffb00020,
          0x00e08025,                               // move s0,a3
          0x0c004058,                               // jal import stub
          Case == Input::Frame ? 0x67a40010u : 0u,  // daddiu a0,sp,16
          isMIPSN32(A) ? 0xae020000u : 0xfe020000u, // sw/sd v0,0(s0)
          0x90420000,                               // lbu v0,0(v0)
          0xdfb00020,
          0xdfbf0028,
          0x03e00008,
          0x67bd0030};
      auto Image = scalarImportImage(
          A, Case == Input::Other ? "stpcpy" : "strcpy", Caller);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->MIPS->FPABI = 1;
      if (Case == Input::Patched)
        Image->BytePatchRanges.emplace_back(
            0x4000 + Image->getPointerSize() - 1, 1);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success, Case == Input::Incoming) << Result.Error;
        if (!Result.Success)
          continue;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        unsigned Calls = 0;
        for (const auto &Block : Result.MedFuncs.front().Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
              ++Calls;
              ASSERT_TRUE(Op.ScalarCallSignature);
              EXPECT_EQ(Op.ScalarCallSignature->ReturnKind, NdTypeKind::Ptr);
              EXPECT_EQ(Op.ScalarCallSignature->ReturnBytes,
                        Image->getPointerSize());
            }
        EXPECT_EQ(Calls, 1u);
      }
      if (Case == Input::Incoming) {
        // An explicit prototype with the same machine types promises
        // no relation between the first argument and the result.
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        const auto Low =
            CFGBuilder().build(*Image, Decode, Image->Entry, "publish");
        ASSERT_TRUE(Low.hasCompleteLiftCoverage());
        auto Pointer = NdType::makePtr();
        Pointer->Size = Image->getPointerSize();
        const auto Signature = floatingCallArguments(
            A, BinaryFormat::ELF, Pointer, {Pointer, Pointer});
        ASSERT_TRUE(Signature);
        const std::map<va_t, FloatingCallArguments> Signatures{
            {0x10160, *Signature}};
        const std::set<va_t> Overridden{0x10160};
        LowToMedConverter Convert;
        Convert.setBinaryImage(&*Image);
        Convert.setCallEntryFloatingArguments(&Signatures);
        EXPECT_NO_THROW(Convert.convert(Low, A, BinaryFormat::ELF));
        Convert.setUserPrototypeCallees(&Overridden);
        EXPECT_THROW(Convert.convert(Low, A, BinaryFormat::ELF),
                     LowToMedConversionError);
      }
    }
  }
}

TEST(MIPSScalarCalls, PublishedStorageNeedsTheBoundAllocationSignature) {
  enum class Input { Caller, Frame, Patched };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (const auto &[Name, Case] : {std::pair{"malloc", Input::Caller},
                                     {"calloc", Input::Caller},
                                     {"realloc", Input::Caller},
                                     {"realloc", Input::Frame},
                                     {"malloc", Input::Patched},
                                     {"untyped_allocate", Input::Caller}}) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(int(Case));
      // Publish a possibly null result, then use it on one edge. A store
      // of an unknown return register might expose the link save.
      const uint32_t Caller[] = {
          0x67bdffd0,
          0xffbf0028,
          0xffb00020,
          0x00e08025,                               // move s0,a3
          0x0c004058,                               // jal import stub
          Case == Input::Frame ? 0x67a40010u : 0u,  // daddiu a0,sp,16
          0x10400002,                               // beqz v0,restore
          isMIPSN32(A) ? 0xae020000u : 0xfe020000u, // sw/sd v0,0(s0)
          0x90420000,                               // lbu v0,0(v0)
          0xdfb00020,
          0xdfbf0028,
          0x03e00008,
          0x67bd0030};
      auto Image = scalarImportImage(A, Name, Caller);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->MIPS->FPABI = 1;
      if (Case == Input::Patched)
        Image->BytePatchRanges.emplace_back(0x4000, 1);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        const std::string_view Symbol(Name);
        EXPECT_EQ(Result.Success,
                  Case == Input::Caller && Symbol != "untyped_allocate")
            << Result.Error;
        if (!Result.Success)
          continue;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        unsigned Calls = 0;
        for (const auto &Block : Result.MedFuncs.front().Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
              ++Calls;
              ASSERT_TRUE(Op.ScalarCallSignature);
              EXPECT_EQ(Op.ScalarCallSignature->ReturnKind, NdTypeKind::Ptr);
              EXPECT_EQ(Op.ScalarCallSignature->ReturnBytes,
                        Image->getPointerSize());
              EXPECT_EQ(Op.NumInputs, Symbol == "malloc" ? 2u : 3u);
            }
        EXPECT_EQ(Calls, 1u);
      }
    }
  }
}

TEST(MIPSScalarCalls, SignalSetWritesMustEndBeforeTheSavedLink) {
  enum class Input {
    Private,
    Unaligned,
    Overlap,
    Patched,
    Published,
    OtherCall
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (const auto &[Name, Case] : {
             std::pair{"sigemptyset", Input::Private},
             {"sigfillset", Input::Private},
             {"sigaddset", Input::Private},
             {"sigdelset", Input::Private},
             {"sigismember", Input::Private},
             {"sigpending", Input::Private},
             {"sigemptyset", Input::Unaligned},
             {"sigemptyset", Input::Overlap},
             {"sigemptyset", Input::Patched},
             {"sigemptyset", Input::Published},
             {"sigemptyset", Input::OtherCall},
             {"unknown_set", Input::Private},
         }) {
      SCOPED_TRACE(Name);
      SCOPED_TRACE(int(Case));
      // The 128-byte GNU set can end exactly at sp+136. Move it one
      // doubleword higher and its last word overwrites the saved ra.
      const unsigned Offset = Case == Input::Unaligned ? 1
                              : Case == Input::Overlap ? 16
                                                       : 8;
      const uint32_t Caller[] = {
          0x67bdff70,
          0xffbf0088,                                  // allocate 144, save ra
          Case == Input::Published ? 0xfce00000u : 0u, // sd zero,0(a3)
          0x0c004058,
          0x67a40000u | Offset, // jal import, pass the set
          Case == Input::OtherCall ? 0x0c004050u : 0u,
          0,
          0xdfbf0088,
          0x03e00008,
          0x67bd0090};
      auto Image = scalarImportImage(A, Name, Caller);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->MIPS->FPABI = 1;
      if (Case == Input::Patched)
        Image->BytePatchRanges.emplace_back(0x4000, 1);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success, Case == Input::Private &&
                                      std::string_view(Name) != "unknown_set")
            << Result.Error;
      }
    }
  }
}

TEST(MIPSScalarCalls, SignalSetAndTerminalFailureHaveSeparatePaths) {
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (bool Terminal : {false, true})
      for (bool Overlap : {false, true}) {
        SCOPED_TRACE(Terminal);
        SCOPED_TRACE(Overlap);
        const uint32_t Caller[] = {
            0x67bdff70, 0xffbf0088, // allocate 144, save ra
            0x0c004058, Overlap ? 0x67a40010u : 0x67a40008u,
            0x14400004, 0, // bnez v0, failure
            0xdfbf0088, 0x03e00008,
            0x67bd0090, 0x0c004054,
            0x67a40000, // jal failure, expose sp
            0xdfbf0088, 0x03e00008,
            0x67bd0090};
        auto Image = scalarImportImage(A, "sigemptyset", Caller);
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        Image->MIPS->FPABI = 1;
        Import Failure;
        Failure.Name = Terminal ? "__stack_chk_fail" : "failure";
        Failure.IATAddr = 0x4020;
        Image->Imports.push_back(Failure);
        Image->ImportStubIndices[0x10150] = 1;
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.OnlyFunctionEntries = {Image->Entry};
          Options.LiftMode = LLVM;
          Options.EmitDumpOutput = false;
          auto Result = Pipeline().run(*Image, Context, Options);
          EXPECT_EQ(Result.Success, Terminal && !Overlap) << Result.Error;
        }
      }
  }
}

TEST(MIPSScalarCalls, N32BufferAndReadUseOneFrameLocation) {
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const uint32_t Caller[] = {
        0x27bdff70, 0xffbf0088, // addiu sp,sp,-144 and save the link
        0x0c004058, 0x27a40000, // pass the low pointer word of sp
        0x8fa20000,             // lw v0,0(sp) reads the result
        0xdfbf0088, 0x03e00008, 0x27bd0090};
    auto Image = scalarImportImage(A, "sigfillset", Caller);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    Image->MIPS->FPABI = 1;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.EmitDumpOutput = false;
    auto Result = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    CEmitterOptions Emit;
    Emit.TheArch = A;
    Emit.Format = BinaryFormat::ELF;
    Emit.Image = &*Image;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
    const auto Call = Text.find("sigfillset(");
    ASSERT_NE(Call, std::string::npos) << Text;
    const auto Passed = Text.find("&stack_storage.var_m90", Call);
    EXPECT_LT(Passed, Text.find(';', Call)) << Text;
    EXPECT_NE(Text.find("stack_storage.var_m90", Text.find(';', Call)),
              std::string::npos)
        << Text;
  }
}

TEST(MIPSScalarCalls, N32BoundBufferNamesTheWordReadAfterTheCall) {
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL}) {
    SCOPED_TRACE(getArchName(A));
    const uint32_t Caller[] = {
        0x27bdffc0, 0xffbf0038, // addiu sp,sp,-64; sd ra,56(sp)
        0xffbc0030, 0xffb00028, // save gp and s0
        0x273c00f0, 0x00048000, // gp = t9 + 240; sll s0,a0,0
        0x27a40014,             // addiu a0,sp,20
        0x8f99ff80, 0x02002825, // lw t9,-128(gp); move a1,s0
        0x0320f809, 0x64060004, // jalr t9; li a2,4
        0x27a4000c, 0x26050004, // addiu a0,sp,12; addiu a1,s0,4
        0x8f99ff80, 0x0320f809, 0x64060004,
        0x8fa10014, 0x8fa2000c, // lw at,20(sp); lw v0,12(sp)
        0x00411026,             // xor v0,v0,at
        0xdfb00028, 0xdfbc0030, // restore s0 and gp
        0xdfbf0038, 0x03e00008, 0x27bd0040};
    auto Image = scalarImportImage(A, "memcpy", Caller);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    Image->MIPS->FPABI = 1;
    const va_t GP = Image->Entry + 240;
    Image->MIPS->PICGP = GP;
    Image->ImportStubIndices.clear();
    Image->Imports.front().IATAddr = GP - 128;
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.EmitDumpOutput = false;
    auto Result = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    // A narrow SP can give the same C spelling but is not a frame proof.
    ASSERT_EQ(Result.HighFuncs.size(), 1u);
    unsigned Copies = 0;
    walkStmts(Result.HighFuncs.front().Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) {
        if (!E || E->Kind != ExprKind::Call || E->CallTarget != "memcpy")
          return;
        ++Copies;
        ASSERT_EQ(E->Operands.size(), 3u);
        const auto &Dest = E->Operands.front();
        ASSERT_EQ(Dest->Op, NdOp::SUBBYTES);
        EXPECT_EQ(Dest->Type->Size, 4u);
        ASSERT_EQ(Dest->Operands.size(), 2u);
        EXPECT_EQ(Dest->Operands.front()->Type->Size, 8u);
      });
    });
    EXPECT_EQ(Copies, 2u);

    CEmitterOptions Emit;
    Emit.TheArch = A;
    Emit.Format = BinaryFormat::ELF;
    Emit.Image = &*Image;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
    size_t Pos = 0;
    for (const auto *Slot : {"var_m2C", "var_m34"}) {
      const auto Call = Text.find("memcpy(", Pos);
      ASSERT_NE(Call, std::string::npos) << Text;
      EXPECT_LT(Text.find(Slot, Call), Text.find(',', Call)) << Text;
      Pos = Text.find(';', Call);
      EXPECT_NE(Text.find(Slot, Pos), std::string::npos) << Text;
    }
    EXPECT_EQ(Text.find("var_m40"), std::string::npos) << Text;
  }
}

TEST(MIPSScalarCalls, MaskCallsCheckBothBufferExtentsAtTheCall) {
  enum class Placement {
    Both,
    Query,
    Set,
    LowOverlap,
    HighOverlap,
    Late,
    ExternalBeforeCall,
    ChangedRegisters
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (const auto Name : {"sigprocmask", "pthread_sigmask"}) {
      SCOPED_TRACE(Name);
      for (auto Case :
           {Placement::Both, Placement::Query, Placement::Set,
            Placement::LowOverlap, Placement::HighOverlap, Placement::Late,
            Placement::ExternalBeforeCall, Placement::ChangedRegisters}) {
        SCOPED_TRACE(int(Case));
        const bool SecondCall = Case == Placement::ExternalBeforeCall ||
                                Case == Placement::ChangedRegisters;
        // Two 128-byte objects in a 272-byte frame. ra is at sp+264.
        // Both the source and destination must leave the link untouched.
        const uint32_t Caller[] = {
            0x67bdfef0,
            0xffbf0108,
            Case == Placement::Query        ? 0x64050000u
            : Case == Placement::LowOverlap ? 0x67a50090u
                                            : 0x67a50008u,
            Case == Placement::Late ? 0x67a60088u : 0u,
            0x0c004058, // the delay slot supplies the final a2
            Case == Placement::Set                  ? 0x64060000u
            : Case == Placement::HighOverlap        ? 0x67a60090u
            : Case == Placement::Late               ? 0x67a60108u
            : Case == Placement::ExternalBeforeCall ? 0x00e03025u
                                                    : 0x67a60088u,
            0x64040001,
            0x67a50008,
            SecondCall ? 0x0c004058u : 0u,
            Case == Placement::ChangedRegisters ? 0x67a60108u : 0x67a60088u,
            0xdfbf0108,
            0x03e00008,
            0x67bd0110};
        auto Image = scalarImportImage(A, Name, Caller);
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        Image->MIPS->FPABI = 1;
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.OnlyFunctionEntries = {Image->Entry};
          Options.LiftMode = LLVM;
          Options.EmitDumpOutput = false;
          auto Result = Pipeline().run(*Image, Context, Options);
          EXPECT_EQ(Result.Success, Case == Placement::Both ||
                                        Case == Placement::Query ||
                                        Case == Placement::Set)
              << Result.Error;
        }
      }
    }
  }
}

TEST(MIPSScalarCalls, WrapperResultNeedsEveryReturningPath) {
  enum class Case {
    Plain,
    Copied,
    TwoExits,
    BadExit,
    Fallback,
    Pass,
    PassFrame,
    Write,
    WriteScratch,
    Scratch,
    Frame,
    Replaced,
    Indirect,
    PatchedBody,
    PatchedSlot,
    Other,
    Resize
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (Case C :
         {Case::Plain, Case::Copied, Case::Fallback, Case::Scratch, Case::Frame,
          Case::Replaced, Case::Indirect, Case::PatchedBody, Case::PatchedSlot,
          Case::Other, Case::Resize, Case::TwoExits, Case::BadExit, Case::Pass,
          Case::PassFrame, Case::Write, Case::WriteScratch}) {
      SCOPED_TRACE(int(C));
      const bool Pass = C == Case::Pass || C == Case::PassFrame;
      const bool Write = C == Case::Write || C == Case::WriteScratch;
      const bool Scratch = C == Case::Scratch || C == Case::WriteScratch;
      const bool Frame = C == Case::Frame || C == Case::PassFrame;
      // The caller can publish the allocation, or its own checked second
      // argument. A saved register unrelated to the arguments is opaque.
      std::vector<uint32_t> Caller{
          0x67bdffd0,
          0xffbf0028,
          0xffb00020,
          0x00e08025,                                      // move s0,a3
          C == Case::Indirect ? 0x0320f809u : 0x0c004060u, // jal provide
          Frame ? 0x67a50010u : 0u,                        // daddiu a1,sp,16
          0x10400002,                                      // beqz v0,restore
          isMIPSN32(A) ? 0xae020000u : 0xfe020000u,
          0x90420000,
          0xdfb00020,
          0xdfbf0028,
          0x03e00008,
          0x67bd0030};
      if (Pass) {
        // Forward the result in the delay slot of a typed call.
        Caller[6] = 0x10400003; // beqz v0,done
        Caller[7] = 0;
        Caller[8] = 0x0c00405c;                                      // jal free
        Caller.insert(Caller.begin() + 9, {0x00402025, 0x24020001}); // a0 = v0
      } else if (Write) {
        Caller[7] = 0;
        Caller[8] = 0xa0400000; // sb zero,0(v0)
      }
      std::vector<uint32_t> Wrapper{
          0x67bdffe0,
          0xffbf0018,
          0xffb00010,
          0x00a08025, // move s0,a1
          0x0c004058,
          0,                                    // jal malloc
          0x14400002,                           // bnez v0,restore
          C == Case::Copied ? 0x00408025u : 0u, // move s0,v0
          Scratch ? 0x02201025u : 0x02001025u,  // move v0,s1 or s0
          0xdfb00010,
          0xdfbf0018,
          0x03e00008,
          0x67bd0020};
      if (C == Case::TwoExits || C == Case::BadExit) {
        // The second epilogue may return a different, unrelated word.
        Wrapper[6] = 0x14400006; // bnez v0,second
        Wrapper[7] = 0x00408025; // move s0,v0
        Wrapper.insert(Wrapper.end(),
                       {C == Case::TwoExits ? 0x02001025u : 0x02201025u,
                        0xdfb00010, 0xdfbf0018, 0x03e00008, 0x67bd0020});
      } else if (C != Case::Copied && C != Case::Fallback && !Frame && !Pass &&
                 !Write && !Scratch)
        Wrapper.erase(Wrapper.begin() + 6, Wrapper.begin() + 9);
      if (C == Case::Replaced) {
        Wrapper.insert(Wrapper.end() - 2, 0x67bd0020); // restore sp
        Wrapper.back() = 0x03a01025; // replace v0 in the delay slot
      }
      auto Image = scalarImportImage(A,
                                     C == Case::Other    ? "other"
                                     : C == Case::Resize ? "realloc"
                                                         : "malloc",
                                     Caller, Wrapper);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->MIPS->FPABI = 1;
      if (Pass) {
        Import Release;
        Release.Name = "free";
        Release.IATAddr = 0x4010;
        Image->ImportStubIndices[0x10170] = Image->Imports.size();
        Image->Imports.push_back(Release);
      }
      if (C == Case::PatchedBody)
        Image->BytePatchRanges.emplace_back(0x10190, 1);
      if (C == Case::PatchedSlot)
        Image->BytePatchRanges.emplace_back(0x4000, 1);
      for (bool Omit : {false, true})
        for (bool LLVM : {false, true}) {
          SCOPED_TRACE(testing::Message() << Omit << LLVM);
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.OnlyFunctionEntries = {Image->Entry};
          if (!Omit)
            Options.OnlyFunctionEntries.insert(0x10180);
          Options.LiftMode = LLVM;
          Options.EmitDumpOutput = false;
          auto Result = Pipeline().run(*Image, Context, Options);
          EXPECT_EQ(Result.Success, C == Case::Plain || C == Case::Copied ||
                                        C == Case::Fallback ||
                                        C == Case::Pass || C == Case::Write ||
                                        C == Case::TwoExits)
              << Result.Error;
          if (!Result.Success)
            continue;
          EXPECT_EQ(Result.MedFuncs.size(), Omit ? 1u : 2u);
          EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          }
        }
    }
  }
}

// Publish the result of a bound pointer call. When the result can point
// inside an argument, also replace that input with sp + 16 in the slot.
void expectPublishedImport(const char *Name, unsigned Parameters,
                           std::optional<uint32_t> FrameArgument) {
  SCOPED_TRACE(Name);
  enum class Source { Caller, Frame, Patched };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    for (Source S : {Source::Caller, Source::Frame, Source::Patched}) {
      if (S == Source::Frame && !FrameArgument)
        continue;
      SCOPED_TRACE(int(S));
      const uint32_t Caller[] = {0x67bdffd0,
                                 0xffbf0028,
                                 0xffb00020,
                                 0x00e08025, // move s0,a3
                                 0x24060005, // li a2,5
                                 0x0c004058, // jal import stub
                                 S == Source::Frame ? *FrameArgument : 0u,
                                 isMIPSN32(A) ? 0xae020000u : 0xfe020000u,
                                 0x90420000, // lbu v0,0(v0)
                                 0xdfb00020,
                                 0xdfbf0028,
                                 0x03e00008,
                                 0x67bd0030};
      auto Image = scalarImportImage(A, Name, Caller);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->MIPS->FPABI = 1;
      if (S == Source::Patched)
        Image->BytePatchRanges.emplace_back(0x4000, 1);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success, S == Source::Caller) << Result.Error;
        if (!Result.Success)
          continue;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        unsigned Calls = 0;
        for (const auto &Block : Result.MedFuncs.front().Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
              ++Calls;
              ASSERT_TRUE(Op.ScalarCallSignature);
              EXPECT_EQ(Op.ScalarCallSignature->ReturnKind, NdTypeKind::Ptr);
              EXPECT_EQ(Op.NumInputs, Parameters + 1);
            }
        EXPECT_EQ(Calls, 1u);
      }
    }
  }
}

TEST(MIPSScalarCalls, TranslatedMessagesMayBeTheOriginalString) {
  // The library can return the untranslated msgid.
  expectPublishedImport("dcgettext", 3, 0x67a50010); // daddiu a1,sp,16
}

TEST(MIPSScalarCalls, ASearchCanPublishAnAddressInTheFirstArgument) {
  const uint32_t Frame = 0x67a40010; // daddiu a0,sp,16
  expectPublishedImport("strchr", 2, Frame);
  expectPublishedImport("strstr", 2, Frame);
  expectPublishedImport("memrchr", 3, Frame);
}

TEST(MIPSScalarCalls, BoundLibraryStorageAccessorsNeedNoArgument) {
  for (const char *Name : {"__errno_location", "__ctype_b_loc",
                           "__ctype_tolower_loc", "__ctype_toupper_loc"})
    expectPublishedImport(Name, 0, std::nullopt);
}

TEST(MIPSScalarCalls, GNUScalarImportsUseTargetWidths) {
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(A));
    const unsigned Pointer = isMIPSN64(A) ? 8 : 4;
    struct Routine {
      const char *Name;
      unsigned Result;
      std::vector<unsigned> Arguments;
    };
    for (const Routine &R : {
             Routine{"strlen", Pointer, {Pointer}},
             Routine{"strcmp", 4, {Pointer, Pointer}},
             Routine{"strcasecmp", 4, {Pointer, Pointer}},
             Routine{"strnlen", Pointer, {Pointer, Pointer}},
             Routine{"strncmp", 4, {Pointer, Pointer, Pointer}},
             Routine{"strncasecmp", 4, {Pointer, Pointer, Pointer}},
             Routine{"memcmp", 4, {Pointer, Pointer, Pointer}},
             Routine{"strtol", Pointer, {Pointer, Pointer, 4}},
             Routine{"strtoul", Pointer, {Pointer, Pointer, 4}},
             Routine{"strtoll", 8, {Pointer, Pointer, 4}},
             Routine{"strtoull", 8, {Pointer, Pointer, 4}},
             Routine{"strtoimax", 8, {Pointer, Pointer, 4}},
             Routine{"strtoumax", 8, {Pointer, Pointer, 4}},
             Routine{"mblen", 4, {Pointer, Pointer}},
             Routine{"mbrtowc", Pointer, {Pointer, Pointer, Pointer, Pointer}},
             Routine{"mbrlen", Pointer, {Pointer, Pointer, Pointer}},
             Routine{"wcrtomb", Pointer, {Pointer, 4, Pointer}},
             Routine{
                 "mbsrtowcs", Pointer, {Pointer, Pointer, Pointer, Pointer}},
             Routine{
                 "wcsrtombs", Pointer, {Pointer, Pointer, Pointer, Pointer}},
             Routine{"mbstowcs", Pointer, {Pointer, Pointer, Pointer}},
             Routine{"wcstombs", Pointer, {Pointer, Pointer, Pointer}},
             Routine{"btowc", 4, {4}},
             Routine{"wctob", 4, {4}},
             Routine{"mbtowc", 4, {Pointer, Pointer, Pointer}},
             Routine{"wctomb", 4, {Pointer, 4}},
             Routine{"mbsinit", 4, {Pointer}},
             Routine{"__ctype_get_mb_cur_max", Pointer, {}},
             Routine{"sysconf", Pointer, {4}},
             Routine{"getppid", 4, {}},
             Routine{"getpgrp", 4, {}},
             Routine{"isatty", 4, {4}},
             Routine{"read", Pointer, {4, Pointer, Pointer}},
             Routine{"write", Pointer, {4, Pointer, Pointer}},
             Routine{"fread", Pointer, {Pointer, Pointer, Pointer, Pointer}},
             Routine{"fwrite", Pointer, {Pointer, Pointer, Pointer, Pointer}},
             Routine{"fseek", 4, {Pointer, Pointer, 4}},
             Routine{"ftell", Pointer, {Pointer}},
             Routine{"putc", 4, {4, Pointer}},
             Routine{"fputs", 4, {Pointer, Pointer}},
             Routine{"close", 4, {4}},
             Routine{"dup2", 4, {4, 4}},
             Routine{"fileno", 4, {Pointer}},
             Routine{"sigemptyset", 4, {Pointer}},
             Routine{"sigfillset", 4, {Pointer}},
             Routine{"sigpending", 4, {Pointer}},
             Routine{"sigsuspend", 4, {Pointer}},
             Routine{"sigaddset", 4, {Pointer, 4}},
             Routine{"sigdelset", 4, {Pointer, 4}},
             Routine{"sigismember", 4, {Pointer, 4}},
             Routine{"sigprocmask", 4, {4, Pointer, Pointer}},
             Routine{"pthread_sigmask", 4, {4, Pointer, Pointer}},
             Routine{"sigaction", 4, {4, Pointer, Pointer}},
             Routine{"sigaltstack", 4, {Pointer, Pointer}},
             Routine{"sigwait", 4, {Pointer, Pointer}},
             Routine{"sigwaitinfo", 4, {Pointer, Pointer}},
             Routine{"sigtimedwait", 4, {Pointer, Pointer, Pointer}},
             Routine{"kill", 4, {4, 4}},
             Routine{"killpg", 4, {4, 4}},
             Routine{"raise", 4, {4}},
             Routine{"siginterrupt", 4, {4, 4}},
             Routine{"getpid", 4, {}},
             Routine{"lseek", Pointer, {4, Pointer, 4}},
             Routine{"lseek64", 8, {4, 8, 4}},
         }) {
      SCOPED_TRACE(R.Name);
      const bool Wide = isMIPS64(A);
      const uint32_t Caller[] = {Wide ? 0x67bdffd0u : 0x27bdffd0u,
                                 Wide ? 0xffbf0028u : 0xafbf0028u,
                                 0x24040007,
                                 0x24050008,
                                 0x24060009,
                                 0x2407000a,
                                 0xafa40010,
                                 0x0c004058,
                                 0, // jal import stub
                                 Wide ? 0xdfbf0028u : 0x8fbf0028u,
                                 0x03e00008,
                                 Wide ? 0x67bd0030u : 0x27bd0030u};
      auto Image = scalarImportImage(A, R.Name, Caller);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_EQ(Image->Arch, A);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      unsigned Seen = 0;
      for (const auto &Block : Result.MedFuncs.front().Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL)
            continue;
          ++Seen;
          EXPECT_TRUE(Op.ScalarCallSignature);
          EXPECT_FALSE(Op.IntegerCallSignature);
          if (!Op.ScalarCallSignature)
            continue;
          const auto &Signature = *Op.ScalarCallSignature;
          EXPECT_EQ(Signature.ReturnKind, NdTypeKind::Int);
          EXPECT_EQ(Signature.ReturnBytes, R.Result);
          ASSERT_EQ(Signature.Scalars.size(), R.Arguments.size());
          for (unsigned I = 0; I != R.Arguments.size(); ++I)
            EXPECT_EQ(Signature.Scalars[I].Bytes, R.Arguments[I]);
        }
      EXPECT_EQ(Seen, 1u);
    }
  }
}

TEST(MIPSScalarCalls, O32ReloadsTheLinkedGPOnlyFromAPrivateWord) {
  enum class Path {
    Exact,
    ReadOnlyArgument,
    SaveInSlot,
    AfterLoad,
    OtherByte,
    OneEdge,
    BothEdges,
    AliasedTarget,
    ReplacedTarget,
    ShortLoad,
    ShortStore,
    ShiftInSlot,
    Overlap,
    UnknownStore,
    Outgoing,
    ChangedSP,
    MisalignedSP,
    WrongLoad,
    WrongSave,
    HitInSlot,
    Patched,
    Override,
    OtherName,
    OtherSignature,
    WritesThroughArgument,
    NoBinding
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL})
    for (Path Via : {Path::Exact,
                     Path::ReadOnlyArgument,
                     Path::SaveInSlot,
                     Path::AfterLoad,
                     Path::OtherByte,
                     Path::OneEdge,
                     Path::BothEdges,
                     Path::Overlap,
                     Path::AliasedTarget,
                     Path::ReplacedTarget,
                     Path::ShortLoad,
                     Path::ShortStore,
                     Path::ShiftInSlot,
                     Path::UnknownStore,
                     Path::Outgoing,
                     Path::ChangedSP,
                     Path::MisalignedSP,
                     Path::WrongLoad,
                     Path::WrongSave,
                     Path::HitInSlot,
                     Path::Patched,
                     Path::Override,
                     Path::OtherName,
                     Path::OtherSignature,
                     Path::WritesThroughArgument,
                     Path::NoBinding}) {
      SCOPED_TRACE(getArchName(A));
      SCOPED_TRACE(int(Via));
      const bool Joined = Via == Path::OneEdge || Via == Path::BothEdges;
      const bool Bound = Via == Path::Exact || Via == Path::ReadOnlyArgument ||
                         Via == Path::SaveInSlot || Via == Path::AfterLoad ||
                         Via == Path::OtherByte || Via == Path::BothEdges;
      const uint32_t Save = Via == Path::Outgoing ? 0xafbc000c : 0xafbc0010;
      const uint32_t Hit = 0xa3a00013; // sb zero,19(sp)
      uint32_t Change = 0;
      if (Via == Path::OneEdge || Via == Path::Overlap)
        Change = Hit;
      if (Via == Path::OtherByte || Via == Path::BothEdges)
        Change = 0xa3a00014; // sb zero,20(sp)
      if (Via == Path::UnknownStore)
        Change = 0xac800000; // sw zero,0(a0)
      if (Via == Path::ChangedSP)
        Change = 0x27bd0008; // addiu sp,sp,8
      if (Via == Path::ShiftInSlot)
        Change = 0x27bdfff8; // recover the old SP after the call
      const uint32_t Caller[] = {
          0x3c1cffff, 0x279c4000,
          0x0399e021, // gp = t9 - 0xc000
          Via == Path::MisalignedSP ? 0x27bdffe4u : 0x27bdffe0u,
          0xafbf0018, // sw ra,24(sp)
          // An earlier write can change what the first GOT slot calls.
          Via == Path::ReplacedTarget  ? 0xaf84ff00u
          : Via == Path::AliasedTarget ? 0xaca40000u
                                       : 0u,
          Via == Path::SaveInSlot   ? 0u
          : Via == Path::WrongSave  ? 0xafa40010u
          : Via == Path::ShortStore ? 0xa7bc0010u
                                    : Save,
          0x8f99ff00, // lw t9,-256(gp)
          0x0320f809, // jalr t9
          Via == Path::SaveInSlot    ? Save
          : Via == Path::HitInSlot   ? Hit
          : Via == Path::ShiftInSlot ? 0x27bd0008u
                                     : 0u,
          Joined ? 0x14800002u : 0u, // bnez a0, reload
          0, Change,
          Via == Path::Outgoing    ? 0x8fbc000cu
          : Via == Path::WrongLoad ? 0x8fbc0014u
          : Via == Path::ShortLoad ? 0x97bc0010u
                                   : 0x8fbc0010u,
          Via == Path::AfterLoad ? Hit : 0u,
          0x8f99ff04, // lw t9,-252(gp)
          0x0320f809, 0, 0x8fbf0018, 0x03e00008, 0x27bd0020};
      const char *Name = Via == Path::WritesThroughArgument ? "read"
                         : Via == Path::ReadOnlyArgument    ? "strlen"
                         : Via == Path::OtherName           ? "custom"
                                                            : "getpid";
      auto Image = scalarImportImage(A, Name, Caller);
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->MIPS->PICGP = 0x4100;
      Import Next;
      Next.Name = "getppid";
      Next.IATAddr = 0x4004;
      Image->Imports.push_back(Next);
      if (Via == Path::Patched)
        Image->BytePatchRanges.emplace_back(0x4003, 1);
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "two_calls");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      const auto Word = NdType::makeInt(4);
      auto NoArgs = floatingCallArguments(A, BinaryFormat::ELF, Word, {});
      ASSERT_TRUE(NoArgs);
      std::map<va_t, FloatingCallArguments> Calls{{0x4004, *NoArgs}};
      auto Ptr = NdType::makePtr();
      Ptr->Size = 4;
      const auto Size = NdType::makeInt(4, false);
      std::vector<TypeRef> Args;
      if (Via == Path::OtherSignature || Via == Path::ReadOnlyArgument)
        Args.push_back(Ptr);
      if (Via == Path::WritesThroughArgument)
        Args = {Word, Ptr, Size};
      auto First = floatingCallArguments(
          A, BinaryFormat::ELF, Via == Path::ReadOnlyArgument ? Size : Word,
          Args);
      ASSERT_TRUE(First);
      if (Via != Path::NoBinding)
        Calls.emplace(0x4000, *First);
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      Convert.setCallEntryFloatingArguments(&Calls);
      std::set<va_t> Overrides{0x4000};
      if (Via == Path::Override)
        Convert.setUserPrototypeCallees(&Overrides);
      const auto Med = Convert.convert(Low, A, BinaryFormat::ELF);
      unsigned Transfers = 0, BoundLoads = 0;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode == NdOp::LOAD && Op.Inputs[0].isConst() &&
              Op.Inputs[0].ConstVal == 0x4004) {
            ++BoundLoads;
            EXPECT_EQ(Op.Inputs[0].Provenance,
                      ConstantAddressProvenance::DataAddress);
          }
          if (Op.Opcode == NdOp::INDIR_CALL && ++Transfers == 2)
            EXPECT_EQ(bool(Op.ScalarCallSignature), Bound);
        }
      EXPECT_EQ(Transfers, 2u);
      EXPECT_EQ(BoundLoads, unsigned(Bound));
    }
}

TEST(MIPSScalarCalls, TypedPICImportsUseTheFullLinkedSlotAddress) {
  using namespace llvm::ELF;
  enum class Path {
    Exact,
    BeforeBranch,
    DelaySlot,
    SameSlot,
    DifferentSlots,
    Bypass,
    Annulled,
    Overwrite,
    AfterSnapshot,
    Clobber,
    WrongSlot,
    WrongWidth,
    ZeroExtend,
    PatchSlot,
    PatchCode
  };
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64,
                      Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL})
    for (Path Via :
         {Path::Exact, Path::BeforeBranch, Path::DelaySlot, Path::SameSlot,
          Path::DifferentSlots, Path::Bypass, Path::Annulled, Path::Overwrite,
          Path::AfterSnapshot, Path::Clobber, Path::WrongSlot, Path::WrongWidth,
          Path::ZeroExtend, Path::PatchSlot, Path::PatchCode}) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(int(Via));
      const bool O32 = !isMIPS64(Target);
      const bool N32 = isMIPSN32(Target);
      const bool ELF32 = O32 || N32;
      const unsigned GPRBytes = O32 ? 4 : 8;
      if (O32 && Via == Path::ZeroExtend)
        continue; // LWU needs a 64-bit GPR.
      mips_test::ELFBytes File(
          N32 ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
              : Target);
      File.Bytes.resize(0x180);
      const unsigned Width = ELF32 ? 4 : 8;
      const va_t Base = ELF32 ? 0x80010000 : 0x180010000;
      const va_t Slot = Base + 0x10000;
      const va_t GP = Slot + 0x100;
      File.put(24, Base + 0x100, Width);
      File.put(ELF32 ? 36 : 48,
               (O32 ? EF_MIPS_ARCH_32R2 : EF_MIPS_ARCH_64R2) | EF_MIPS_PIC |
                   (N32   ? EF_MIPS_ABI2
                    : O32 ? EF_MIPS_ABI_O32
                          : 0),
               4);
      const unsigned P = ELF32 ? 52 : 64;
      File.put(P + 2 * Width, Base, Width);
      File.put(P + 3 * Width, Base, Width);
      File.put(P + 4 * Width, File.Bytes.size(), Width);
      File.put(P + 5 * Width, File.Bytes.size(), Width);
      const bool LoadWord = ELF32 != (Via == Path::WrongWidth);
      const uint32_t Load = O32 && Via == Path::WrongWidth ? 0x8799ff00u
                            : Via == Path::ZeroExtend      ? 0x9f99ff00u
                            : LoadWord                     ? 0x8f99ff00u
                                                           : 0xdf99ff00u;
      const bool Before = Via == Path::BeforeBranch;
      const bool Delay = Via == Path::DelaySlot || Via == Path::Annulled ||
                         Via == Path::Overwrite || Via == Path::AfterSnapshot;
      const bool Split = Via == Path::SameSlot || Via == Path::DifferentSlots ||
                         Via == Path::Bypass;
      const uint32_t Other = Load + 8;
      const uint32_t Caller[] = {
          0x3c1c0001,                        // lui gp,1
          ELF32 ? 0x0399e021u : 0x0399e02du, // gp = t9 + 0x10000
          Before ? Load : 0u,
          Via == Path::Annulled ? 0x50800004u : 0x10800004u, // beqz[l] a0,alt
          Delay ? Load : 0u,
          Split                    ? Load
          : Via == Path::Clobber   ? 0x0000e025u
          : Via == Path::Overwrite ? 0x00e0c825u
                                   : 0u,
          0x10000002, // b join
          0,
          Via == Path::SameSlot         ? Load
          : Via == Path::DifferentSlots ? Other
                                        : 0u, // alt
          O32 ? 0x27bdffe0u : 0x67bdffe0u,
          O32 ? 0xafbf0018u : 0xffbf0018u, // frame and saved link
          0x24040009,
          Before || Delay || Split ? 0u : Load,
          0x0320f809,
          Via == Path::AfterSnapshot ? Other : 0u, // jalr t9
          O32 ? 0x8fbf0018u : 0xdfbf0018u,
          0x03e00008,
          O32 ? 0x27bd0020u : 0x67bd0020u};
      for (unsigned I = 0; I < std::size(Caller); ++I)
        File.put(0x100 + I * 4, Caller[I], 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_EQ(Image->Arch, Target);
      Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, sizeof(Caller)));
      Image->MIPS->PICGP = N32 ? uint64_t(llvm::SignExtend64<32>(GP)) : GP;
      Import Routine;
      Routine.Name = "lookup_value";
      Routine.IATAddr = Via == Path::WrongSlot
                            ? (ELF32 ? Slot + Width : uint32_t(Slot))
                            : Slot;
      Image->Imports.push_back(Routine);
      if (Via == Path::DifferentSlots || Via == Path::AfterSnapshot) {
        auto Alternate = Routine;
        Alternate.Name = "lookup_other";
        Alternate.IATAddr = Slot + 8;
        Image->Imports.push_back(Alternate);
      }
      if (Via == Path::PatchSlot)
        Image->BytePatchRanges.emplace_back(Slot + Width - 1, 1);
      if (Via == Path::PatchCode)
        Image->BytePatchRanges.emplace_back(Image->Entry + 4, 1);
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "lookup");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      const auto Word = NdType::makeInt(GPRBytes);
      const std::vector<TypeRef> Args{Word};
      const auto Signature =
          floatingCallArguments(Target, BinaryFormat::ELF, Word, Args);
      ASSERT_TRUE(Signature);
      std::map<va_t, FloatingCallArguments> Calls{
          {Routine.IATAddr, *Signature}};
      if (Image->Imports.size() == 2) {
        const auto Alternate = floatingCallArguments(Target, BinaryFormat::ELF,
                                                     Word, {Word, Word});
        ASSERT_TRUE(Alternate);
        Calls.emplace(Slot + 8, *Alternate);
      }
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      Convert.setCallEntryFloatingArguments(&Calls);
      const auto Med = Convert.convert(Low, Target, BinaryFormat::ELF);
      unsigned BoundLoads = 0, AlternateLoads = 0, Transfers = 0;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops) {
          if (Op.Opcode == NdOp::LOAD && Op.Inputs[0].isConst()) {
            EXPECT_EQ(Op.Output.Size, Width);
            const va_t Address = Op.Inputs[0].ConstVal;
            const va_t Key = N32 ? uint32_t(Address) : Address;
            EXPECT_TRUE(Calls.contains(Key));
            BoundLoads += Key == Slot;
            AlternateLoads += Key == Slot + 8;
            if (N32)
              EXPECT_EQ(Address, uint64_t(llvm::SignExtend64<32>(Key)));
            EXPECT_EQ(Op.Inputs[0].Provenance,
                      ConstantAddressProvenance::DataAddress);
          }
          if (Op.Opcode != NdOp::INDIR_CALL)
            continue;
          ++Transfers;
          EXPECT_EQ(bool(Op.ScalarCallSignature),
                    Via == Path::Exact || Before || Via == Path::DelaySlot ||
                        Via == Path::SameSlot || Via == Path::AfterSnapshot);
          if (Op.ScalarCallSignature) {
            EXPECT_EQ(Op.NumInputs, 2u);
            EXPECT_EQ(Op.Inputs[1].Size, GPRBytes);
            EXPECT_EQ(Op.Output.Size, GPRBytes);
          }
        }
      // lwu still reads the n32 slot, but is not the sign-extended callable.
      const bool Linked = Via == Path::Exact || Before || Delay || Split ||
                          (N32 && Via == Path::ZeroExtend);
      EXPECT_EQ(BoundLoads, Via == Path::SameSlot ? 2u : Linked ? 1u : 0u);
      // In the JALR delay slot the second value is dead. If retained it
      // must not supply the two-argument signature to the captured call.
      if (Via != Path::AfterSnapshot)
        EXPECT_EQ(AlternateLoads, Via == Path::DifferentSlots ? 1u : 0u);
      EXPECT_EQ(Transfers, 1u);
    }
}

TEST(MIPSScalarCalls, DirectTailAtAnotherEntryKeepsThePhysicalLink) {
  enum class Path { Taken, Prefix, Linear, Both };
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Path Route : {Path::Taken, Path::Prefix, Path::Linear, Path::Both}) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(int(Route));
      const bool Linear = Route == Path::Linear;
      const bool Both = Route == Path::Both;
      mips_test::ELFBytes File(
          isMIPSN32(Target)
              ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
              : Target);
      if (isMIPSN32(Target))
        File.put(36, 0x80000020, 4);
      // The taken branch can land directly at a callee or one instruction
      // before it. The other path may itself enter a different callee.
      const size_t End = Linear || Both          ? 0x108
                         : Route == Path::Prefix ? 0x114
                                                 : 0x110;
      File.Bytes.resize(End + (Both ? 16 : 8));
      const unsigned Load = File.Is64 ? 64 : 52;
      for (unsigned I : {0u, 1u})
        File.put(Load + (File.Is64 ? 32 + 8 * I : 16 + 4 * I),
                 File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(0x100, Linear ? 0x24840005 : 0x10800003,
               4);                    // addiu or beqz a0,0x10110
      File.put(0x104, 0x24840001, 4); // addiu a0,a0,1
      if (!Linear && !Both) {
        File.put(0x108, 0x03e00008, 4); // jr ra
        File.put(0x10c, 0x24820002, 4); // addiu v0,a0,2
      }
      if (Both) {
        File.put(0x110, 0x03e00008, 4);
        File.put(0x114, 0x24820009, 4);
      }
      if (Route == Path::Prefix)
        File.put(0x110, 0x24840003, 4); // addiu a0,a0,3
      File.put(End, 0x03e00008, 4);
      File.put(End + 4, 0x24820007, 4); // addiu v0,a0,7
      const auto Check = [&](mips_test::ELFBytes &Input, bool Valid) {
        auto Image = ELFLoader().loadBuffer(Input.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        ASSERT_EQ(Image->Arch, Target);
        Image->MIPS->FPABI = isMIPS64(Target) ? 1 : 6;
        const auto Entry = Image->Entry + End - 0x100;
        Image->Symbols.push_back({"wrapper", Image->Entry, End - 0x100, true});
        Image->Symbols.push_back(Symbol::makeFunc(Entry));
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        CFGBuilder Builder;
        std::set<va_t> Entries{Image->Entry, Entry};
        if (Both) {
          Entries.insert(Entry + 8);
          Image->Symbols.push_back(Symbol::makeFunc(Entry + 8));
        }
        Builder.setKnownFuncEntries(&Entries);
        auto Low = Builder.build(*Image, Decode, Image->Entry, "wrapper");
        ASSERT_TRUE(Low.hasCompleteLiftCoverage());
        LowToMedConverter Convert;
        Convert.setBinaryImage(&*Image);
        const auto Lower = [&] {
          return Convert.convert(Low, Target, BinaryFormat::ELF);
        };
        if (!Valid) {
          EXPECT_THROW(Lower(), LowToMedConversionError);
          return;
        }
        unsigned Tails = 0;
        for (auto &Block : Low.Blocks) {
          if (Block.InstructionBoundaries.empty() ||
              Block.InstructionBoundaries.back().Control !=
                  LowInstructionControl::TailCall)
            continue;
          ++Tails;
          auto &Tail = Block.InstructionBoundaries.back();
          ASSERT_TRUE(Tail.Address == Entry ||
                      (Both && Tail.Address == Entry + 8));
          ASSERT_EQ(Tail.Immediate, Tail.Address);
          ASSERT_EQ(Tail.OpCount, 2u);
          ASSERT_EQ(Block.Ops[Tail.FirstOp].Seq, -1);
          ASSERT_EQ(Block.Ops.back().Seq, -1);

          const auto Original = Tail;
          Tail.Immediate = Tail.Address + 4;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Tail = Original;
          Tail.TargetMode = LowInstructionTargetMode::MicroMIPS;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Tail = Original;
          Tail.ControlFlags =
              Tail.ControlFlags | LowInstructionControlFlag::Indirect;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Tail = Original;
          auto &Call = Block.Ops[Tail.FirstOp];
          Call.Inputs[0].Offset += 4;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Call.Inputs[0].Offset -= 4;
          Block.Ops.back().Seq = 0;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Call.Seq = 0;
          Block.Ops.back().Seq = 1;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Call.Seq = Block.Ops.back().Seq = -1;
          if (Linear)
            continue;
          // The synthetic pair cannot stand in for a missing incoming edge.
          auto Preds = Block.Preds;
          Block.Preds.clear();
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Block.Preds = std::move(Preds);
          auto &Edge = Low.Blocks.front().InstructionBoundaries.back();
          const auto Destination = Edge.Immediate;
          Edge.Immediate = Image->Entry;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Edge.Immediate = Destination;
          auto &Branch = Low.Blocks.front().Ops.back();
          ASSERT_EQ(Branch.Opcode, NdOp::COND_BR);
          Branch.Inputs[0].Offset += 4;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Branch.Inputs[0].Offset -= 4;
        }
        ASSERT_EQ(Tails, Both ? 2u : 1u);
        MedFunc Med;
        ASSERT_NO_THROW(Med = Lower());
        unsigned Calls = 0;
        for (auto &Block : Med.Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL) {
              ++Calls;
              ASSERT_TRUE(Op.IsTailCall);
              ASSERT_GE(Op.NumInputs, 1u);
              EXPECT_TRUE(Op.Inputs[0].isConst());
              EXPECT_EQ(Op.Inputs[0].ConstVal, Op.Addr);
              EXPECT_TRUE(Entries.count(Op.Addr));
              EXPECT_NE(Op.Addr, Image->Entry);
            }
        EXPECT_EQ(Calls, Tails);
        Image->Symbols.back().IsBoundaryGuess = true;
        EXPECT_THROW(Lower(), LowToMedConversionError);
        Image->Symbols.back().IsBoundaryGuess = false;
        for (va_t Changed : {Image->Entry, Entry}) {
          Image->BytePatchRanges.emplace_back(Changed, 1);
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Image->BytePatchRanges.clear();
        }
      };
      Check(File, true);
      // A register write in the prefix or the original delay slot
      // reaches the callee even though the stub has no delay slot.
      for (uint32_t Change : {0x0000f825u, 0x0000e825u}) {
        auto Changed = File;
        Changed.put(0x104, Change, 4);
        Check(Changed, false);
      }
    }
}

TEST(MIPSScalarCalls, UnframedDirectTailPreservesThePhysicalLink) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (bool Conditional : {false, true}) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(Conditional);
      mips_test::ELFBytes File(
          isMIPSN32(Target)
              ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
              : Target);
      if (isMIPSN32(Target))
        File.put(36, 0x80000020, 4);
      File.Bytes.resize(0x148);
      const unsigned Load = File.Is64 ? 64 : 52;
      for (unsigned I : {0u, 1u})
        File.put(Load + (File.Is64 ? 32 + 8 * I : 16 + 4 * I),
                 File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(0x100, 0x8c820000, 4);                   // lw v0,0(a0)
      File.put(0x104, Conditional ? 0x10400003 : 0, 4); // beqz v0,0x10114
      File.put(0x108, 0, 4);
      File.put(0x10c, 0x08004050, 4); // j callee
      File.put(0x110, 0x00402025, 4); // move a0,v0
      File.put(0x114, 0x03e00008, 4); // jr ra
      File.put(0x118, 0, 4);
      File.put(0x140, 0x03e00008, 4); // jr ra
      File.put(0x144, 0x24820001, 4); // addiu v0,a0,1
      const auto Check = [&](const mips_test::ELFBytes &F, bool Valid) {
        auto Image = ELFLoader().loadBuffer(F.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        ASSERT_EQ(Image->Arch, Target);
        Image->MIPS->FPABI = isMIPS64(Target) ? 1 : 6;
        Image->Symbols.push_back({"wrapper", Image->Entry, 28, true});
        Image->Symbols.push_back(Symbol::makeFunc(0x10140));
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "wrapper");
        ASSERT_TRUE(Low.hasCompleteLiftCoverage());
        LowToMedConverter Convert;
        Convert.setBinaryImage(&*Image);
        const auto Lower = [&] {
          return Convert.convert(Low, Target, BinaryFormat::ELF);
        };
        if (!Valid) {
          EXPECT_THROW(Lower(), LowToMedConversionError);
          return;
        }
        MedFunc Med;
        ASSERT_NO_THROW(Med = Lower());
        unsigned Tails = 0;
        for (const auto &Block : Med.Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.IsTailCall && Op.Opcode == NdOp::CALL) {
              ++Tails;
              ASSERT_GE(Op.NumInputs, 1u);
              EXPECT_TRUE(Op.Inputs[0].isConst());
              EXPECT_EQ(Op.Inputs[0].ConstVal, 0x10140u);
            }
        EXPECT_EQ(Tails, 1u);
        for (auto &Block : Low.Blocks) {
          if (Block.InstructionBoundaries.empty() ||
              Block.InstructionBoundaries.back().Control !=
                  LowInstructionControl::TailCall)
            continue;
          SCOPED_TRACE("stale direct transfer");
          auto &Tail = Block.InstructionBoundaries.back();
          const auto Original = Tail;
          Tail.Immediate = 0x10144;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Tail = Original;
          Tail.ControlFlags =
              Tail.ControlFlags | LowInstructionControlFlag::Indirect;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Tail = Original;
          Tail.TargetMode = LowInstructionTargetMode::MicroMIPS;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Tail = Original;
          ++Block.Ops.back().Seq;
          EXPECT_THROW(Lower(), LowToMedConversionError);
          --Block.Ops.back().Seq;
        }
        for (va_t Changed : {0x10100u, 0x10140u}) {
          Image->BytePatchRanges.emplace_back(Changed, 1);
          EXPECT_THROW(Lower(), LowToMedConversionError);
          Image->BytePatchRanges.clear();
        }
        Image->Symbols.back().IsBoundaryGuess = true;
        EXPECT_THROW(Lower(), LowToMedConversionError);
        Image->Symbols.pop_back();
        EXPECT_THROW(Lower(), LowToMedConversionError);
      };
      Check(File, true);
      // A preceding call also writes the link, even with an empty slot.
      if (!Conditional) {
        auto Modified = File;
        Modified.put(0x100, 0x0c004050, 4); // jal callee
        Check(Modified, false);
      }
      // Zero ra or sp, or publish a value to memory before the transfer.
      for (uint32_t Change : {0x0000f825u, 0x0000e825u, 0xac820000u})
        for (size_t At : {0x108, 0x110}) {
          auto Modified = File;
          Modified.put(At, Change, 4);
          Check(Modified, false);
        }
    }
}

TEST(MIPSScalarCalls, IndirectTailPreservesTheCapturedTargetAndLink) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    SCOPED_TRACE(getArchName(Target));
    mips_test::ELFBytes File(
        isMIPSN32(Target)
            ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
            : Target);
    if (isMIPSN32(Target))
      File.put(36, 0x80000020, 4);
    File.put(0x100, 0x0080c825, 4); // move t9,a0
    File.put(0x104, 0x13200003, 4); // beqz t9,0x10114
    File.put(0x108, 0x00001025, 4); // move v0,zero
    File.put(0x10c, 0x03200008, 4); // jr t9
    File.put(0x110, 0x00a02025, 4); // move a0,a1
    File.put(0x114, 0x03e00008, 4); // jr ra
    File.put(0x118, 0, 4);
    const auto Check = [&](const mips_test::ELFBytes &F, bool Valid) {
      auto Image = ELFLoader().loadBuffer(F.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_EQ(Image->Arch, Target);
      Image->MIPS->FPABI = isMIPS64(Target) ? 1 : 6;
      Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, 28));
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "wrapper");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      const auto Lower = [&] {
        return Convert.convert(Low, Target, BinaryFormat::ELF);
      };
      std::optional<SourceCallOccurrenceKey> Site;
      for (const auto &B : Low.Blocks)
        for (const auto &Op : B.Ops)
          if (Op.Opcode == NdOp::INDIR_CALL) {
            ASSERT_FALSE(Site);
            Site = sourceCallOccurrenceKey(Op, Target);
          }
      ASSERT_TRUE(Site);
      const auto Word = getTargetRegInfo(Target).integerReturnWordBytes();
      const auto Type = NdType::makeInt(Word, false);
      const auto Signature =
          floatingCallArguments(Target, BinaryFormat::ELF, Type, {Type});
      ASSERT_TRUE(Signature);
      std::map<SourceCallOccurrenceKey, FloatingCallArguments> Calls{
          {*Site, *Signature}};
      Convert.setSourceCallHintsEnabled(true);
      EXPECT_THROW(Lower(), LowToMedConversionError);
      Convert.setCallSiteFloatingArguments(&Calls);
      if (!Valid) {
        EXPECT_THROW(Lower(), LowToMedConversionError);
        return;
      }
      MedFunc Med;
      ASSERT_NO_THROW(Med = Lower());
      unsigned Tails = 0;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.IsTailCall && Op.Opcode == NdOp::INDIR_CALL) {
            ++Tails;
            ASSERT_EQ(Op.NumInputs, 2u);
            EXPECT_EQ(Op.Output.Size, Word);
            EXPECT_EQ(Op.Inputs[1].Size, Word);
            EXPECT_FALSE(Op.Inputs[0].isConst());
          }
      EXPECT_EQ(Tails, 1u);
      const auto Narrow = floatingCallArguments(
          Target, BinaryFormat::ELF, NdType::makeInt(Word / 2, false), {Type});
      ASSERT_TRUE(Narrow);
      Calls.at(*Site) = *Narrow;
      EXPECT_THROW(Lower(), LowToMedConversionError);
      Calls.at(*Site) = *Signature;
      for (auto &B : Low.Blocks) {
        if (B.Ops.size() < 2 ||
            B.Ops[B.Ops.size() - 2].Opcode != NdOp::INDIR_CALL)
          continue;
        auto &Tail = B.InstructionBoundaries.back();
        const auto Original = Tail;
        Tail.Immediate = 0x10114;
        EXPECT_THROW(Lower(), LowToMedConversionError);
        Tail = Original;
        Tail.TargetMode = LowInstructionTargetMode::MicroMIPS;
        EXPECT_THROW(Lower(), LowToMedConversionError);
        Tail = Original;
        auto &Call = B.Ops[B.Ops.size() - 2];
        const auto Saved = Call;
        Call.Inputs[0] = B.Ops[Tail.FirstOp].Inputs[0];
        EXPECT_THROW(Lower(), LowToMedConversionError);
        Call = Saved;
        auto &Slot = B.Ops[Tail.FirstOp + 1];
        const auto Before = Slot.Output;
        Slot.Output = Saved.Inputs[0];
        EXPECT_THROW(Lower(), LowToMedConversionError);
        Slot.Output = Before;
        B.Ops.back().Inputs[0].Size /= 2;
        EXPECT_THROW(Lower(), LowToMedConversionError);
        B.Ops.back().Inputs[0] = Call.Output;
        ++B.Ops.back().Seq;
        EXPECT_THROW(Lower(), LowToMedConversionError);
        --B.Ops.back().Seq;
      }
      Image->Symbols.back().IsBoundaryGuess = true;
      ASSERT_TRUE(Image->boundaryGuessFunctionStarts().contains(Low.Entry));
      EXPECT_THROW(Lower(), LowToMedConversionError);
      Image->Symbols.back().IsBoundaryGuess = false;
      Image->BytePatchRanges.emplace_back(0x10110, 1);
      EXPECT_THROW(Lower(), LowToMedConversionError);
    };
    Check(File, true);
    auto Clobber = File;
    Clobber.put(0x108, 0x00a02025, 4); // move a0,a1
    Clobber.put(0x110, 0x0000c825, 4); // clear t9 after capturing it
    Clobber.put(0x118, 0x00001025, 4); // move v0,zero on the other arm
    Check(Clobber, true);
    for (uint32_t Change : {0x0000f825u, 0x0000e825u, 0xac820000u})
      for (size_t At : {0x108, 0x110}) {
        auto Modified = File;
        Modified.put(At, Change, 4);
        Check(Modified, false);
      }
  }
}

TEST(MIPSScalarCalls, FramedDirectTailNeedsTheRestoredLinkAndStack) {
  enum class Case {
    Plain,
    Argument,
    StackBeforeTail,
    SharedRestore,
    Bypass,
    SkipRestore,
    WrongSlot,
    PartialOverwrite,
    LateCall,
    LateLink,
    StackShort,
    StackLong,
    Leaked,
    Guessed,
  };
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C :
         {Case::Plain, Case::Argument, Case::StackBeforeTail,
          Case::SharedRestore, Case::Bypass, Case::SkipRestore, Case::WrongSlot,
          Case::PartialOverwrite, Case::LateCall, Case::LateLink,
          Case::StackShort, Case::StackLong, Case::Leaked, Case::Guessed}) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(int(C));
      mips_test::ELFBytes File(
          isMIPSN32(Target)
              ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
              : Target);
      if (isMIPSN32(Target))
        File.put(36, 0x80000020, 4);
      File.Bytes.resize(0x188);
      const unsigned Load = File.Is64 ? 64 : 52;
      for (unsigned I : {0u, 1u})
        File.put(Load + (File.Is64 ? 32 + 8 * I : 16 + 4 * I),
                 File.Bytes.size(), File.Is64 ? 8 : 4);
      const bool Wide = isMIPS64(Target);
      const unsigned Adjust = Wide ? 0x67bd0000 : 0x27bd0000;
      File.put(0x100, Adjust | 0xffc0, 4);                // allocate 64 bytes
      File.put(0x104, Wide ? 0xffbf0038 : 0xafbf0038, 4); // save ra
      File.put(0x108, 0x0c004058, 4);                     // jal first
      File.put(0x10c, C == Case::Leaked ? 0x03a02025 : 0, 4); // a0 = sp
      const bool Split = C == Case::SharedRestore || C == Case::Bypass;
      // One branch returns locally, the other tail calls. Both need the
      // original link. Only the delay-slot restore serves both paths.
      File.put(0x110,
               Split                         ? 0x10400006
               : C == Case::PartialOverwrite ? 0xa3a00039
                                             : 0,
               4);
      unsigned Restore = Wide ? 0xdfbf0038 : 0x8fbf0038;
      if (C == Case::WrongSlot)
        Restore -= 8;
      File.put(0x114, C == Case::SkipRestore || C == Case::Bypass ? 0 : Restore,
               4);
      File.put(0x118,
               C == Case::LateCall ? 0x0c004058
               : C == Case::Bypass ? Restore
                                   : 0,
               4);
      File.put(0x11c, C == Case::Argument ? 0x00402025 : 0, 4); // a0 = v0
      const bool Early = C == Case::StackBeforeTail || C == Case::LateLink;
      const unsigned Bytes = C == Case::StackShort  ? 48
                             : C == Case::StackLong ? 80
                                                    : 64;
      File.put(0x120, Early ? Adjust | Bytes : 0, 4);
      File.put(0x124, 0x08004060, 4); // j last
      File.put(0x128,
               C == Case::LateLink ? 0x0000f825
               : Early             ? 0
                                   : Adjust | Bytes,
               4);
      if (Split) {
        File.put(0x12c, 0x03e00008, 4);
        File.put(0x130, Adjust | 64, 4);
      }
      for (unsigned At : {0x160u, 0x180u}) {
        File.put(At, 0x03e00008, 4); // jr ra
        File.put(At + 4, At == 0x160 ? 0x24020007 : 0x24820001, 4);
      }
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_EQ(Image->Arch, Target);
      Image->MIPS->FPABI = Wide ? 1 : 6;
      Image->Symbols.push_back(
          {"transfer", Image->Entry, Split ? 52u : 44u, true});
      Image->Symbols.push_back(Symbol::makeFunc(0x10160, 8));
      Image->Symbols.push_back(Symbol::makeFunc(0x10180, 8));
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, "transfer");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      if (C == Case::Guessed)
        Image->Symbols.back().IsBoundaryGuess = true;
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      const auto Lower = [&] {
        return Convert.convert(Low, Target, BinaryFormat::ELF);
      };
      if (C != Case::Plain && C != Case::Argument &&
          C != Case::StackBeforeTail && C != Case::SharedRestore) {
        EXPECT_THROW(Lower(), LowToMedConversionError);
        continue;
      }
      MedFunc Med;
      ASSERT_NO_THROW(Med = Lower());
      unsigned Tails = 0;
      for (const auto &Block : Med.Blocks)
        for (const auto &Op : Block.Ops)
          if (Op.Opcode == NdOp::CALL && Op.IsTailCall) {
            ++Tails;
            ASSERT_GE(Op.NumInputs, 1u);
            EXPECT_TRUE(Op.Inputs[0].isConst());
            EXPECT_EQ(Op.Inputs[0].ConstVal, 0x10180u);
          }
      EXPECT_EQ(Tails, 1u);
    }
}

TEST(MIPSScalarCalls, LocalGOTInitialCallbackForwardsAnUntouchedArgument) {
  enum class Case {
    Forward,
    More,
    NoAddress,
    OtherOwner,
    TLS,
    Patched,
    Field,
    OnePast,
    Overlap
  };
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C : {Case::Forward, Case::More, Case::NoAddress, Case::OtherOwner,
                   Case::TLS, Case::Patched, Case::Field, Case::OnePast,
                   Case::Overlap}) {
      SCOPED_TRACE(int(C));
      SCOPED_TRACE(getArchName(Target));
      mips_test::ELFBytes File(
          isMIPSN32(Target)
              ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
              : Target);
      if (isMIPSN32(Target))
        File.put(36, 0x80000020, 4);
      File.runtimeRelocation(llvm::ELF::R_MIPS_REL32, false);
      const unsigned Width = File.Is64 ? 8 : 4;
      File.put(0x180 + 13 * Width, 3, Width); // One local GOT word.
      File.put(0x180 + 15 * Width, 2, Width); // No global suffix.
      const va_t Cell = 0x10380 + 2 * Width;
      const unsigned Offset =
          C == Case::Field || C == Case::OnePast || C == Case::Overlap ? Width
                                                                       : 0;
      const va_t Object = 0x103c0 - Offset;
      File.put(Cell - 0x10000, Object, Width);
      if (File.Is64) {
        File.put(0x3a8, 0, 4);
        File.Bytes[0x3ae] = llvm::ELF::R_MIPS_64;
      } else {
        File.put(0x3a4, llvm::ELF::R_MIPS_REL32, 4);
      }
      File.put(0x3c0, 0x10140, Width);
      const bool Wide = isMIPS64(Target);
      File.put(0x100, Wide ? 0x67bdffe0 : 0x27bdffe0, 4); // allocate 32
      File.put(0x104, Wide ? 0xffbf0018 : 0xafbf0018, 4); // save ra
      File.put(0x108, 0x3c020001, 4);                     // lui v0,1
      File.put(0x10c, (File.Is64 ? 0xdc420000 : 0x8c420000) | (Cell & 0xffff),
               4);
      File.put(0x110, (File.Is64 ? 0xdc590000 : 0x8c590000) | Offset,
               4);                    // load t9,field(v0)
      File.put(0x114, 0x0320f809, 4); // jalr t9
      // A replacement callback can read an extra argument.
      File.put(0x118, C == Case::More ? 0x24050009 : 0, 4); // li a1,9
      File.put(0x11c, 0x2442000d, 4);                       // addiu v0,v0,13
      File.put(0x120, Wide ? 0xdfbf0018 : 0x8fbf0018, 4);
      File.put(0x124, 0x03e00008, 4);
      File.put(0x128, Wide ? 0x67bd0020 : 0x27bd0020, 4);
      File.put(0x140, 0x03e00008, 4);
      File.put(0x144, 0x24820007, 4); // addiu v0,a0,7
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->DataPtrRelocSlots.contains(Cell));
      ASSERT_TRUE(Image->CodePtrRelocSlots.contains(0x103c0));
      ASSERT_FALSE(Image->BoundObjectCells.contains(Cell));
      Section GOT;
      GOT.Name = ".got";
      GOT.VA = 0x10380;
      GOT.Size = GOT.FileSz = 3 * Width;
      GOT.Type = llvm::ELF::SHT_PROGBITS;
      GOT.Flags = Image->getSegmentFor(Cell)->Flags;
      Image->Sections.push_back(GOT);
      if (Offset) {
        Section Data = GOT;
        Data.Name = ".data";
        Data.VA = Object;
        Data.Size = Data.FileSz = 2 * Width;
        Image->Sections.push_back(Data);
        Image->DataPtrRelocTargetOwners[Cell] = Object;
        Image->ExactDataObjects.push_back(
            {Object, C == Case::OnePast ? Width : 2 * Width});
        if (C == Case::Overlap)
          Image->ExactDataObjects.push_back({0x103c0, Width});
      }
      Image->Symbols.push_back({"forward", Image->Entry, 44, true});
      Image->Symbols.push_back({"first", 0x10140, 8, true});
      if (C == Case::NoAddress)
        Image->DataPtrRelocSlots.erase(Cell);
      if (C == Case::OtherOwner)
        Image->DataPtrRelocTargetOwners[Cell] = 0x10140;
      if (C == Case::TLS)
        ASSERT_TRUE(Image->recordRuntimeCallablePointerSlot(
            Cell, RuntimeCallablePointerSlotKind::ELFTLSDescriptor));
      if (C == Case::Patched)
        Image->BytePatchRanges.push_back({Cell + Width - 1, 1});
      const bool Known =
          C == Case::Forward || C == Case::More || C == Case::Field;
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      unsigned Seen = 0;
      for (const auto &Body : Result.MedFuncs)
        if (Body.Entry == Image->Entry) {
          ++Seen;
          ASSERT_EQ(Body.CallInfos.size(), 1u);
          const auto &Call = Body.CallInfos.front();
          EXPECT_TRUE(Call.IsIndirect);
          EXPECT_NE(Call.TargetAddr, 0x10140u);
          EXPECT_NE(Call.TargetName, "first");
          EXPECT_EQ(Call.Args.size(), C == Case::More ? 2u : unsigned(Known));
          EXPECT_EQ(Body.Params.size(), unsigned(Known));
        }
      EXPECT_EQ(Seen, 1u);
    }
}

TEST(MIPSScalarCalls, CallerKeepsTheEntryReadsOfARefusedBody) {
  // The last XOR pair restores the original link. Keep the callee's body
  // refused until that transport is proved. Its entry can still read a0 and
  // a1. A prologue save of a2 alone does not require a third argument.
  enum class Case { Direct, Overwrite, Spill, CallerSetsMore };
  for (Arch Target :
       {Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL})
    for (Case C :
         {Case::Direct, Case::Overwrite, Case::Spill, Case::CallerSetsMore}) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(int(C));
      const bool DefineFirst = C == Case::Overwrite;
      mips_test::ELFBytes File(
          isMIPSN32(Target)
              ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
              : Target);
      if (isMIPSN32(Target))
        File.put(36, 0x80000020, 4);
      File.Bytes.resize(0x1a0);
      const unsigned Load = File.Is64 ? 64 : 52;
      for (unsigned I : {0u, 1u})
        File.put(Load + (File.Is64 ? 32 + 8 * I : 16 + 4 * I),
                 File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(0x100, 0x67bdffc0, 4); // daddiu sp,sp,-64
      File.put(0x104, 0xffbf0038, 4); // sd ra,56(sp)
      File.put(0x108, 0x3c020001, 4); // lui v0,1
      File.put(0x10c, 0x8c42019c, 4); // lw v0,0x19c(v0)
      File.put(0x110, 0x10400002, 4); // beqz v0,0x1011c
      File.put(0x114, 0x24050007, 4); // li a1,7
      File.put(0x118, 0x24050009, 4); // li a1,9
      File.put(0x11c, 0x0c004060, 4); // jal opaque
      File.put(0x120, C == Case::CallerSetsMore ? 0x24060003 : 0, 4);
      File.put(0x124, 0xdfbf0038, 4);
      File.put(0x128, 0x03e00008, 4); // jr ra
      File.put(0x12c, 0x67bd0040, 4);
      File.put(0x180, 0x67bdfff0, 4); // daddiu sp,sp,-16
      File.put(0x184,
               DefineFirst        ? 0x2404000b
               : C == Case::Spill ? 0xffa60008
                                  : 0,
               4);
      File.put(0x188, DefineFirst ? 0x00801026 : 0x00851026,
               4);                    // xor v0,a0,a1 or zero
      File.put(0x18c, 0x3bff0003, 4); // xori ra,ra,3
      File.put(0x190, 0x3bff0003, 4);
      File.put(0x194, 0x03e00008, 4);
      File.put(0x198, 0x67bd0010, 4);
      File.put(0x19c, 0, 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->MIPS->FPABI = 1;
      Image->Symbols.push_back({"forward", Image->Entry, 48, true});
      Image->Symbols.push_back({"opaque", 0x10180, 28, true});
      for (bool Selected : {false, true}) {
        SCOPED_TRACE(Selected);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        if (Selected)
          Options.OnlyFunctionEntries = {Image->Entry};
        Options.EmitDumpOutput = false;
        Options.OmitRefusedFunctions = true;
        auto Result = Pipeline().run(*Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        const auto &Body = Result.MedFuncs.front();
        ASSERT_EQ(Body.Entry, Image->Entry);
        EXPECT_EQ(Body.Params.size(), DefineFirst ? 0u : 1u);
        ASSERT_EQ(Body.CallInfos.size(), 1u);
        if (!DefineFirst)
          EXPECT_EQ(Body.CallInfos.front().Args.size(),
                    C == Case::CallerSetsMore ? 3u : 2u);
      }
    }
}

TEST(MIPSScalarCalls, DirectTransfersSeparateInputReadsFromCallClobbers) {
  // The link is restored on both paths. The earlier call kills a0, which
  // the final callee may still read. The target's own return remains opaque.
  enum class Path { Call, Bypass, BypassWithValue, Ordinary };
  for (Arch Target :
       {Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL})
    for (bool Branch : {false, true})
      for (bool Read : {false, true})
        for (const auto P : {Path::Call, Path::Bypass, Path::BypassWithValue,
                             Path::Ordinary}) {
          SCOPED_TRACE(getArchName(Target));
          SCOPED_TRACE(Branch);
          SCOPED_TRACE(Read);
          SCOPED_TRACE(static_cast<unsigned>(P));
          const bool Ordinary = P == Path::Ordinary;
          const bool Join = P != Path::Call;
          mips_test::ELFBytes File(
              isMIPSN32(Target)
                  ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
                  : Target);
          if (isMIPSN32(Target))
            File.put(36, 0x80000020, 4);
          File.Bytes.resize(0x1b0);
          const unsigned Load = File.Is64 ? 64 : 52;
          for (unsigned I : {0u, 1u})
            File.put(Load + (File.Is64 ? 32 + 8 * I : 16 + 4 * I),
                     File.Bytes.size(), File.Is64 ? 8 : 4);
          File.put(0x100, 0x67bdffc0, 4);
          File.put(0x104, Ordinary ? 0xffb00038 : 0xffbf0038, 4);
          File.put(0x108, Join ? 0x3c020001 : 0, 4);
          File.put(0x10c, Join ? 0x8c4201ac : 0, 4);
          File.put(0x110, Join ? 0x10400003 : 0, 4); // beqz v0,0x10120
          File.put(0x114,
                   Ordinary                     ? 0x03e08025
                   : P == Path::BypassWithValue ? 0x24040007
                                                : 0,
                   4);
          File.put(0x118, 0x0c004058, 4); // jal first
          File.put(0x11c, 0x2404000c, 4); // li a0,12
          if (Ordinary) {
            // Keep the link in s0 across both calls. The earlier call
            // clobbers a0 on just one of the paths into the second jal.
            File.put(0x120, 0x0c004060, 4); // jal last
            File.put(0x124, 0, 4);
            File.put(0x128, 0x0200f825, 4); // move ra,s0
            File.put(0x12c, 0xdfb00038, 4); // ld s0,56(sp)
            File.put(0x130, 0x03e00008, 4);
            File.put(0x134, 0x67bd0040, 4);
          } else {
            File.put(0x120, 0xdfbf0038, 4);
            File.put(0x124, 0x08004060, 4); // j last
            File.put(0x128, 0x67bd0040, 4);
          }
          File.put(0x160, 0x24820003, 4); // addiu v0,a0,3
          File.put(0x164, 0x03e00008, 4);
          File.put(0x168, 0x00442026, 4); // xor a0,v0,a0
          if (Branch) {
            File.put(0x180, 0x3c020001, 4);
            File.put(0x184, 0x8c4201ac, 4);
            File.put(0x188, 0x10400004, 4); // beqz v0,0x1019c
            File.put(0x18c, 0x2402001f, 4);
            File.put(0x190, Read ? 0 : 0x24040008, 4); // optional li a0,8
            File.put(0x194, 0x3882001b, 4);            // xori v0,a0,27
          } else {
            File.put(0x180, Read ? 0x3882001b : 0x2402001f, 4);
          }
          File.put(0x19c, 0x3bff0003, 4);
          File.put(0x1a0, 0x3bff0003, 4);
          File.put(0x1a4, 0x03e00008, 4);
          File.put(0x1a8, 0, 4);
          File.put(0x1ac, 0, 4);
          auto Image = ELFLoader().loadBuffer(File.buffer());
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          Image->MIPS->FPABI = 1;
          Image->Symbols.push_back(
              {"forward", Image->Entry, Ordinary ? 56u : 44u, true});
          Image->Symbols.push_back({"first", 0x10160, 12, true});
          Image->Symbols.push_back({"last", 0x10180, 44, true});
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.EmitDumpOutput = false;
          Options.OmitRefusedFunctions = true;
          if (Ordinary)
            Options.OnlyFunctionEntries = {Image->Entry};
          auto Result = Pipeline().run(*Image, Context, Options);
          ASSERT_TRUE(Result.Success) << Result.Error;
          const auto Check = [&](const PipelineResult &Recovered) {
            unsigned Seen = 0;
            for (const auto &Body : Recovered.MedFuncs)
              if (Body.Entry == Image->Entry)
                for (const auto &Call : Body.CallInfos)
                  if (Call.TargetAddr == 0x10180) {
                    ++Seen;
                    EXPECT_EQ(Call.Args.size(), unsigned(Read));
                  }
            EXPECT_EQ(Seen, 1u);
          };
          Check(Result);
          if (Ordinary) {
            // Single-function LLVM emission recovers CallInfos again
            // after HighIR preparation has rewritten the call clobber.
            PipelineResult Again;
            Again.MedFuncs = Result.MedFuncs;
            copyCallSignatureFacts(Result, Again);
            Again.OmittedCallees = Result.OmittedCallees;
            Again.CalleeSignatureMemo = Result.CalleeSignatureMemo;
            recoverModuleCallAbi(*Image, Again, {{Image->Entry, "forward"}},
                                 true, true);
            Check(Again);
          }
          CEmitterOptions Emit;
          Emit.TheArch = Target;
          Emit.Format = BinaryFormat::ELF;
          Emit.Image = &*Image;
          std::string Text;
          llvm::raw_string_ostream Out(Text);
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
          const auto Call = Text.find("last(", Text.find("forward("));
          ASSERT_NE(Call, std::string::npos) << Text;
          const auto Args = Text.substr(Call, Text.find(';', Call) - Call);
          EXPECT_EQ(Args == "last()", !Read) << Args;
          EXPECT_EQ(Args.find("__builtin_trap()") != std::string::npos, Read)
              << Args;
        }
}

TEST(MIPSScalarCalls, TailTransfersPreserveTheCompleteIntegerResultCarrier) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (bool Explicit : {false, true})
      for (bool Indirect : {false, true}) {
        SCOPED_TRACE(Explicit);
        SCOPED_TRACE(getArchName(Target));
        SCOPED_TRACE(Indirect);
        const bool Wide = isMIPS64(Target);
        const unsigned Word = Wide ? 8 : 4;
        mips_test::ELFBytes File(
            isMIPSN32(Target)
                ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
                : Target);
        if (isMIPSN32(Target))
          File.put(36, 0x80000020, 4);
        File.Bytes.resize(0x208);
        const unsigned Program = File.Is64 ? 64 : 52;
        File.put(Program + (File.Is64 ? 32 : 16), File.Bytes.size(),
                 File.Is64 ? 8 : 4);
        File.put(Program + (File.Is64 ? 40 : 20), File.Bytes.size(),
                 File.Is64 ? 8 : 4);
        // GCC's optimized indirect forwarder snapshots the pointer before
        // moving the argument in the delay slot. Neither transfer changes RA.
        const std::vector<uint32_t> Words =
            Indirect ? std::vector<uint32_t>{0x0080c825, 0x03200008, 0x00a02025}
                     : std::vector<uint32_t>{0x08004080, 0};
        for (unsigned I = 0; I != Words.size(); ++I)
          File.put(0x100 + 4 * I, Words[I], 4);
        File.put(0x200, 0x03e00008, 4);
        File.put(0x204, 0x00801025, 4); // jr ra; or v0,a0,zero
        ELFLoader Loader;
        auto Image = Loader.loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        ASSERT_EQ(Image->Arch, Target);
        Image->MIPS->FPABI = Wide ? 1 : 6;
        Image->Symbols.push_back(
            {"tail_result", Image->Entry, 4 * Words.size(), true});
        Image->Symbols.push_back({"callee", 0x10200, 8, true});
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        const auto Low =
            CFGBuilder().build(*Image, Decode, Image->Entry, "tail_result");
        ASSERT_TRUE(Low.hasCompleteLiftCoverage());
        std::optional<SourceCallOccurrenceKey> Site;
        for (const auto &Block : Low.Blocks)
          for (const auto &Op : Block.Ops) {
            if (auto Key = sourceCallOccurrenceKey(Op)) {
              ASSERT_FALSE(Site);
              Site = *Key;
              EXPECT_EQ(sourceCallOccurrenceKey(Op, Target), Site);
              if (!Indirect && isMIPSN32(Target)) {
                auto Narrowed = Op;
                Narrowed.Inputs[0].Size = 4;
                EXPECT_FALSE(sourceCallOccurrenceKey(Narrowed, Target));
              }
              EXPECT_EQ(Op.Output.Size, Word);
            }
            if (Op.Opcode == NdOp::RETURN) {
              ASSERT_EQ(Op.NumInputs, 1u);
              EXPECT_EQ(Op.Inputs[0].Size, Word);
            }
          }
        ASSERT_TRUE(Site);
        for (unsigned Bytes : {1, 2, 4, 8}) {
          if (Bytes > Word)
            continue;
          for (bool Signed : {false, true}) {
            SCOPED_TRACE(Bytes);
            SCOPED_TRACE(Signed);
            const auto Signature = floatingCallArguments(
                Target, BinaryFormat::ELF, NdType::makeInt(Bytes, Signed),
                {NdType::makeInt(4, true)});
            ASSERT_TRUE(Signature);
            const std::map<SourceCallOccurrenceKey, FloatingCallArguments>
                Calls{{*Site, *Signature}};
            LowToMedConverter Convert;
            Convert.setBinaryImage(&*Image);
            SourceCallTypeHint Hint;
            Hint.CallKind = SourceCallTypeHint::Kind::Analyst;
            Hint.AnalystSite = *Site;
            Hint.TargetAddress = Site->StaticTarget.value_or(0);
            if (Site->StaticTarget)
              Hint.TargetName = "callee";
            Hint.Signature.ReturnType = NdType::makeInt(Bytes, Signed);
            Hint.Signature.Parameters = {{"value", NdType::makeInt(4, true)}};
            std::string Error;
            ASSERT_TRUE(
                assignAnalystCallABI(Hint, Target, BinaryFormat::ELF, Error))
                << Error;
            const std::map<SourceCallOccurrenceKey, SourceCallTypeHint> Sites{
                {*Site, Hint}};
            Convert.setSourceCallHintsEnabled(true);
            if (Explicit)
              Convert.setSourceCallSiteHints(&Sites);
            else
              Convert.setCallSiteFloatingArguments(&Calls);
            auto Med = Convert.convert(Low, Target, BinaryFormat::ELF);
            recoverCallAbi(Med, Target, {{0x10200, "callee"}}, &*Image);
            inferMedTypes(Med, Target);
            // Observe the complete ABI register, including a narrow callee's
            // sign/zero extension. Inferring a narrow logical return would
            // otherwise discard those bits before this check can see them.
            Med.ReturnType = NdType::makeInt(Word, false);
            llvm::LLVMContext Context;
            MedLLVMEmitter Emitter;
            Emitter.setAnalystSourceProjection(Explicit);
            const auto Module =
                Emitter.emit({Med}, Context, "tail", Target, {}, &*Image);
            ASSERT_NE(Module, nullptr);
            ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
            Pipeline::optimizeModule(*Module);
            const auto *Body = Module->getFunction("tail_result");
            ASSERT_NE(Body, nullptr);
            const auto *Ret =
                llvm::dyn_cast<llvm::ReturnInst>(Body->back().getTerminator());
            ASSERT_NE(Ret, nullptr);
            const auto *Value = Ret->getReturnValue();
            ASSERT_NE(Value, nullptr);
            EXPECT_TRUE(Value->getType()->isIntegerTy(Word * 8));
            if (Bytes < Word) {
              const auto *Extend = llvm::dyn_cast<llvm::CastInst>(Value);
              ASSERT_NE(Extend, nullptr);
              EXPECT_EQ(Extend->getOpcode(), Signed || Bytes == 4
                                                 ? llvm::Instruction::SExt
                                                 : llvm::Instruction::ZExt);
              Value = Extend->getOperand(0);
            }
            const auto *Call = llvm::dyn_cast<llvm::CallInst>(Value);
            ASSERT_NE(Call, nullptr);
            // An analyst prototype may call a generic external declaration
            // through its own function type; getCalledFunction() also checks
            // type identity, not just whether the target is a named function.
            const auto *Callee = llvm::dyn_cast<llvm::Function>(
                Call->getCalledOperand()->stripPointerCasts());
            EXPECT_EQ(Callee == nullptr, Indirect);
            if (Callee)
              EXPECT_EQ(Callee->getName(), "callee");
            EXPECT_TRUE(Call->getType()->isIntegerTy(Bytes * 8));
          }
        }
      }
}

TEST(MIPSN32Calls, PointerSpillsPreserveTheIncomingLinkAcrossCalls) {
  for (const bool Little : {false, true})
    for (const bool WordAdjustment : {false, true}) {
      const Arch Target = Little ? Arch::MIPS64N32EL : Arch::MIPS64N32;
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(WordAdjustment);
      mips_test::ELFBytes File(Little ? Arch::MIPS32EL : Arch::MIPS32);
      File.abiFlags();
      File.put(36, 0x80000020, 4); // MIPS64r2, ABI2, ELFCLASS32.
      File.Bytes[0xe2] = 64;
      File.Bytes[0xe4] = File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = 1;
      // Clang n32: save the eight-byte link and four-byte pointer, call a
      // declared void callee, reload the pointer and return its second word.
      const uint32_t Words[] = {WordAdjustment ? 0x27bdfff0u : 0x67bdfff0u,
                                0xffbf0008u,
                                0x0c004080u,
                                0xafa40004u,
                                0x8fa10004u,
                                0x8c220004u,
                                0xdfbf0008u,
                                0x03e00008u,
                                WordAdjustment ? 0x27bd0010u : 0x67bd0010u};
      File.Bytes.resize(0x208);
      File.put(52 + 16, File.Bytes.size(), 4);
      File.put(52 + 20, File.Bytes.size(), 4);
      for (unsigned I = 0; I < std::size(Words); ++I)
        File.put(0x100 + I * 4, Words[I], 4);
      File.put(0x200, 0x03e00008, 4);
      File.put(0x204, 0, 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      auto Caller = Symbol::makeFunc(Image->Entry, sizeof(Words));
      Caller.Name = "pointer_spill";
      Image->Symbols.push_back(Caller);
      Image->Symbols.push_back(Symbol::makeFunc(0x10200, 8));
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      auto Low = CFGBuilder().build(*Image, Decode, Image->Entry, Caller.Name);
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      const auto Signature = floatingCallArguments(Target, BinaryFormat::ELF,
                                                   NdType::makeVoid(), {});
      ASSERT_TRUE(Signature);
      const std::map<va_t, FloatingCallArguments> Calls{{0x10200, *Signature}};
      LowToMedConverter Convert;
      Convert.setBinaryImage(&*Image);
      // Return identity is independent of the callee's source declaration.
      EXPECT_NO_THROW(Convert.convert(Low, Target, BinaryFormat::ELF));
      Convert.setCallEntryFloatingArguments(&Calls);
      EXPECT_NO_THROW(Convert.convert(Low, Target, BinaryFormat::ELF));
      // The declaration does not excuse an overlapping write to the saved
      // link. Move the pointer spill and reload into the eight-byte RA slot.
      File.put(0x10c, 0xafa40008, 4);
      File.put(0x110, 0x8fa10008, 4);
      auto Overwritten = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Overwritten)) << llvm::toString(Overwritten.takeError());
      ASSERT_TRUE(Decode.init(*Overwritten));
      const auto InvalidLow = CFGBuilder().build(
          *Overwritten, Decode, Overwritten->Entry, Caller.Name);
      ASSERT_TRUE(InvalidLow.hasCompleteLiftCoverage());
      Convert.setBinaryImage(&*Overwritten);
      auto Failed =
          Convert.tryConvert(InvalidLow, Target, BinaryFormat::ELF, nullptr);
      ASSERT_FALSE(bool(Failed));
      const auto Reason = llvm::toString(Failed.takeError());
      try {
        (void)Convert.convert(InvalidLow, Target, BinaryFormat::ELF);
        FAIL() << "An overwritten link must not qualify as a source return";
      } catch (const LowToMedConversionError &Error) {
        EXPECT_NE(std::string(Error.what()).find("MIPS source return target"),
                  std::string::npos)
            << Error.what();
        EXPECT_EQ(Reason, Error.what());
      }
      // A worker can immediately convert an independent body after a
      // refusal. The previous attempt must not supply a partial result.
      Convert.setBinaryImage(&*Image);
      auto Valid = Convert.tryConvert(Low, Target, BinaryFormat::ELF, nullptr);
      ASSERT_TRUE(bool(Valid)) << llvm::toString(Valid.takeError());
      EXPECT_EQ(Valid->Entry, Low.Entry);
      EXPECT_FALSE(Valid->Blocks.empty());
      class NativeDebug final : public NullDebugContext {
      public:
        FunctionSym Function;
        bool Authenticated = true;
        AuthenticatedReturnValueState ReturnState{
            AuthenticatedReturnKind::NoValue, 0};
        NativeDebug() {
          Function.Addr = 0x10200;
          Function.Name = "touch";
          Function.ReturnType = NdType::makeVoid();
        }
        std::optional<FunctionSym>
        resolveFunction(va_t Address) const override {
          return Address == 0x10200 ? std::optional(Function) : std::nullopt;
        }
        bool hasAuthenticatedFunctionSignatures() const override {
          return Authenticated;
        }
        AuthenticatedReturnValueState
        resolveAuthenticatedReturnValueState(va_t Address) const override {
          return Address == Function.Addr ? ReturnState
                                          : AuthenticatedReturnValueState{};
        }
      };
      Export Callee;
      Callee.Name = "touch";
      Callee.Addr = 0x10200;
      for (const bool Exported : {false, true}) {
        SCOPED_TRACE(Exported);
        Image->Exports.clear();
        if (Exported)
          Image->Exports.push_back(Callee);
        for (unsigned Variant = 0; Variant < 10; ++Variant) {
          SCOPED_TRACE(Variant);
          NativeDebug Debug;
          switch (Variant) {
          case 1:
            Debug.Authenticated = false;
            break;
          case 2:
            Debug.ReturnState = {};
            break;
          case 3:
            Debug.Function.Addr -= 4;
            break;
          case 4:
            Debug.Function.IsVariadic = true;
            break;
          case 5:
            Debug.Function.PlatformConvention = false;
            break;
          case 6:
            Debug.Function.CallConv = DebugCallConv::Fastcall;
            break;
          case 7:
            Debug.Function.ParamEntryLocations.emplace_back();
            break;
          case 8:
            Debug.Function.Params = {{"unknown", TypeRef()}};
            break;
          case 9:
            Debug.Function.ReturnType = {};
            break;
          }
          for (bool LLVM : {false, true}) {
            SCOPED_TRACE(LLVM);
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.OnlyFunctionEntries = {Image->Entry};
            Options.LiftMode = LLVM;
            Options.EmitDumpOutput = false;
            auto Result = Pipeline().run(*Image, Context, Options, &Debug);
            // Unauthenticated or incomplete types cannot grant a signature,
            // but do not invalidate the independently proven private RA slot.
            ASSERT_TRUE(Result.Success) << Result.Error;
            if (Variant != 0)
              EXPECT_FALSE(Result.CallEntryFloatingArguments.count(0x10200));
            if (LLVM) {
              ASSERT_NE(Result.LlvmModule, nullptr);
              EXPECT_FALSE(
                  llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            }
          }
        }
      }
    }
}

TEST(MIPSSourceReturnTargets, PrivateFrameSpillsDoNotPublishTheFrame) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                      Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (unsigned Variant = 0; Variant != 17; ++Variant) {
      SCOPED_TRACE(getArchName(Target));
      SCOPED_TRACE(Variant);
      const bool Wide = isMIPS64(Target);
      const bool N32 = Target == Arch::MIPS64N32 || Target == Arch::MIPS64N32EL;
      const unsigned Frame = Wide ? 64 : 32, Link = Wide ? 56 : 28;
      const uint16_t SavedFP = Variant == 2   ? (Wide ? uint16_t(-8) : 8)
                               : Variant == 3 ? Frame
                               : Variant == 7 ? Frame / 2
                                              : (Wide ? 48 : 24);
      // The normal prologue saves the incoming FP in its private frame.
      // 1 also spills its current SP privately; 2 saves FP in callee-owned
      // storage; 3 writes above the new frame; 4 publishes SP externally;
      // 5 passes SP to the call; 6 loses call SP; 7 exposes the FP slot to a
      // second call's frame; 8 has two calls with the same private area;
      // 9 reloads a private SP spill into a call argument; 10 publishes that
      // reloaded value through an external store; 11 reuses a caller-clobbered
      // argument without defining it for the second declared call.
      std::vector<uint32_t> Words{Wide ? 0x67bdffc0u : 0x27bdffe0u,
                                  (Wide ? 0xffbf0000u : 0xafbf0000u) | Link,
                                  (Wide ? 0xffbe0000u : 0xafbe0000u) | SavedFP,
                                  Wide ? 0x03a0f02du
                                       : 0x03a0f021u}; // daddu/addu fp,sp,zero
      if (Variant == 1 || Variant == 9 || Variant == 10) {
        Words.push_back((Wide ? 0xffbd0000u : 0xafbd0000u) | Frame / 2);
        if (Variant == 9)
          Words.push_back((Wide ? 0xdfa40000u : 0x8fa40000u) | Frame / 2);
        else if (Variant == 10) {
          Words.push_back((Wide ? 0xdfa80000u : 0x8fa80000u) | Frame / 2);
          Words.push_back(Wide ? 0xfc880000u : 0xac880000u); // sd/sw t0,0(a0)
        }
      } else if (Variant == 4)
        Words.push_back(Wide ? 0xfc9d0000u : 0xac9d0000u); // sd/sw sp,0(a0)
      else if (Variant == 5)
        Words.push_back(Wide ? 0x03a0202du : 0x03a02021u); // a0 = sp
      else if (Variant == 6)
        Words.push_back(Wide ? 0x03a5e82fu : 0x03a5e823u); // sp -= a1
      if (Variant >= 12 && Variant <= 14) {
        // A distinct latch feeds the argument PHI. The first variant counts
        // from the original argument, the others include SP in its seed or
        // its update and expose the caller's frame to the callee.
        if (Variant == 13)
          Words.push_back(0x03a02025); // or a0,sp,zero
        Words.insert(Words.end(),
                     {0x30ad0003, // andi $13,a1,3
                      0x11a00004, // header: beq $13,zero,done
                      0,
                      Wide ? 0x65adffffu : 0x25adffffu, // (d)addiu $13,$13,-1
                      0x1000fffc,                       // b header
                      Variant == 14 ? (Wide ? 0x009d202du : 0x009d2021u)
                                    : (Wide ? 0x64840001u : 0x24840001u)});
      }
      Words.insert(Words.end(), {0x0c004080, 0}); // done: jal 0x10200; nop
      if (Variant == 15 || Variant == 16) {
        // A post-call register write reaches the callee only on the backedge.
        Words.push_back(0x03a02025); // or a0,sp,zero
        if (Variant == 16)
          Words.insert(Words.end(), {0x1440fffc, 0}); // bne v0,zero,call; nop
      }
      if (Variant == 7 || Variant == 8 || Variant == 11) {
        if (Variant == 7)
          Words.push_back(Wide ? 0x67bd0030u : 0x27bd0008u);
        if (Variant != 11)
          Words.push_back(0x00002025u); // or a0,zero,zero
        Words.insert(Words.end(), {0x0c004080, 0});
      }
      Words.insert(Words.end(),
                   {Wide ? 0x03c0e82du : 0x03c0e821u, // sp = fp
                    (Wide ? 0xdfbe0000u : 0x8fbe0000u) | SavedFP,
                    (Wide ? 0xdfbf0000u : 0x8fbf0000u) | Link,
                    Wide ? 0x67bd0040u : 0x27bd0020u, 0x03e00008, 0});
      mips_test::ELFBytes File(
          N32 ? (archLittleEndian(Target) ? Arch::MIPS32EL : Arch::MIPS32)
              : Target);
      File.abiFlags();
      if (N32) {
        File.put(36, 0x80000020, 4);
        File.Bytes[0xe2] = 64;
        File.Bytes[0xe4] = 2;
      }
      File.Bytes[0xe5] = Wide ? 2 : 1;
      File.Bytes[0xe7] = 1;
      File.Bytes.resize(0x208);
      const size_t Program = File.Is64 ? 64 : 52;
      File.put(Program + (File.Is64 ? 32 : 16), File.Bytes.size(),
               File.Is64 ? 8 : 4);
      File.put(Program + (File.Is64 ? 40 : 20), File.Bytes.size(),
               File.Is64 ? 8 : 4);
      for (unsigned I = 0; I != Words.size(); ++I)
        File.put(0x100 + I * 4, Words[I], 4);
      File.put(0x200, 0x03e00008, 4);
      File.put(0x204, 0, 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(
          Symbol::makeFunc(Image->Entry, Words.size() * 4));
      Image->Symbols.push_back(Symbol::makeFunc(0x10200, 8));
      Decoder Decode;
      ASSERT_TRUE(Decode.init(*Image));
      const auto Low =
          CFGBuilder().build(*Image, Decode, Image->Entry, "saved_frame");
      ASSERT_TRUE(Low.hasCompleteLiftCoverage());
      auto Pointer = NdType::makePtr();
      Pointer->Size = getTargetRegInfo(Target).PointerSize;
      const auto Signature = floatingCallArguments(
          Target, BinaryFormat::ELF, NdType::makeVoid(), {Pointer});
      ASSERT_TRUE(Signature);
      const std::map<va_t, FloatingCallArguments> Calls{{0x10200, *Signature}};
      // The converter consumes complete summaries; merely supplying the
      // image does not derive the empty callee's argument extent. Exercise
      // an unbounded native call, its known zero-argument contract, and a
      // complete pointer declaration separately.
      const std::map<va_t, int> Counts{{0x10200, 0}};
      for (unsigned Contract = 0; Contract != 3; ++Contract) {
        SCOPED_TRACE(Contract);
        LowToMedConverter Convert;
        Convert.setBinaryImage(&*Image);
        if (Contract == 1)
          Convert.setCallEntryArgumentCounts(&Counts);
        else if (Contract == 2)
          Convert.setCallEntryFloatingArguments(&Calls);
        if (Contract &&
            (Variant == 0 || Variant == 1 || Variant == 8 || Variant == 12 ||
             Variant == 15 || (Variant == 11 && Contract == 1)))
          EXPECT_NO_THROW(Convert.convert(Low, Target, BinaryFormat::ELF));
        else
          EXPECT_THROW(Convert.convert(Low, Target, BinaryFormat::ELF),
                       LowToMedConversionError);
      }
    }
}

TEST(MIPSSourceReturnTargets, OutputReloadNeedsTheDirectCalleesWriteBoundary) {
  enum class Case {
    Valid,
    CalleeWritesCaller,
    Indirect,
    Overwritten,
    LostSP,
    HitsLink,
    StackSource,
    PatchedSlot
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL}) {
    const bool N32 = isMIPSN32(A);
    for (auto C : {Case::Valid, Case::CalleeWritesCaller, Case::Indirect,
                   Case::Overwritten, Case::LostSP, Case::HitsLink,
                   Case::StackSource, Case::PatchedSlot}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << int(C));
      // The caller spills an output pointer, calls a local function,
      // then publishes its result through the reloaded pointer.
      std::vector<uint32_t> Caller{
          0x67bdffe0,
          0xffbf0018,
          0xffbe0010,                      // save ra and fp
          N32 ? 0xafa60000u : 0xffa60000u, // sw/sd a2,0(sp)
          0x3c190001,
          0x37390200, // t9 = 0x10200
          0x0c004080,
          0,                               // jal 0x10200; nop
          N32 ? 0x8fa10000u : 0xdfa10000u, // lw/ld at,0(sp)
          0xfc220000,                      // sd v0,0(at)
          0xdfbe0010,
          0xdfbf0018,
          0x03e00008,
          0x67bd0020};
      std::vector<uint32_t> Callee{
          0x67bdffe0,
          0xffbf0018,
          0x67a40010,                      // a0 = sp + 16
          N32 ? 0x272100f0u : 0x672100f0u, // GP = t9 + 240
          N32 ? 0x8c39ff90u : 0xdc39ff90u, // load t9 from GP - 112
          0x0320f809,
          0x64060008, // jalr t9; li a2,8
          0xdfa20010,
          0xdfbf0018,
          0x03e00008,
          0x67bd0020};
      if (C == Case::CalleeWritesCaller)
        Callee.insert(Callee.begin() + 1, 0xa3a00020); // sb zero,32(sp)
      if (C == Case::HitsLink)
        Callee[6] = 0x64060009; // The ninth byte overwrites the saved link.
      if (C == Case::StackSource)
        Callee.insert(Callee.begin() + 2, 0x67a50008); // a1 = sp + 8
      if (C == Case::Indirect)
        Caller[6] = 0x00e0f809; // jalr a3
      if (C == Case::Overwritten)
        Caller[7] = 0xa3a00001; // sb zero,1(sp)
      if (C == Case::LostSP)
        Caller[7] = 0x03a7e82f; // dsubu sp,sp,a3
      mips_test::ELFBytes File(
          N32 ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32) : A);
      File.abiFlags();
      if (N32) {
        File.put(36, 0x80000020, 4);
        File.Bytes[0xe2] = 64;
        File.Bytes[0xe4] = 2;
      }
      File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = 1; // fpr64 hard-double; source requires an RA proof
      File.Bytes.resize(0x288);
      const size_t P = File.Is64 ? 64 : 52;
      File.put(P + (File.Is64 ? 32 : 16), File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(P + (File.Is64 ? 40 : 20), File.Bytes.size(), File.Is64 ? 8 : 4);
      for (unsigned I = 0; I != Caller.size(); ++I)
        File.put(0x100 + 4 * I, Caller[I], 4);
      for (unsigned I = 0; I != Callee.size(); ++I)
        File.put(0x200 + 4 * I, Callee[I], 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->MIPS);
      Image->MIPS->PICGP = 0x102f0;
      Image->Symbols.push_back(
          Symbol::makeFunc(Image->Entry, Caller.size() * 4));
      Image->Symbols.back().Name = "publish";
      Image->Symbols.push_back(Symbol::makeFunc(0x10200, Callee.size() * 4));
      Image->Symbols.back().Name = "read_word";
      Import I;
      I.Name = "memcpy";
      I.IATAddr = 0x10280;
      Image->Imports.push_back(std::move(I));
      if (C == Case::PatchedSlot)
        Image->BytePatchRanges.emplace_back(
            0x10280 + Image->getPointerSize() - 1, 1);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry, 0x10200};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success, C == Case::Valid) << Result.Error;
        if (!Result.Success)
          EXPECT_NE(Result.Error.find("MIPS source return target"),
                    std::string::npos)
              << Result.Error;
        else {
          EXPECT_EQ(Result.MedFuncs.size(), 2u);
          EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          }
        }
      }
    }
  }
}

TEST(MIPSSourceReturnTargets, FixedImportReadsOnlyItsArgumentRegisters) {
  enum class Case {
    Saved,
    Overwritten,
    DelayRead,
    LaterRead,
    Forwarded,
    Unknown,
    Patched,
    Variadic,
    First,
    Omitted,
    StoreToSlot,
    Bypass,
    DeadAfterCall,
    Declared,
    DeclaredOmitted,
    UnknownWrite,
    Two,
    Floating,
    SkipCall
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C :
         {Case::Saved, Case::Overwritten, Case::DelayRead, Case::LaterRead,
          Case::Forwarded, Case::Unknown, Case::Patched, Case::Variadic,
          Case::First, Case::Omitted, Case::StoreToSlot, Case::Bypass,
          Case::DeadAfterCall, Case::Declared, Case::DeclaredOmitted,
          Case::UnknownWrite, Case::Two, Case::Floating, Case::SkipCall}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << " case " << int(C));
      const bool N32 = isMIPSN32(A);
      // The delay slot puts SP in a1. A call forwarding it to another
      // routine could expose the saved link. malloc takes only a0.
      std::vector<uint32_t> Caller{0x67bdffc0,
                                   0xffbf0038,
                                   0x3c190001,
                                   0x37390200,
                                   0x24040008,
                                   0x0c004080,
                                   C == Case::First ? 0x03a02025u : 0x03a02825u,
                                   0xdfbf0038,
                                   0x03e00008,
                                   0x67bd0040};
      std::vector<uint32_t> Callee{0x67bdffe0,
                                   0xffbf0018,
                                   N32 ? 0x272100f0u : 0x672100f0u,
                                   N32 ? 0x8c39ff90u : 0xdc39ff90u,
                                   0x0320f809,
                                   0,
                                   0xdfbf0018,
                                   0x03e00008,
                                   0x67bd0020};
      if (C == Case::DelayRead)
        Callee[5] = 0x00a02025; // move a0,a1
      if (C == Case::LaterRead || C == Case::Overwritten)
        Callee.insert(Callee.begin() + 6,
                      {C == Case::Overwritten ? 0x24050007u : 0,
                       0x00a01025}); // move v0,a1
      // Read a0, then a1. Only a path bypassing malloc can require the
      // caller to pass both. Either case may still expose the saved link.
      if (C == Case::LaterRead)
        Callee[5] = 0x00803025; // move a2,a0
      if (C == Case::SkipCall) {
        Callee.insert(Callee.begin() + 6, 0x00a01025);      // move v0,a1
        Callee.insert(Callee.begin() + 2, {0x10800005, 0}); // beqz a0,move
      }
      if (C == Case::Forwarded)
        Callee.insert(Callee.begin() + 6, {0x00e0f809, 0}); // jalr a3
      if (C == Case::UnknownWrite)
        Callee.insert(Callee.begin() + 3, 0xacc00000); // sw zero,0(a2)
      if (C == Case::StoreToSlot)
        Callee.insert(Callee.begin() + 3,
                      N32 ? 0xac20ff90u
                          : 0xfc20ff90u); // replace the target before the load
      if (C == Case::Bypass || C == Case::DeadAfterCall)
        Callee.insert(Callee.begin() + 6,
                      {0x10400002,
                       C == Case::DeadAfterCall ? 0x24050000u
                                                : 0, // if (!v0) skip the write
                       0x24050007, 0x00a01025});     // li a1,7; move v0,a1
      mips_test::ELFBytes File(
          N32 ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32) : A);
      File.abiFlags();
      if (N32) {
        File.put(36, 0x80000020, 4);
        File.Bytes[0xe2] = 64;
        File.Bytes[0xe4] = 2;
      }
      File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = 1;
      File.Bytes.resize(0x288);
      const size_t P = File.Is64 ? 64 : 52;
      File.put(P + (File.Is64 ? 32 : 16), File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(P + (File.Is64 ? 40 : 20), File.Bytes.size(), File.Is64 ? 8 : 4);
      for (unsigned I = 0; I != Caller.size(); ++I)
        File.put(0x100 + 4 * I, Caller[I], 4);
      for (unsigned I = 0; I != Callee.size(); ++I)
        File.put(0x200 + 4 * I, Callee[I], 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_TRUE(Image->MIPS);
      Image->MIPS->PICGP = 0x102f0;
      Image->Symbols.push_back(
          {"caller", Image->Entry, 4 * Caller.size(), true});
      Image->Symbols.push_back({"target", 0x10200, 4 * Callee.size(), true});
      Import I;
      I.Name = "malloc";
      if (C == Case::Unknown)
        I.Name = "external_alloc";
      else if (C == Case::Variadic)
        I.Name = "printf";
      else if (C == Case::Two)
        I.Name = "strcmp";
      else if (C == Case::Floating)
        I.Name = "sin";
      I.IATAddr = 0x10280;
      Image->Imports.push_back(std::move(I));
      if (C == Case::Patched)
        Image->BytePatchRanges.emplace_back(
            0x10280 + Image->getPointerSize() - 1, 1);
      // Even an override with the same carriers is not a library contract.
      class Override final : public NullDebugContext {
      public:
        FunctionSym Decl;
        std::optional<FunctionSym>
        resolvePrototype(llvm::StringRef Name) const override {
          return Name == Decl.Name ? std::optional(Decl) : std::nullopt;
        }
        bool hasInfo() const override { return true; }
      } Debug;
      const bool Declared = C == Case::Declared || C == Case::DeclaredOmitted;
      if (C == Case::LaterRead || C == Case::SkipCall || C == Case::Saved) {
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        const auto Low = CFGBuilder().build(*Image, Decode, 0x10200, "target");
        auto P = libc::gnuImportPrototype("malloc", libc::LibCVariant::GNU, A);
        ASSERT_TRUE(P);
        ASSERT_EQ(P->Params.size(), 1u);
        auto Signature = floatingCallArguments(
            A, BinaryFormat::ELF, P->ReturnType, {P->Params.front().second});
        ASSERT_TRUE(Signature);
        auto Reads = mipsCalleeEntryRegisters(*Image, Low, [&](va_t Slot) {
          return Slot == 0x10280 ? &*Signature : nullptr;
        });
        EXPECT_FALSE(Reads.Unread.test(0));
        EXPECT_EQ(Reads.Unread.test(1), C == Case::Saved);
        EXPECT_EQ(Reads.ReadPrefix, C == Case::SkipCall    ? 2u
                                    : C == Case::LaterRead ? 1u
                                                           : 0u);
      }
      if (Declared) {
        auto P = libc::gnuImportPrototype("malloc", libc::LibCVariant::GNU, A);
        ASSERT_TRUE(P);
        Debug.Decl = std::move(*P);
        Debug.Decl.PrototypeLibrary = UserPrototypeLibrary.str();
      }
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        if (C != Case::Omitted && C != Case::DeclaredOmitted)
          Options.OnlyFunctionEntries.insert(0x10200);
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options,
                                     Declared ? &Debug : nullptr);
        const bool Safe = C == Case::Saved || C == Case::Overwritten ||
                          C == Case::Omitted || C == Case::DeadAfterCall;
        EXPECT_EQ(Result.Success, Safe) << Result.Error;
        if (!Result.Success)
          EXPECT_NE(Result.Error.find("MIPS source return target"),
                    std::string::npos)
              << Result.Error;
        else if (LLVM) {
          ASSERT_NE(Result.LlvmModule, nullptr);
          EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        }
      }
    }
}

TEST(MIPSSourceReturnTargets, DirectCallsCheckOnlyObservedIntegerSlots) {
  enum class Case {
    Overwrite,
    Omitted,
    Bypass,
    DelayRead,
    Store,
    Forwards,
    NestedUnread,
    NestedLeafOmitted,
    NestedOmitted,
    NestedAfter,
    NestedDelay,
    NestedIndirect,
    NestedPatched,
    NestedAfterBypass,
    NestedAfterWrite,
    NestedRepeated,
    NestedOther,
    NestedOmittedPatched,
    NestedMutual,
    NestedCycle,
    LaterRead,
    Indirect,
    Patched,
    PatchedCaller,
    LastUnread,
    LastRead,
    Floating
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C : {Case::Overwrite,
                   Case::Omitted,
                   Case::Bypass,
                   Case::DelayRead,
                   Case::Store,
                   Case::Forwards,
                   Case::NestedUnread,
                   Case::NestedLeafOmitted,
                   Case::NestedOmitted,
                   Case::NestedAfter,
                   Case::NestedDelay,
                   Case::NestedIndirect,
                   Case::NestedPatched,
                   Case::NestedAfterBypass,
                   Case::NestedAfterWrite,
                   Case::NestedRepeated,
                   Case::NestedOther,
                   Case::NestedOmittedPatched,
                   Case::NestedMutual,
                   Case::NestedCycle,
                   Case::LaterRead,
                   Case::Indirect,
                   Case::Patched,
                   Case::PatchedCaller,
                   Case::LastUnread,
                   Case::LastRead,
                   Case::Floating}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << " case " << int(C));
      // The delay slot copies the current frame address into an argument
      // register. No callee may observe the incoming frame address.
      std::array<uint32_t, 9> Caller{0x67bdffc0, 0xffbf0038, 0x0c004060,
                                     0x03a02025, // jal target; move a0,sp
                                     0,          0,          0xdfbf0038,
                                     0x03e00008, 0x67bd0040};
      std::vector<uint32_t> Target{
          0x10a00002, 0x24040007, // beqz a1,done; li a0,7
          0x24040008, 0x03e00008,
          0x00801025}; // li a0,8; done: jr ra; move v0,a0
      if (C == Case::Bypass)
        Target[1] = 0;
      if (C == Case::DelayRead)
        Target = {0x03e00008, 0x00801025};
      if (C == Case::Store)
        Target = {0x67bdfff0, 0xffa40000, 0x03e00008, 0x67bd0010};
      const bool Nested = C >= Case::NestedUnread && C <= Case::NestedCycle;
      if (C == Case::Forwards || Nested)
        Target = {0x67bdfff0, 0xffbf0008, 0x0c004070, 0,
                  0xdfbf0008, 0x03e00008, 0x67bd0010};
      if (C == Case::NestedAfter)
        Target.insert(Target.begin() + 4, 0x00801025); // move v0,a0
      if (C == Case::NestedAfterBypass)
        Target.insert(
            Target.begin() + 4,
            {0x10a00002, 0, 0x00801025}); // beqz a1,done; nop; move v0,a0
      if (C == Case::NestedAfterWrite)
        Target.insert(Target.begin() + 4, {0x24040009, 0x00801025});
      if (C == Case::NestedRepeated || C == Case::NestedOther)
        Target.insert(
            Target.begin() + 4,
            {C == Case::NestedRepeated ? 0x0c004070u : 0x0c004080u, 0});
      if (C == Case::NestedDelay)
        Target[3] = 0x00802825; // move a1,a0
      if (C == Case::NestedIndirect)
        Target[2] = 0x0320f809; // jalr t9
      if (C == Case::NestedCycle)
        Target[2] = 0x0c004060; // jal target
      if (C == Case::LaterRead)
        Caller[4] = 0x0c004070; // jal consumer
      if (C == Case::Indirect)
        Caller[2] = 0x0320f809; // jalr t9
      if (C == Case::LastRead || C == Case::LastUnread) {
        Caller[3] = 0x03a05825; // move a7,sp
        Target = {0x03e00008, C == Case::LastRead ? 0x01601025u : 0x24020007u};
      }
      if (C == Case::Floating)
        Caller[3] = 0x44bd6000; // dmtc1 sp,f12
      mips_test::ELFBytes File(
          isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32)
                       : A);
      File.abiFlags();
      if (isMIPSN32(A)) {
        File.put(36, 0x80000020, 4);
        File.Bytes[0xe2] = 64;
        File.Bytes[0xe4] = 2;
      }
      File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = 1;
      std::vector<uint32_t> Consumer{
          0x03e00008,
          Nested ? 0x24020007u : 0x00801025u}; // li v0,7 or move v0,a0
      if (C == Case::NestedMutual) {
        Consumer = Target;
        Consumer[2] = 0x0c004060; // jal target
      }
      File.Bytes.resize(0x208);
      const size_t P = File.Is64 ? 64 : 52;
      File.put(P + (File.Is64 ? 32 : 16), File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(P + (File.Is64 ? 40 : 20), File.Bytes.size(), File.Is64 ? 8 : 4);
      for (unsigned I = 0; I < Caller.size(); ++I)
        File.put(0x100 + 4 * I, Caller[I], 4);
      for (unsigned I = 0; I < Target.size(); ++I)
        File.put(0x180 + 4 * I, Target[I], 4);
      for (unsigned I = 0; I < Consumer.size(); ++I)
        File.put(0x1c0 + 4 * I, Consumer[I], 4);
      File.put(0x200, 0x03e00008, 4);
      File.put(0x204, 0x00801025, 4); // move v0,a0
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(
          {"caller", Image->Entry, 4 * Caller.size(), true});
      Image->Symbols.push_back({"target", 0x10180, 4 * Target.size(), true});
      Image->Symbols.push_back(
          {"consumer", 0x101c0, 4 * Consumer.size(), true});
      Image->Symbols.push_back({"reader", 0x10200, 8, true});
      if (C == Case::NestedPatched || C == Case::NestedOmittedPatched)
        Image->BytePatchRanges.emplace_back(0x101c4, 1);
      if (C == Case::Patched || C == Case::PatchedCaller)
        Image->BytePatchRanges.emplace_back(
            C == Case::Patched ? 0x10184 : 0x1010c, 1);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        const bool CallerOnly = C == Case::Omitted ||
                                C == Case::NestedOmitted ||
                                C == Case::NestedOmittedPatched;
        if (!CallerOnly)
          Options.OnlyFunctionEntries.insert(0x10180);
        if (Nested && !CallerOnly && C != Case::NestedLeafOmitted)
          Options.OnlyFunctionEntries.insert(0x101c0);
        if (C == Case::NestedOther)
          Options.OnlyFunctionEntries.insert(0x10200);
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success,
                  C == Case::Overwrite || C == Case::Omitted ||
                      C == Case::LastUnread || C == Case::NestedUnread ||
                      C == Case::NestedLeafOmitted ||
                      C == Case::NestedOmitted || C == Case::NestedAfterWrite ||
                      C == Case::NestedRepeated)
            << Result.Error;
        if (!Result.Success) {
          const auto *Reason = C == Case::Floating
                                   ? "MIPS floating call ABI is not qualified"
                                   : "MIPS source return target";
          EXPECT_NE(Result.Error.find(Reason), std::string::npos)
              << Result.Error;
        }
      }
    }
}

TEST(MIPSSourceReturnTargets, EntryArgumentMaySurviveOnePredecessor) {
  enum class Case {
    Value,
    Omitted,
    Refused,
    Frame,
    PriorFrame,
    DelayFrame,
    Patched
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C : {Case::Value, Case::Omitted, Case::Refused, Case::Frame,
                   Case::PriorFrame, Case::DelayFrame, Case::Patched}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << " case " << int(C));
      // One arm leaves a2 at its entry value. The other writes an integer.
      // A write of the caller's stack pointer on either arm disqualifies it.
      std::array<uint32_t, 11> Caller{
          0x67bdffe0, 0xffbf0018, 0,          // save ra
          0x10800002, 0,          0x24060007, // beqz a0,call; nop; li a2,7
          0x0c004060, 0,                      // jal target; nop
          0xdfbf0018, 0x03e00008, 0x67bd0020};
      constexpr uint32_t Frame = 0x03a03025; // move a2,sp
      if (C == Case::Frame)
        Caller[5] = Frame;
      if (C == Case::PriorFrame)
        Caller[2] = Frame;
      if (C == Case::DelayFrame)
        Caller[4] = Frame;
      // The pair of xori instructions restores ra but cannot prove a
      // return link. Even without a body, the entry still reads a0..a2.
      const bool Refused = C == Case::Refused;
      const std::array<uint32_t, 5> Target{
          0x0085102d, Refused ? 0x3bff0003u : 0u, Refused ? 0x3bff0003u : 0u,
          0x03e00008, 0x0046102d};
      mips_test::ELFBytes File(
          isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32)
                       : A);
      File.abiFlags();
      if (isMIPSN32(A)) {
        File.put(36, 0x80000020, 4);
        File.Bytes[0xe2] = 64;
        File.Bytes[0xe4] = 2;
      }
      File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = 1;
      File.Bytes.resize(0x194);
      const size_t P = File.Is64 ? 64 : 52;
      File.put(P + (File.Is64 ? 32 : 16), File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(P + (File.Is64 ? 40 : 20), File.Bytes.size(), File.Is64 ? 8 : 4);
      for (unsigned I = 0; I < Caller.size(); ++I)
        File.put(0x100 + 4 * I, Caller[I], 4);
      for (unsigned I = 0; I < Target.size(); ++I)
        File.put(0x180 + 4 * I, Target[I], 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(
          {"caller", Image->Entry, 4 * Caller.size(), true});
      Image->Symbols.push_back({"target", 0x10180, 4 * Target.size(), true});
      if (C == Case::Patched)
        Image->BytePatchRanges.emplace_back(0x10114, 4);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        if (C != Case::Omitted && !Refused)
          Options.OnlyFunctionEntries.insert(0x10180);
        Options.LiftMode = LLVM;
        Options.OmitRefusedFunctions = Refused;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success,
                  C == Case::Value || C == Case::Omitted || Refused)
            << Result.Error;
        if (!Result.Success)
          EXPECT_NE(Result.Error.find("MIPS source return target"),
                    std::string::npos)
              << Result.Error;
        else {
          EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
          ASSERT_EQ(Result.MedFuncs.size(), Options.OnlyFunctionEntries.size());
          const auto &Body = Result.MedFuncs.front();
          ASSERT_EQ(Body.Entry, Image->Entry);
          EXPECT_EQ(Body.Params.size(), 3u);
          if (Body.Params.size() == 3) {
            EXPECT_EQ(Body.Params[2].RegOff, mipsreg::r(6));
            EXPECT_EQ(Body.Params[2].Size, 8u);
          }
          ASSERT_EQ(Body.CallInfos.size(), 1u);
          const auto &Call = Body.CallInfos.front();
          EXPECT_EQ(Call.TargetAddr, 0x10180u);
          EXPECT_EQ(Call.Args.size(), 3u);
          if (Call.Args.size() == 3) {
            EXPECT_EQ(Call.Args[2].Kind, MedVar::Reg);
            EXPECT_EQ(Call.Args[2].RegOff, mipsreg::r(6));
          }
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            auto *CallerIR = Result.LlvmModule->getFunction("caller");
            ASSERT_TRUE(CallerIR);
            EXPECT_EQ(CallerIR->arg_size(), 3u);
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          }
        }
      }
    }
}

TEST(MIPSSourceReturnTargets, PrivateSpillNeedsEveryCalleesStackBoundary) {
  enum class Case {
    Register,
    Local,
    Omitted,
    Split,
    LocalSplit,
    LocalJoin,
    OmittedSplit,
    SplitRead,
    SplitWrite,
    SplitIndirect,
    SplitPop,
    JoinPop,
    SplitBelow,
    SplitByte,
    LateSP,
    Repeated,
    TwoLeaves,
    BothOmitted,
    SecondOmitted,
    BothInvalid,
    SecondInvalid,
    PatchedSecond,
    Read,
    Write,
    IndirectRead,
    CalleeSP,
    SecondCall,
    Indirect,
    Patched,
    Published,
    FrameArgument,
    PartialStore,
    SplitVoid,
    OmittedVoid,
    VoidRead,
    VoidWrite,
    VoidSP,
    Balanced,
    BalancedSplit,
    BalancedOmitted,
    BalancedVoid,
    UnbalancedSplit,
    AboveEntry,
    DynamicSP,
    VoidPublication
  };
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (Case C :
         {Case::Register,        Case::Local,        Case::Omitted,
          Case::Split,           Case::LocalSplit,   Case::LocalJoin,
          Case::OmittedSplit,    Case::SplitRead,    Case::SplitWrite,
          Case::SplitIndirect,   Case::SplitPop,     Case::JoinPop,
          Case::SplitBelow,      Case::SplitByte,    Case::LateSP,
          Case::Repeated,        Case::TwoLeaves,    Case::BothOmitted,
          Case::SecondOmitted,   Case::BothInvalid,  Case::SecondInvalid,
          Case::PatchedSecond,   Case::Read,         Case::Write,
          Case::IndirectRead,    Case::CalleeSP,     Case::SecondCall,
          Case::Indirect,        Case::Patched,      Case::Published,
          Case::FrameArgument,   Case::PartialStore, Case::SplitVoid,
          Case::OmittedVoid,     Case::VoidRead,     Case::VoidWrite,
          Case::VoidSP,          Case::Balanced,     Case::BalancedSplit,
          Case::BalancedOmitted, Case::BalancedVoid, Case::UnbalancedSplit,
          Case::AboveEntry,      Case::DynamicSP,    Case::VoidPublication}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << " case " << int(C));
      // The caller saves FP in a slot above the call SP. With no declared
      // argument extent, only the original leaf can bound stack accesses.
      std::array<uint32_t, 11> Caller{
          0x67bdffc0, 0xffbf0038, 0xffbe0030,             // save ra and fp
          0x0c004060, 0x24040007,                         // jal target; li a0,7
          0,          0,          0xdfbe0030, 0xdfbf0038, // restore fp and ra
          0x03e00008, 0x67bd0040};
      std::vector<uint32_t> Target{
          0x67bdfff0, 0xffa40008,              // daddiu sp,sp,-16; sd a0,8(sp)
          0xdfa20008, 0x03e00008, 0x67bd0010}; // ld v0,8(sp); jr ra; pop
      if (C == Case::Register)
        Target = {0x03e00008, 0x00801025}; // jr ra; move v0,a0
      if (C == Case::SplitVoid || C == Case::OmittedVoid ||
          C == Case::VoidRead || C == Case::VoidWrite || C == Case::VoidSP ||
          C == Case::VoidPublication) {
        // Neither return defines v0. The second delay slot must still be
        // checked even though the caller supplies a nonzero argument.
        Target = {0x10800003, 0,          0x03e00008,
                  0x24050007, 0x03e00008, 0x24050009};
        if (C == Case::VoidRead)
          Target.back() = 0xdfa50030; // ld a1,48(sp)
        if (C == Case::VoidWrite)
          Target.back() = 0xffa50030; // sd a1,48(sp)
        if (C == Case::VoidSP)
          Target.back() = 0x67bdfff0; // daddiu sp,sp,-16
        if (C == Case::VoidPublication) {
          Caller[5] = Caller[3];
          Caller[6] = 0xae020000; // sw v0,0(s0) before the second call
        }
      }
      // A leaf can reserve space without accessing it. Account for the
      // adjustment even if the last use of SP is in a return delay slot.
      if (C == Case::Balanced || C == Case::AboveEntry ||
          C == Case::DynamicSP) {
        Target = {0x67bdfff0, 0x00801025, 0x03e00008, 0x67bd0010};
        if (C == Case::AboveEntry)
          std::swap(Target.front(), Target.back());
        if (C == Case::DynamicSP)
          Target.front() = 0x03a4e82f; // dsubu sp,sp,a0
      }
      if (C == Case::BalancedSplit || C == Case::BalancedOmitted ||
          C == Case::BalancedVoid || C == Case::UnbalancedSplit) {
        Target = {0x67bdfff0, 0x10800003, 0x00801025, 0x03e00008,
                  0x67bd0010, 0x24020009, 0x03e00008, 0x67bd0010};
        if (C == Case::BalancedVoid)
          Target[2] = Target[5] = 0;
        if (C == Case::UnbalancedSplit)
          Target.back() = 0x67bd0008;
      }
      if (C == Case::Split || C == Case::LateSP) {
        // beq a0,zero,second; nop. The last arm returns a constant.
        Target = {0x10800003, 0,          0x03e00008, 0x00041040,
                  0x24020009, 0x03e00008, 0};
        if (C == Case::LateSP)
          Target.back() = 0x67bdfff0; // daddiu sp,sp,-16
      }
      if (C == Case::LocalSplit || C == Case::OmittedSplit ||
          C == Case::SplitRead || C == Case::SplitWrite ||
          C == Case::SplitIndirect || C == Case::SplitPop ||
          C == Case::SplitBelow || C == Case::SplitByte) {
        // Save a0 in this leaf. Both arms reload it and pop in the delay
        // slot. A single access outside the active frame invalidates the leaf.
        Target = {0x67bdfff0, 0xffa40008, 0x10800004, 0,          0xdfa20008,
                  0x03e00008, 0x67bd0010, 0xdfa20008, 0x03e00008, 0x67bd0010};
        if (C == Case::SplitRead)
          Target[7] = 0xdfa20040; // ld v0,64(sp)
        if (C == Case::SplitWrite)
          Target[7] = 0xffa40040; // sd a0,64(sp)
        if (C == Case::SplitIndirect)
          Target[7] = 0xdca20000; // ld v0,0(a1)
        if (C == Case::SplitPop)
          Target[9] = 0;
        if (C == Case::SplitBelow)
          Target[7] = 0xdfa2fff8; // ld v0,-8(sp)
        if (C == Case::SplitByte)
          Target[7] = 0x93a20010; // lbu v0,16(sp)
      }
      if (C == Case::LocalJoin || C == Case::JoinPop) {
        // Each arm writes before a common load and return. One store
        // executes in a branch delay slot.
        Target = {0x67bdfff0, 0xffa40008, 0x10800003, 0,          0x10000002,
                  0xffa50008, 0xffa60008, 0xdfa20008, 0x03e00008, 0x67bd0010};
        if (C == Case::JoinPop)
          Target[5] = 0x67bd0010;
      }
      if (C == Case::Read)
        Target[2] = 0xdfa20040; // ld v0,64(sp) reads caller's saved FP
      if (C == Case::Write)
        Target[1] = 0xffa40040;
      if (C == Case::PartialStore)
        Target[1] = 0xa3a40040; // sb a0,64(sp)
      if (C == Case::IndirectRead)
        Target[2] = 0xdca20000; // ld v0,0(a1)
      if (C == Case::CalleeSP)
        Target.back() = 0;
      const bool OmitFirst = C == Case::Omitted || C == Case::OmittedSplit ||
                             C == Case::OmittedVoid ||
                             C == Case::BalancedOmitted ||
                             C == Case::BothOmitted || C == Case::BothInvalid ||
                             C == Case::PatchedSecond;
      const bool SecondLeaf = C == Case::TwoLeaves || C == Case::BothOmitted ||
                              C == Case::SecondOmitted ||
                              C == Case::PatchedSecond;
      const bool TwoCalls = SecondLeaf || C == Case::SecondCall ||
                            C == Case::BothInvalid || C == Case::SecondInvalid;
      if (C == Case::Repeated || TwoCalls) {
        Caller[5] = C == Case::Repeated ? Caller[3] : 0x0c004070;
        Caller[6] = 0x24040009; // li a0,9
      }
      if (C == Case::Indirect)
        Caller[3] = 0x0320f809; // jalr t9
      if (C == Case::Published)
        Caller[2] = 0xfcbe0000; // sd fp,0(a1)
      if (C == Case::FrameArgument)
        Caller[4] = 0x03a02025; // move a0,sp
      mips_test::ELFBytes File(
          isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32)
                       : A);
      File.abiFlags();
      if (isMIPSN32(A)) {
        File.put(36, 0x80000020, 4);
        File.Bytes[0xe2] = 64;
        File.Bytes[0xe4] = 2;
      }
      File.Bytes[0xe5] = 2;
      File.Bytes[0xe7] = 1;
      File.Bytes.resize(0x1c8);
      const size_t P = File.Is64 ? 64 : 52;
      File.put(P + (File.Is64 ? 32 : 16), File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(P + (File.Is64 ? 40 : 20), File.Bytes.size(), File.Is64 ? 8 : 4);
      for (unsigned I = 0; I < Caller.size(); ++I)
        File.put(0x100 + 4 * I, Caller[I], 4);
      for (unsigned I = 0; I < Target.size(); ++I)
        File.put(0x180 + 4 * I, Target[I], 4);
      File.put(0x1c0, 0x03e00008, 4);
      // A second call either uses a0 or reads the caller's spill slot.
      File.put(0x1c4, SecondLeaf ? 0x00801025 : 0xdfa20030, 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(
          {"caller", Image->Entry, 4 * Caller.size(), true});
      Image->Symbols.push_back({"target", 0x10180, 4 * Target.size(), true});
      Image->Symbols.push_back({"consumer", 0x101c0, 8, true});
      if (C == Case::Patched)
        Image->BytePatchRanges.emplace_back(0x10188, 4);
      if (C == Case::PatchedSecond)
        Image->BytePatchRanges.emplace_back(0x101c4, 4);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        if (!OmitFirst)
          Options.OnlyFunctionEntries.insert(0x10180);
        if (C == Case::TwoLeaves || C == Case::SecondCall)
          Options.OnlyFunctionEntries.insert(0x101c0);
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success,
                  C == Case::Register || C == Case::Local ||
                      C == Case::Omitted || C == Case::Split ||
                      C == Case::LocalSplit || C == Case::LocalJoin ||
                      C == Case::OmittedSplit || C == Case::Repeated ||
                      C == Case::SplitVoid || C == Case::OmittedVoid ||
                      C == Case::Balanced || C == Case::BalancedSplit ||
                      C == Case::BalancedOmitted || C == Case::BalancedVoid ||
                      C == Case::TwoLeaves || C == Case::BothOmitted ||
                      C == Case::SecondOmitted)
            << Result.Error;
        if (!Result.Success)
          EXPECT_NE(Result.Error.find("MIPS source return target"),
                    std::string::npos)
              << Result.Error;
        else {
          EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
          EXPECT_EQ(Result.MedFuncs.size(), Options.OnlyFunctionEntries.size());
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          }
        }
      }
    }
}

TEST(MIPSSourceReturnTargets, PublishedResultNeedsTheDirectLeafsValue) {
  enum class Case {
    Argument,
    ReservedArgument,
    ReservedStack,
    Spill,
    SliceFirst,
    SliceLast,
    SliceByte,
    SliceWord,
    SliceHalf,
    SliceClobber,
    SliceFrame,
    SliceGap,
    SliceJoin,
    SliceJoinOnly,
    SliceJoinFrame,
    SliceJoinMissing,
    SliceJoinSaved,
    SliceJoinClobber,
    SpillOmitted,
    SpillPatched,
    SpillPartial,
    SpillMissing,
    SpillFrame,
    SpillSaved,
    SpillEscaped,
    SpillFromSP,
    SpillJoin,
    SpillJoinOnly,
    SpillJoinFrame,
    SpillJoinMissing,
    SpillJoinSaved,
    SpillRestore,
    SpillAbove,
    SplitResult,
    SplitMissing,
    SplitScratch,
    SplitStack,
    SplitCondition,
    SplitScratchCondition,
    SplitOmitted,
    SplitPatched,
    SplitLoad,
    SplitData,
    SplitDataOmitted,
    SplitDataPatched,
    SplitPriorStore,
    SplitDataStore,
    SplitDataFrame,
    SplitDataSaved,
    JoinedData,
    SplitReplaced,
    SplitOverwritten,
    SplitFrameArgument,
    JoinedResult,
    JoinedStack,
    Literal,
    LogicalShift,
    ArithmeticShift,
    Compare,
    SignedCompare,
    MoveZero,
    MoveNonzero,
    FrameShift,
    FrameCount,
    FrameCompare,
    FrameCondition,
    Missing,
    Scratch,
    Memory,
    FrameRead,
    SavedRead,
    DataRead,
    DataChain,
    DataWithWrite,
    DataWithArgument,
    DataAfterStore,
    OmittedDataRead,
    OmittedPatchedRead,
    Replaced,
    FrameArgument,
    Indirect,
    Omitted,
    OmittedLiteral,
    OmittedScratch,
    OmittedPatched,
    OmittedOutside
  };
  for (Arch A : {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64N32,
                 Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (auto C : {Case::SplitResult,
                   Case::SplitMissing,
                   Case::SplitScratch,
                   Case::SplitStack,
                   Case::SplitCondition,
                   Case::SplitScratchCondition,
                   Case::SplitOmitted,
                   Case::SplitPatched,
                   Case::SplitLoad,
                   Case::SplitData,
                   Case::SplitDataOmitted,
                   Case::SplitDataPatched,
                   Case::SplitPriorStore,
                   Case::SplitDataStore,
                   Case::SplitDataFrame,
                   Case::SplitDataSaved,
                   Case::JoinedData,
                   Case::SplitReplaced,
                   Case::SplitOverwritten,
                   Case::SplitFrameArgument,
                   Case::JoinedResult,
                   Case::JoinedStack,
                   Case::Spill,
                   Case::SliceFirst,
                   Case::SliceLast,
                   Case::SliceByte,
                   Case::SliceWord,
                   Case::SliceHalf,
                   Case::SliceClobber,
                   Case::SliceFrame,
                   Case::SliceGap,
                   Case::SliceJoin,
                   Case::SliceJoinOnly,
                   Case::SliceJoinFrame,
                   Case::SliceJoinMissing,
                   Case::SliceJoinSaved,
                   Case::SliceJoinClobber,
                   Case::SpillOmitted,
                   Case::SpillPatched,
                   Case::SpillPartial,
                   Case::SpillMissing,
                   Case::SpillFrame,
                   Case::SpillSaved,
                   Case::SpillEscaped,
                   Case::SpillJoin,
                   Case::SpillFromSP,
                   Case::SpillJoinFrame,
                   Case::SpillJoinOnly,
                   Case::SpillRestore,
                   Case::SpillJoinMissing,
                   Case::SpillAbove,
                   Case::SpillJoinSaved,
                   Case::Argument,
                   Case::ReservedArgument,
                   Case::ReservedStack,
                   Case::Literal,
                   Case::LogicalShift,
                   Case::ArithmeticShift,
                   Case::Compare,
                   Case::SignedCompare,
                   Case::MoveZero,
                   Case::MoveNonzero,
                   Case::FrameShift,
                   Case::FrameCount,
                   Case::FrameCompare,
                   Case::FrameCondition,
                   Case::Missing,
                   Case::Scratch,
                   Case::Memory,
                   Case::FrameRead,
                   Case::SavedRead,
                   Case::DataRead,
                   Case::DataChain,
                   Case::DataWithWrite,
                   Case::DataWithArgument,
                   Case::DataAfterStore,
                   Case::OmittedDataRead,
                   Case::OmittedPatchedRead,
                   Case::Replaced,
                   Case::FrameArgument,
                   Case::Indirect,
                   Case::Omitted,
                   Case::OmittedLiteral,
                   Case::OmittedScratch,
                   Case::OmittedPatched,
                   Case::OmittedOutside}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << int(C));
      const bool Wide = isMIPS64(A);
      const bool Omitted =
          C == Case::SpillOmitted || C == Case::SpillPatched ||
          C == Case::SliceJoinOnly || C == Case::SpillJoinOnly ||
          C == Case::SplitOmitted || C == Case::SplitPatched ||
          C == Case::SplitDataOmitted || C == Case::SplitDataPatched ||
          C == Case::Omitted || C == Case::OmittedLiteral ||
          C == Case::OmittedDataRead || C == Case::OmittedPatchedRead ||
          C == Case::OmittedScratch || C == Case::OmittedPatched ||
          C == Case::OmittedOutside;
      // Publish the first result, then call again. A terminal store proof
      // cannot cover this. The executed delay slots supply both arguments.
      std::array<uint32_t, 10> Caller{
          Wide ? 0x67bdffe0u : 0x27bdffe0u,
          Wide ? 0xffbf0018u : 0xafbf0018u, // save ra
          0x0c004060,
          0x24040003, // jal 0x10180; li a0,3
          0xae020000, // sw v0,0(s0)
          0x0c004060,
          0x24040004,                       // jal 0x10180; li a0,4
          Wide ? 0xdfbf0018u : 0x8fbf0018u, // restore ra
          0x03e00008,
          Wide ? 0x67bd0020u : 0x27bd0020u};
      std::vector<uint32_t> Callee{
          0x00041040, 0x03e00008,
          0x00441021}; // sll v0,a0,1; jr ra; addu v0,v0,a0
      // Computing a stack offset must not turn an argument into an
      // external read or turn a stack address into an integer result.
      if (C == Case::ReservedArgument || C == Case::ReservedStack)
        Callee = {Wide ? 0x67bdfff0u : 0x27bdfff0u,
                  C == Case::ReservedArgument ? 0x00801025u : 0x03a01025u,
                  0x03e00008, Wide ? 0x67bd0010u : 0x27bd0010u};
      if ((C >= Case::SliceFirst && C <= Case::SliceJoinClobber) ||
          C == Case::Spill || C == Case::SpillOmitted ||
          C == Case::SpillPatched || C == Case::SpillPartial ||
          C == Case::SpillMissing || C == Case::SpillFrame ||
          C == Case::SpillSaved || C == Case::SpillEscaped ||
          C == Case::SpillFromSP || C == Case::SpillJoin ||
          C == Case::SpillJoinOnly || C == Case::SpillJoinFrame ||
          C == Case::SpillJoinMissing || C == Case::SpillJoinSaved ||
          C == Case::SpillRestore || C == Case::SpillAbove) {
        const auto Push = Wide ? 0x67bdfff0u : 0x27bdfff0u;
        const auto Pop = Wide ? 0x67bd0010u : 0x27bd0010u;
        const auto Save = Wide ? 0xffa40008u : 0xafa40008u;   // save a0
        const auto Reload = Wide ? 0xdfa20008u : 0x8fa20008u; // reload v0
        const auto SaveSP = Wide ? 0xffbd0008u : 0xafbd0008u;
        Callee = {Push, Save, 0, Reload, 0x03e00008, Pop};
        if (C == Case::SliceFirst)
          Callee[3] = 0x97a20008; // lhu v0,8(sp)
        if (C == Case::SliceLast)
          Callee[3] = Wide ? 0x87a2000eu : 0x87a2000au; // lh at end
        if (C == Case::SliceByte)
          Callee[3] = 0x83a20009; // lb v0,9(sp)
        if (C == Case::SliceWord)
          Callee[3] = Wide ? 0x8fa2000cu : 0x93a2000bu; // lw or lbu
        if (C == Case::SliceHalf) {
          Callee[1] = 0xa7a40008; // sh a0,8(sp)
          Callee[3] = 0x93a20009; // lbu v0,9(sp)
        }
        if (C == Case::SliceClobber || C == Case::SliceFrame ||
            C == Case::SliceGap) {
          Callee[3] = 0x97a2000a; // lhu v0,10(sp)
          if (C == Case::SliceClobber)
            Callee[2] = 0xa3bd000a; // sb sp,10(sp)
          else
            Callee[1] = C == Case::SliceFrame ? SaveSP : 0xa7a40008u;
        }
        if (C == Case::SpillPartial)
          Callee[2] = 0xa3bd0009; // sb sp,9(sp)
        if (C == Case::SpillMissing)
          Callee[1] = 0xa7a40008; // sh a0,8(sp)
        if (C == Case::SpillFrame)
          Callee[1] = SaveSP;
        if (C == Case::SpillSaved)
          Callee[1] = Wide ? 0xffb10008u : 0xafb10008u; // save s1
        if (C == Case::SpillEscaped)
          Callee[2] = 0xace40000; // sw a0,0(a3)
        if (C == Case::SpillFromSP)
          Caller[3] = 0x03a02025; // move a0,sp
        if (C == Case::SpillRestore)
          Callee.back() = 0;
        if (C == Case::SpillAbove)
          Callee[3] = Wide ? 0xdfa20010u : 0x8fa20010u;
        const bool JoinedSlice =
            C >= Case::SliceJoin && C <= Case::SliceJoinClobber;
        if (JoinedSlice || C == Case::SpillJoin || C == Case::SpillJoinOnly ||
            C == Case::SpillJoinFrame || C == Case::SpillJoinMissing ||
            C == Case::SpillJoinSaved) {
          // Both paths reach the same reload. The fallthrough replaces
          // a0 with zero. Check the condition as well as both stores.
          Callee = {Push,
                    Save,
                    0x10800002,
                    0,
                    Wide ? 0xffa00008u : 0xafa00008u,
                    Reload,
                    0x03e00008,
                    Pop};
          if (JoinedSlice)
            Callee[5] = 0x97a2000a; // lhu v0,10(sp)
          if (C == Case::SliceJoinClobber)
            Callee[4] = 0xa3bd000b; // sb sp,11(sp)
          if (C == Case::SpillJoinFrame || C == Case::SliceJoinFrame)
            Callee[4] = SaveSP;
          if (C == Case::SpillJoinMissing || C == Case::SliceJoinMissing)
            Callee[1] = 0;
          if (C == Case::SpillJoinSaved || C == Case::SliceJoinSaved)
            Callee[2] = 0x12200002; // beq s1,zero,reload
        }
      }
      if (C == Case::SplitResult || C == Case::SplitOmitted ||
          C == Case::SplitMissing || C == Case::SplitScratch ||
          C == Case::SplitStack || C == Case::SplitCondition ||
          C == Case::SplitScratchCondition || C == Case::SplitPatched ||
          C == Case::SplitLoad || C == Case::SplitReplaced ||
          C == Case::SplitOverwritten || C == Case::SplitFrameArgument) {
        // beq a0,zero,second; nop. Each jr writes v0 in its delay slot.
        Callee = {0x10800003, 0,          0x03e00008,
                  0x00041040, 0x03e00008, 0x24020009};
        if (C == Case::SplitLoad)
          Callee = {0x10800003, 0,          0x03e00008, 0x00041040,
                    0x3c020001, 0x03e00008, 0x8c420178}; // lw v0,0x10178
        if (C == Case::SplitReplaced || C == Case::SplitOverwritten) {
          // The delay slot replaces a result already set in the same arm.
          const bool LastIsStack = C == Case::SplitReplaced;
          Callee = {0x10800003,
                    0,
                    0x03e00008,
                    0x00041040,
                    LastIsStack ? 0x24020009u : 0x03a01025u,
                    0x03e00008,
                    LastIsStack ? 0x03a01025u : 0x24020009u};
        }
        if (C == Case::SplitMissing)
          Callee.back() = 0;
        if (C == Case::SplitScratch)
          Callee.back() = 0x02201025; // or v0,s1,zero
        if (C == Case::SplitStack)
          Callee.back() = 0x03a01025; // or v0,sp,zero
        if (C == Case::SplitCondition)
          Callee.front() = 0x13a00003; // beq sp,zero,second
        if (C == Case::SplitScratchCondition)
          Callee.front() = 0x12200003; // beq s1,zero,second
      }
      if (C == Case::SplitData || C == Case::SplitDataOmitted ||
          C == Case::SplitDataPatched || C == Case::SplitPriorStore ||
          C == Case::SplitDataStore || C == Case::SplitDataFrame ||
          C == Case::SplitDataSaved || C == Case::JoinedData) {
        // Both the branch predicate and the values returned in the delay
        // slots read data through a literal base. No incoming pointer is used.
        Callee = {0x3c080001, 0x8d020178, // lui t0,1; lw v0,0x178(t0)
                  0x10400003, 0,          // beqz v0,second; nop
                  0x03e00008, 0x8d020170, // jr ra; lw v0,0x170(t0)
                  0x03e00008, 0x8d020174};
        if (C == Case::JoinedData) {
          // The two loads reach a single return via a PHI.
          Callee[4] = 0x10000002;
          Callee[6] = 0x8d020174;
          Callee[7] = 0x03e00008;
          Callee.push_back(0);
        }
        if (C == Case::SplitPriorStore)
          Caller[3] = 0xae110000; // sw s1,0(s0) in the first call's delay slot
        if (C == Case::SplitDataStore)
          Callee[3] = 0xace20000; // sw v0,0(a3)
        if (C == Case::SplitDataFrame)
          Callee[1] = 0x8fa20000; // lw v0,0(sp)
        if (C == Case::SplitDataSaved)
          Callee.back() = 0x8e220000; // lw v0,0(s1)
      }
      if (C == Case::JoinedResult || C == Case::JoinedStack)
        Callee = {0x10800003,
                  0,
                  0x10000002,
                  0x00041040,
                  C == Case::JoinedStack ? 0x03a01025u : 0x24020009u,
                  0x03e00008,
                  0};
      if (C == Case::Literal || C == Case::OmittedLiteral)
        Callee = {0, 0x03e00008, 0x24020009}; // li v0,9
      if (C == Case::LogicalShift)
        Callee[2] = 0x00041042; // srl v0,a0,1
      if (C == Case::ArithmeticShift)
        Callee[2] = 0x00041043; // sra v0,a0,1
      if (C == Case::Compare)
        Callee[2] = 0x2c820007; // sltiu v0,a0,7
      if (C == Case::SignedCompare)
        Callee[2] = 0x28820007; // slti v0,a0,7
      if (C == Case::MoveZero)
        Callee[2] = 0x0004100a; // movz v0,zero,a0
      if (C == Case::MoveNonzero)
        Callee[2] = 0x0004100b; // movn v0,zero,a0
      if (C == Case::FrameShift)
        Callee[2] = 0x001d1042; // srl v0,sp,1
      if (C == Case::FrameCount)
        Callee[2] = 0x03a41006; // srlv v0,a0,sp
      if (C == Case::FrameCompare)
        Callee[2] = 0x03a4102b; // sltu v0,sp,a0
      if (C == Case::FrameCondition)
        Callee[2] = 0x001d100a; // movz v0,zero,sp
      if (C == Case::Missing)
        Callee = {0, 0x03e00008, 0};
      if (C == Case::Scratch || C == Case::OmittedScratch)
        Callee[2] = 0x02201025; // or v0,s1,zero
      if (C == Case::Memory)
        Callee[2] = 0x8c820000; // lw v0,0(a0)
      if (C == Case::FrameRead)
        Callee[2] = 0x8fa20000; // lw v0,0(sp)
      if (C == Case::SavedRead)
        Callee[2] = 0x8e220000; // lw v0,0(s1)
      if (C == Case::DataRead || C == Case::DataAfterStore ||
          C == Case::OmittedDataRead || C == Case::OmittedPatchedRead) {
        // An external read with no register live-in. The caller must not
        // have published anything before this call, even in its slot.
        Callee = {0x3c020001, 0x03e00008, 0x8c420178}; // lw v0,0x10178
        if (C == Case::DataAfterStore)
          Caller[3] = 0xae110000; // sw s1,0(s0)
      }
      if (C == Case::DataChain)
        Callee = {0x3c020001, Wide && !isMIPSN32(A) ? 0xdc420178u : 0x8c420178u,
                  0x03e00008, 0x8c420000}; // lw v0,0(v0)
      if (C == Case::DataWithWrite)
        Callee = {0x3c020001, 0x8c420178, 0x03e00008,
                  0xace20000}; // sw v0,0(a3)
      if (C == Case::DataWithArgument)
        Callee = {0x3c020001, 0x8c420178, 0x03e00008,
                  0x00441025}; // or v0,v0,a0
      if (C == Case::Replaced)
        Callee[2] = 0x03a01025; // or v0,sp,zero
      if (C == Case::FrameArgument || C == Case::SplitFrameArgument)
        Caller[3] = 0x03a02025; // or a0,sp,zero
      if (C == Case::Indirect)
        Caller[2] = 0x0320f809; // jalr t9
      if (C == Case::OmittedOutside)
        Caller[2] = 0x0c004200; // jal 0x10800, outside the image
      mips_test::ELFBytes File(
          isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32)
                       : A);
      File.abiFlags();
      if (isMIPSN32(A)) {
        File.put(36, 0x80000020, 4);
        File.Bytes[0xe2] = 64;
        File.Bytes[0xe4] = 2;
      }
      File.Bytes[0xe5] = Wide ? 2 : 1;
      File.Bytes[0xe7] = 1; // hard double requires an exact return link
      File.Bytes.resize(0x180 + Callee.size() * 4);
      if (C == Case::DataChain)
        File.put(0x178, 0x10170, Wide && !isMIPSN32(A) ? 8 : 4);
      const size_t P = File.Is64 ? 64 : 52;
      File.put(P + (File.Is64 ? 32 : 16), File.Bytes.size(), File.Is64 ? 8 : 4);
      File.put(P + (File.Is64 ? 40 : 20), File.Bytes.size(), File.Is64 ? 8 : 4);
      for (unsigned I = 0; I != Caller.size(); ++I)
        File.put(0x100 + 4 * I, Caller[I], 4);
      for (unsigned I = 0; I != Callee.size(); ++I)
        File.put(0x180 + 4 * I, Callee[I], 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(
          Symbol::makeFunc(Image->Entry, Caller.size() * 4));
      Image->Symbols.back().Name = "publish";
      Image->Symbols.push_back(Symbol::makeFunc(0x10180, Callee.size() * 4));
      Image->Symbols.back().Name = "scale";
      if (C == Case::SplitPatched || C == Case::SplitDataPatched)
        Image->BytePatchRanges.emplace_back(0x10194, 4);
      if (C == Case::SpillPatched)
        Image->BytePatchRanges.emplace_back(0x1018c, 4);
      if (C == Case::OmittedPatched || C == Case::OmittedPatchedRead)
        Image->BytePatchRanges.emplace_back(0x10188, 4);
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        if (!Omitted)
          Options.OnlyFunctionEntries.insert(0x10180);
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        EXPECT_EQ(Result.Success,
                  C == Case::SliceFirst || C == Case::SliceLast ||
                      C == Case::SliceByte || C == Case::SliceWord ||
                      C == Case::SliceHalf || C == Case::SliceJoin ||
                      C == Case::SliceJoinOnly || C == Case::Spill ||
                      C == Case::SpillOmitted || C == Case::SpillJoin ||
                      C == Case::SpillJoinOnly || C == Case::SplitResult ||
                      C == Case::SplitOmitted || C == Case::JoinedResult ||
                      C == Case::SplitOverwritten || C == Case::SplitData ||
                      C == Case::SplitDataOmitted || C == Case::JoinedData ||
                      C == Case::Argument || C == Case::ReservedArgument ||
                      C == Case::Literal || C == Case::LogicalShift ||
                      C == Case::ArithmeticShift || C == Case::Compare ||
                      C == Case::SignedCompare || C == Case::MoveZero ||
                      C == Case::MoveNonzero || C == Case::DataRead ||
                      C == Case::DataChain || C == Case::OmittedDataRead ||
                      C == Case::Omitted || C == Case::OmittedLiteral)
            << Result.Error;
        if (!Result.Success)
          EXPECT_NE(Result.Error.find("MIPS source return target"),
                    std::string::npos)
              << Result.Error;
        else {
          EXPECT_EQ(Result.MedFuncs.size(), Omitted ? 1u : 2u);
          EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
          if (LLVM) {
            ASSERT_TRUE(Result.LlvmModule);
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          }
        }
      }
    }
}

TEST(MIPSSourceReturnTargets, LogicalZeroMovesRetainExactFrameIdentity) {
  for (Arch Target :
       {Arch::MIPS32, Arch::MIPS32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (unsigned Function : {37u, 38u})
      for (bool ZeroFirst : {false, true})
        for (bool UnknownRegister : {false, true}) {
          SCOPED_TRACE(getArchName(Target));
          SCOPED_TRACE(Function);
          SCOPED_TRACE(ZeroFirst);
          SCOPED_TRACE(UnknownRegister);
          const bool Wide = isMIPS64(Target);
          const auto Move = [&](unsigned To, unsigned From) {
            const unsigned Other = UnknownRegister ? 8 : 0;
            return ((ZeroFirst ? Other : From) << 21) |
                   ((ZeroFirst ? From : Other) << 16) | (To << 11) | Function;
          };
          mips_test::ELFBytes File(Target);
          const uint32_t Words[] = {Wide ? 0x67bdfff0u : 0x27bdfff8u,
                                    Wide ? 0xffbf0008u : 0xafbf0004u,
                                    Wide ? 0xffbe0000u : 0xafbe0000u,
                                    Move(30, 29),
                                    0x24020007,
                                    Move(29, 30),
                                    Wide ? 0xdfbe0000u : 0x8fbe0000u,
                                    Wide ? 0xdfbf0008u : 0x8fbf0004u,
                                    Wide ? 0x67bd0010u : 0x27bd0008u,
                                    0x03e00008,
                                    0};
          File.Bytes.resize(0x100 + sizeof(Words));
          const size_t Program = Wide ? 64 : 52;
          File.put(Program + (Wide ? 32 : 16), File.Bytes.size(), Wide ? 8 : 4);
          File.put(Program + (Wide ? 40 : 20), File.Bytes.size(), Wide ? 8 : 4);
          for (size_t I = 0; I != std::size(Words); ++I)
            File.put(0x100 + I * 4, Words[I], 4);
          ELFLoader Loader;
          auto Image = Loader.loadBuffer(File.buffer());
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          Image->MIPS->FPABI = 1;
          auto Symbol = Symbol::makeFunc(Image->Entry, 44);
          Symbol.Name = "logical_frame";
          Image->Symbols.push_back(std::move(Symbol));
          for (bool LLVM : {false, true}) {
            llvm::LLVMContext Context;
            PipelineOptions Options;
            Options.OnlyFunctionEntries = {Image->Entry};
            Options.LiftMode = LLVM;
            Options.EmitDumpOutput = false;
            auto Result = Pipeline().run(*Image, Context, Options);
            EXPECT_EQ(Result.Success, !UnknownRegister) << Result.Error;
            if (!UnknownRegister && LLVM && Result.Success) {
              ASSERT_TRUE(Result.LlvmModule);
              EXPECT_FALSE(
                  llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
            }
            if (UnknownRegister)
              EXPECT_NE(Result.Error.find("MIPS source return target"),
                        std::string::npos)
                  << Result.Error;
          }
        }
}

TEST(MIPSSourceReturnTargets, SplitFloatingSpillsKeepEveryReachingByte) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL})
    for (bool FP64 : {false, true})
      for (unsigned Flow = 0; Flow != 3; ++Flow)
        for (unsigned Variant = 0; Variant != 9; ++Variant) {
          SCOPED_TRACE(getArchName(Target));
          SCOPED_TRACE(FP64);
          SCOPED_TRACE(Flow);
          SCOPED_TRACE(Variant);
          mips_test::ELFBytes File(Target);
          File.abiFlags();
          File.put(36, FP64 ? 0x70001200 : 0x70001000, 4);
          File.Bytes[0xe5] = FP64 ? 2 : 1;
          File.Bytes[0xe7] = FP64 ? 6 : 1;
          // GCC stages a double argument with two word stores before LDC1.
          // A whole double spill is the control. Neither a missing word nor
          // frame-derived bits may establish that the call preserves RA.
          uint32_t FirstStore = Variant == 1   ? 0xf7ac0010u // sdc1 f12,16(sp)
                                : Variant == 2 ? 0xafbd0010u // sw sp,16(sp)
                                               : 0xafa40010u;
          uint32_t SecondStore = Variant == 1 || Variant == 3 ? 0u
                                 : Variant == 4 ? 0xafa5001cu // overwrite RA
                                                : 0xafa50014u;
          if (Variant >= 7) {
            // Both the double and the low word lack a whole store. The
            // two halves must reach the load separately. Repeating the
            // first half leaves the other half uninitialized.
            const uint32_t Low = archLittleEndian(Target) ? 16 : 20;
            FirstStore = 0xa7a40000u | Low; // sh a0,Low(sp)
            SecondStore = 0xa7a50000u | (Variant == 7 ? Low + 2 : Low);
          } else if (Variant >= 5) {
            // A float call reads only the low word of the double load. The
            // uninitialized high word must not poison that proof, and swapping
            // the initialized word must fail in both byte orders.
            const bool FirstWord = archLittleEndian(Target) == (Variant == 5);
            FirstStore = FirstWord ? 0xafa40010u : 0u;
            SecondStore = FirstWord ? 0u : 0xafa50014u;
          }
          std::vector<uint32_t> Words{0x27bdffe0, 0xafbf001c, FirstStore};
          if (Flow)
            // Both predecessors must initialize every byte used by the call.
            Words.insert(Words.end(), {0x10c00004, 0, SecondStore, 0x10000002,
                                       0, Flow == 2 ? 0u : SecondStore});
          else
            Words.push_back(SecondStore);
          Words.insert(Words.end(),
                       {0xd7ac0010, 0x0c008000, 0, // ldc1; jal; nop
                        0x8fbf001c, 0x24020007, 0x03e00008, 0x27bd0020});
          File.Bytes.resize(0x100 + Words.size() * 4);
          File.put(52 + 16, File.Bytes.size(), 4);
          File.put(52 + 20, File.Bytes.size(), 4);
          for (unsigned I = 0; I != std::size(Words); ++I)
            File.put(0x100 + I * 4, Words[I], 4);
          ELFLoader Loader;
          auto Image = Loader.loadBuffer(File.buffer());
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          Decoder Decode;
          ASSERT_TRUE(Decode.init(*Image));
          const auto Low = CFGBuilder().build(*Image, Decode, Image->Entry,
                                              "split_fp_argument");
          ASSERT_TRUE(Low.hasCompleteLiftCoverage());
          const auto Signature = floatingCallArguments(
              Target, BinaryFormat::ELF, NdType::makeFloat(8),
              {NdType::makeFloat(Variant >= 5 ? 4 : 8)});
          ASSERT_TRUE(Signature);
          const std::map<va_t, FloatingCallArguments> Calls{
              {0x20000, *Signature}};
          LowToMedConverter Convert;
          Convert.setBinaryImage(&*Image);
          Convert.setCallEntryFloatingArguments(&Calls);
          const bool Expected =
              Variant == 1 ||
              ((Variant == 0 || Variant == 5 || Variant == 7) &&
               (Flow != 2 || (Variant == 5 && archLittleEndian(Target))));
          if (Expected)
            EXPECT_NO_THROW(Convert.convert(Low, Target, BinaryFormat::ELF));
          else
            EXPECT_THROW(Convert.convert(Low, Target, BinaryFormat::ELF),
                         LowToMedConversionError);
        }
}

TEST(MIPSSourceReturnTargets, FloatingResultSpillsDoNotPoisonArgumentProofs) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL})
    for (bool FP64 : {false, true})
      for (unsigned ResultKind = 0; ResultKind != 3; ++ResultKind)
        for (unsigned Variant = 0; Variant != 4; ++Variant) {
          SCOPED_TRACE(getArchName(Target));
          SCOPED_TRACE(FP64);
          SCOPED_TRACE(ResultKind);
          SCOPED_TRACE(Variant);
          mips_test::ELFBytes File(Target);
          File.abiFlags();
          File.put(36, FP64 ? 0x70001200 : 0x70001000, 4);
          File.Bytes[0xe5] = FP64 ? 2 : 1;
          File.Bytes[0xe7] = FP64 ? 6 : 1;
          // The incoming double is assembled from two word stores. Querying
          // its reaching values also visits the later result spill, whose
          // numerical provenance depends on this same argument proof.
          // A failed recursive query must not become a permanent negative.
          const uint32_t Spill =
              ResultKind == 1 ? (Variant == 2 ? 0xe7a00024u : 0xe7a00018u)
                              : (Variant == 2 ? 0xf7a00020u : 0xf7a00018u);
          const uint32_t Words[] = {
              0x27bdffd8, 0xafbf0024, Variant == 1 ? 0xafbd0010u : 0xafa40010u,
              0xafa50014, 0xd7ac0010, 0x0c008000,
              0,          Spill,      0x8fbf0024,
              0x24020007, 0x03e00008, 0x27bd0028};
          File.Bytes.resize(0x100 + sizeof(Words));
          File.put(52 + 16, File.Bytes.size(), 4);
          File.put(52 + 20, File.Bytes.size(), 4);
          for (unsigned I = 0; I != std::size(Words); ++I)
            File.put(0x100 + I * 4, Words[I], 4);
          ELFLoader Loader;
          auto Image = Loader.loadBuffer(File.buffer());
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          Decoder Decode;
          ASSERT_TRUE(Decode.init(*Image));
          const auto Low = CFGBuilder().build(*Image, Decode, Image->Entry,
                                              "fp_result_spill");
          ASSERT_TRUE(Low.hasCompleteLiftCoverage());
          const auto Result =
              ResultKind == 0 ? NdType::makeFloat(8)
                              : NdType::makeComplex(ResultKind == 1 ? 4 : 8);
          const auto Signature = floatingCallArguments(
              Target, BinaryFormat::ELF, Result, {NdType::makeFloat(8)});
          ASSERT_TRUE(Signature);
          const std::map<va_t, FloatingCallArguments> Calls{
              {0x20000, *Signature}};
          LowToMedConverter Convert;
          Convert.setBinaryImage(&*Image);
          if (Variant != 3)
            Convert.setCallEntryFloatingArguments(&Calls);
          if (Variant == 0)
            EXPECT_NO_THROW(Convert.convert(Low, Target, BinaryFormat::ELF));
          else
            EXPECT_THROW(Convert.convert(Low, Target, BinaryFormat::ELF),
                         LowToMedConversionError);
        }
}

TEST_P(MIPSPipeline, FloatingCallPreservesOnlyPrivateLinkSlots) {
  for (unsigned Variant = 0; Variant < 6; ++Variant) {
    mips_test::ELFBytes File(GetParam());
    File.abiFlags();
    File.put(File.Is64 ? 48 : 36, File.Is64 ? 0xa0000000 : 0x90001000, 4);
    File.Bytes[0xe3] = 6;
    File.Bytes[0xe5] = 2;
    File.Bytes[0xe7] = File.Is64 ? 1 : 6;
    // A fixed double call with an explicitly saved RA and restored SP.
    // Variant 1 spills into callee-owned storage; 2 observes volatile F12;
    // 3 passes this frame's address to the callee; 4 has no parameters;
    // 5 forwards the result without any explicit COP1 instruction.
    const uint16_t Slot =
        Variant == 1 ? (File.Is64 ? 0xfff8 : 8) : (File.Is64 ? 24 : 28);
    const std::vector<uint32_t> Words{
        File.Is64 ? 0x67bdffe0u : 0x27bdffe0u,
        (File.Is64 ? 0xffbf0000u : 0xafbf0000u) | Slot,
        Variant == 3 ? 0x03a02025u : 0u,                       // or a0,sp,zero
        0xe8000000u | uint32_t((0x20000 - (0x1010c + 4)) / 4), // balc
        Variant == 5   ? 0u
        : Variant == 2 ? 0x462c6000u
                       : 0x46200000u, // add.d
        (File.Is64 ? 0xdfbf0000u : 0x8fbf0000u) | Slot,
        File.Is64 ? 0x67bd0020u : 0x27bd0020u,
        0x03e00009,
        0};
    File.Bytes.resize(0x100 + Words.size() * 4);
    const auto P = File.Is64 ? 64 : 52;
    File.put(P + (File.Is64 ? 32 : 16), File.Bytes.size(), File.Is64 ? 8 : 4);
    File.put(P + (File.Is64 ? 40 : 20), File.Bytes.size(), File.Is64 ? 8 : 4);
    for (size_t I = 0; I < Words.size(); ++I)
      File.put(0x100 + I * 4, Words[I], 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, Words.size() * 4));
    Decoder Decode;
    ASSERT_TRUE(Decode.init(*Image));
    CFGBuilder Builder;
    auto Low = Builder.build(*Image, Decode, Image->Entry, "fp_call");
    ASSERT_TRUE(Low.hasCompleteLiftCoverage());
    auto Pointer = NdType::makePtr(NdType::makeVoid());
    Pointer->Size = File.Is64 ? 8 : 4;
    std::vector<TypeRef> Parameters;
    if (Variant != 4)
      Parameters.push_back(Variant == 3 ? Pointer : NdType::makeFloat(8));
    const auto Signature = floatingCallArguments(
        GetParam(), BinaryFormat::ELF, NdType::makeFloat(8), Parameters);
    ASSERT_TRUE(Signature);
    const std::map<va_t, FloatingCallArguments> Calls{{0x20000, *Signature}};
    LowToMedConverter Convert;
    Convert.setBinaryImage(&*Image);
    if (Variant == 0) {
      // This caller reads f0 immediately after the call. A floating argument
      // does not define f0 when the declared result is in v0 or is void.
      for (const auto &Result :
           {NdType::makeVoid(), NdType::makeInt(Pointer->Size), Pointer}) {
        const auto OtherSignature = floatingCallArguments(
            GetParam(), BinaryFormat::ELF, Result, Parameters);
        ASSERT_TRUE(OtherSignature);
        const std::map<va_t, FloatingCallArguments> Other{
            {0x20000, *OtherSignature}};
        Convert.setCallEntryFloatingArguments(&Other);
        EXPECT_THROW(Convert.convert(Low, GetParam(), BinaryFormat::ELF),
                     LowToMedConversionError);
      }
    }
    Convert.setCallEntryFloatingArguments(&Calls);
    if (Variant > 0 && Variant < 4)
      EXPECT_THROW(Convert.convert(Low, GetParam(), BinaryFormat::ELF),
                   LowToMedConversionError);
    else {
      auto Med = Convert.convert(Low, GetParam(), BinaryFormat::ELF);
      inferMedTypes(Med, GetParam());
      ASSERT_TRUE(Med.ReturnType);
      EXPECT_EQ(Med.ReturnType->Kind, NdTypeKind::Float);
      EXPECT_EQ(Med.ReturnType->Size, 8);
      if (Variant == 5) {
        auto WrongProfile = *Image;
        WrongProfile.MIPS->FPABI = 0;
        Convert.setBinaryImage(&WrongProfile);
        EXPECT_THROW(Convert.convert(Low, GetParam(), BinaryFormat::ELF),
                     LowToMedConversionError);
        Convert.setBinaryImage(&*Image);
      }
      class FloatingDebug final : public NullDebugContext {
      public:
        bool NoParameters = false;
        std::optional<FunctionSym>
        resolveFunction(va_t Address) const override {
          if (Address != 0x20000)
            return std::nullopt;
          FunctionSym F;
          F.Addr = Address;
          F.Name = "fp_callee";
          F.ReturnType = NdType::makeFloat(8);
          if (!NoParameters)
            F.Params = {{"value", NdType::makeFloat(8)}};
          F.PlatformConvention = true;
          F.PrototypeFromHeader = true;
          return F;
        }
        std::optional<FunctionSym>
        resolvePrototypeABI(llvm::StringRef Name) const override {
          return Name == "fp_callee" ? resolveFunction(0x20000) : std::nullopt;
        }
        bool hasInfo() const override { return true; }
      } Debug;
      Debug.NoParameters = Variant == 4;
      for (bool Imported : {false, true}) {
        Image->Exports.clear();
        Image->Imports.clear();
        if (Imported) {
          Import I;
          I.Name = "fp_callee";
          I.IATAddr = 0x20000;
          Image->Imports.push_back(std::move(I));
        } else {
          Export E;
          E.Name = "fp_callee";
          E.Addr = 0x20000;
          Image->Exports.push_back(std::move(E));
        }
        for (bool LLVM : {false, true}) {
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.OnlyFunctionEntries = {Image->Entry};
          Options.LiftMode = LLVM;
          Options.EmitDumpOutput = false;
          auto Result = Pipeline().run(*Image, Context, Options, &Debug);
          ASSERT_TRUE(Result.Success) << Result.Error;
          ASSERT_EQ(Result.MedFuncs.size(), 1u);
          EXPECT_EQ(Result.MedFuncs.front().ReturnType->Kind,
                    NdTypeKind::Float);
          ASSERT_EQ(Result.MedFuncs.front().CallInfos.size(), 1u);
          EXPECT_EQ(Result.MedFuncs.front().CallInfos.front().Args.size(),
                    Parameters.size());
          if (LLVM) {
            ASSERT_NE(Result.LlvmModule, nullptr);
            EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          }
        }
      }
    }
  }
}

TEST_P(MIPSPipeline, NarrowReadsRetainTheIncomingIntegerCarrier) {
  // SEB/SEH on n64 also require a sign-extended word. SB/SH read only the
  // narrow value and impose no input extension, so they exercise raw carriers.
  for (uint32_t Word : {0x7c041420u, 0x7c041620u, 0xa0a40000u, 0xa4a40000u}) {
    const bool Store = Word >> 26 >= 40;
    mips_test::ELFBytes File(GetParam());
    File.put(0x100, Word, 4);
    File.put(0x104, 0x03e00008, 4);
    File.put(0x108, 0, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Symbol = Symbol::makeFunc(Image->Entry, 12);
    Symbol.Name = "mips_narrow_read";
    Image->Symbols.push_back(std::move(Symbol));
    for (bool LLVM : {false, true}) {
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      ASSERT_EQ(Result.MedFuncs.front().Params.size(), Store ? 2u : 1u);
      const unsigned Bytes = isMIPS64(GetParam()) ? 8 : 4;
      EXPECT_EQ(Result.MedFuncs.front().Params.front().Size, Bytes);
      if (LLVM) {
        ASSERT_TRUE(Result.LlvmModule);
        const auto *Body = Result.LlvmModule->getFunction("mips_narrow_read");
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->arg_size(), Store ? 2u : 1u);
        EXPECT_TRUE(Body->getArg(0)->getType()->isIntegerTy(Bytes * 8));
      }
    }
  }
}

TEST_P(MIPSPipeline, AccumulatorSourceRequiresDefinedInputsAcrossEncodings) {
  for (bool Compressed : {false, true}) {
    if (Compressed && isMIPS64(GetParam()))
      continue;
    for (bool High : {false, true})
      for (bool Defined : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << Compressed << "/" << High << "/" << Defined);
        mips_test::ELFBytes File(GetParam());
        std::vector<uint32_t> Words;
        if (Compressed) {
          File.put(36, 0x74001000, 4);
          File.put(24, 0x10101, 4);
          if (Defined)
            Words.push_back(0xecb8); // mult a0,a1
          Words.push_back(High ? 0xea10 : 0xea12);
          Words.push_back(0xe8a0); // jrc ra
        } else {
          if (Defined)
            Words.push_back(High ? 0x00800011 : 0x00800013); // mt[hi/lo] a0
          Words.push_back(High ? 0x00001010 : 0x00001012);
          Words.push_back(0x03e00008); // jr ra
          Words.push_back(0);
        }
        const unsigned Width = Compressed ? 2 : 4;
        for (unsigned I = 0; I != Words.size(); ++I)
          File.put(0x100 + I * Width, Words[I], Width);
        ELFLoader Loader;
        auto Image = Loader.loadBuffer(File.buffer());
        ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
        auto Symbol = Symbol::makeFunc(Image->Entry, Words.size() * Width);
        Symbol.Name = "accumulator_read";
        Image->Symbols.push_back(std::move(Symbol));
        Decoder Decode;
        ASSERT_TRUE(Decode.init(*Image));
        const auto Low = CFGBuilder().build(*Image, Decode, Image->Entry,
                                            "accumulator_read");
        ASSERT_TRUE(Low.hasCompleteLiftCoverage());
        for (bool WithImage : {false, true}) {
          LowToMedConverter Convert;
          if (WithImage)
            Convert.setBinaryImage(&*Image);
          if (Defined)
            EXPECT_NO_THROW(
                Convert.convert(Low, GetParam(), BinaryFormat::ELF));
          else
            EXPECT_THROW(Convert.convert(Low, GetParam(), BinaryFormat::ELF),
                         LowToMedConversionError);
        }
        for (bool LLVM : {false, true}) {
          llvm::LLVMContext Context;
          PipelineOptions Options;
          Options.OnlyFunctionEntries = {Image->Entry};
          Options.LiftMode = LLVM;
          Options.EmitDumpOutput = false;
          const auto Result = Pipeline().run(*Image, Context, Options);
          EXPECT_EQ(Result.Success, Defined) << Result.Error;
          if (!Defined)
            EXPECT_NE(Result.Error.find("HI/LO"), std::string::npos)
                << Result.Error;
        }
      }
  }
}

TEST_P(MIPSPipeline, AccumulatorJoinsAndCallsCannotInventSourceState) {
  for (unsigned Bank = 0; Bank != 4; ++Bank)
    for (bool High : {false, true})
      for (bool Defined : {false, true})
        for (bool Call : {false, true}) {
          const uint32_t Write =
              (High ? 0x00800011 : 0x00800013) | (Bank << 11);
          const uint32_t Read = (High ? 0x00001010 : 0x00001012) | (Bank << 21);
          // The branch's taken path skips the write. A dominating write makes
          // both arms defined. Across a call only a fresh write is sufficient.
          const bool Wide = isMIPS64(GetParam());
          std::vector<uint32_t> Words =
              Call ? std::vector<uint32_t>{Wide ? 0x67bdfff0u : 0x27bdffe8u,
                                           Wide ? 0xffbf0008u : 0xafbf0014u,
                                           Write,
                                           0x0c00404c,
                                           0,
                                           Defined ? Write : 0,
                                           Read,
                                           Wide ? 0xdfbf0008u : 0x8fbf0014u,
                                           0x03e00008,
                                           Wide ? 0x67bd0010u : 0x27bd0018u}
                   : std::vector<uint32_t>{
                         Defined ? Write : 0, 0x10a00003, 0, Write,
                         0x10000002,          0,          0, Read,
                         0x03e00008,          0};
          if (Bank && Call)
            // DSP source requires an authenticated return link. Carry RA in
            // callee-saved s0; cross-call stack-link recovery is not admitted.
            Words = {Wide ? 0x67bdfff0u : 0x27bdffe8u,
                     Wide ? 0xffb00008u : 0xafb00014u,
                     0x03e08025,
                     Write,
                     0x0c00404c,
                     0,
                     Defined ? Write : 0,
                     Read,
                     0x0200f825,
                     Wide ? 0xdfb00008u : 0x8fb00014u,
                     0x03e00008,
                     Wide ? 0x67bd0010u : 0x27bd0018u};
          SCOPED_TRACE(::testing::Message()
                       << Bank << "/" << High << "/" << Defined << "/" << Call);
          mips_test::ELFBytes File(GetParam());
          if (Bank) {
            File.abiFlags();
            File.put(0xec, 1, 4);
          }
          File.Bytes.resize(0x140);
          const unsigned Program = File.Is64 ? 64 : 52;
          File.put(Program + (File.Is64 ? 32 : 16), File.Bytes.size(),
                   File.Is64 ? 8 : 4);
          File.put(Program + (File.Is64 ? 40 : 20), File.Bytes.size(),
                   File.Is64 ? 8 : 4);
          for (unsigned I = 0; I != Words.size(); ++I)
            File.put(0x100 + I * 4, Words[I], 4);
          File.put(0x130, 0x03e00008, 4);
          File.put(0x134, 0, 4);
          ELFLoader Loader;
          auto Image = Loader.loadBuffer(File.buffer());
          ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
          Image->Symbols.push_back(
              Symbol::makeFunc(Image->Entry, Words.size() * 4));
          Image->Symbols.push_back(Symbol::makeFunc(0x10130, 8));
          Decoder Decode;
          ASSERT_TRUE(Decode.init(*Image));
          const auto Low = CFGBuilder().build(*Image, Decode, Image->Entry,
                                              "accumulator_paths");
          ASSERT_TRUE(Low.hasCompleteLiftCoverage());
          for (bool WithImage : {false, true}) {
            LowToMedConverter Convert;
            if (WithImage)
              Convert.setBinaryImage(&*Image);
            const bool MissingMode = Call && !WithImage;
            if (Defined && !MissingMode)
              EXPECT_NO_THROW(
                  Convert.convert(Low, GetParam(), BinaryFormat::ELF));
            else {
              try {
                Convert.convert(Low, GetParam(), BinaryFormat::ELF);
                FAIL() << "unqualified accumulator/call source was accepted";
              } catch (const LowToMedConversionError &Error) {
                EXPECT_NE(std::string(Error.what())
                              .find(MissingMode ? "instruction mode" : "HI/LO"),
                          std::string::npos)
                    << Error.what();
              }
            }
          }
        }
}

TEST_P(MIPSPipeline, AccumulatorPhiChecksOnlyReadJoinsAndRejectsAbsentEdges) {
  for (uint64_t Register :
       {mipsreg::HI, mipsreg::LO, mipsreg::AC1HI, mipsreg::AC1LO,
        mipsreg::AC2HI, mipsreg::AC2LO, mipsreg::AC3HI, mipsreg::AC3LO}) {
    MedFunc Function;
    Function.Blocks.emplace_back();
    auto &Block = Function.Blocks.back();
    PhiNode Phi;
    Phi.Output.Kind = MedVar::Reg;
    Phi.Output.Id = 1;
    Phi.Output.SSAVer = 0;
    Phi.Output.RegOff = Register;
    Phi.Output.Size = isMIPS64(GetParam()) ? 8 : 4;
    Phi.Output.TheArch = GetParam();
    Phi.Args = {{0, MedVar::makeUnspecified(Phi.Output.Size, GetParam())},
                {1, MedVar::makeConst(7, Phi.Output.Size)}};
    Block.Phis.push_back(Phi);
    EXPECT_NO_THROW(requireMIPSSourceAccumulators(Function));
    MedOp Read;
    Read.Opcode = NdOp::COPY;
    Read.Output = Phi.Output;
    Read.Output.Id = 2;
    Read.Output.RegOff = mipsreg::V0;
    Read.addInput(Phi.Output);
    Block.Ops.push_back(Read);
    EXPECT_THROW(requireMIPSSourceAccumulators(Function),
                 LowToMedConversionError);
    Block.Phis[0].Args[0].second = MedVar::makeConst(9, Phi.Output.Size);
    EXPECT_NO_THROW(requireMIPSSourceAccumulators(Function));
  }
}

TEST(MIPSSourceFrame, AShortLoadReadsTheStartOfTheStoredWord) {
  // On big-endian targets a cast of the stored integer would instead
  // select the bytes at the other end of the slot.
  for (Arch A : {Arch::MIPS32, Arch::MIPS64})
    for (bool Signed : {false, true}) {
      SCOPED_TRACE(getArchName(A));
      SCOPED_TRACE(Signed);
      const bool Wide = isMIPS64(A);
      mips_test::ELFBytes File(A);
      File.put(0x100, Wide ? 0x67bdfff0u : 0x27bdfff0u, 4);
      File.put(0x104, Wide ? 0xffa40008u : 0xafa40008u, 4);   // save a0
      File.put(0x108, Signed ? 0x87a20008u : 0x97a20008u, 4); // lh or lhu
      File.put(0x10c, 0x03e00008, 4);
      File.put(0x110, Wide ? 0x67bd0010u : 0x27bd0010u, 4);
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, 20));
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.HighFuncs.size(), 1u);
      CEmitterOptions Emit;
      Emit.TheArch = A;
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Image;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
      EXPECT_NE(
          Text.find(Signed ? "(int16_t *)&var_m8" : "(uint16_t *)&var_m8"),
          std::string::npos)
          << Text;
    }
}

TEST(MIPSSourceFrame, N32WordStackAdjustmentDoesNotExposeTheFrame) {
  for (bool Little : {false, true}) {
    SCOPED_TRACE(Little);
    mips_test::ELFBytes File(Little ? Arch::MIPS32EL : Arch::MIPS32);
    File.put(36, 0x80000020, 4);
    File.put(0x100, 0x27bdfff0, 4); // addiu sp,sp,-16
    File.put(0x104, 0xafa4000c, 4); // sw a0,12(sp)
    File.put(0x108, 0x24a50001, 4); // addiu a1,a1,1
    File.put(0x10c, 0x8fa8000c, 4); // lw t0,12(sp)
    File.put(0x110, 0x0105102d, 4); // daddu v0,t0,a1
    File.put(0x114, 0x03e00008, 4); // jr ra
    File.put(0x118, 0x27bd0010, 4); // addiu sp,sp,16
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, 28));
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.EmitDumpOutput = false;
    auto Result = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.HighFuncs.size(), 1u);
    CEmitterOptions Emit;
    Emit.TheArch = Image->Arch;
    Emit.Format = BinaryFormat::ELF;
    Emit.Image = &*Image;
    std::string Text;
    llvm::raw_string_ostream Output(Text);
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
    EXPECT_EQ(Text.find("stack_storage["), std::string::npos) << Text;
    EXPECT_EQ(Text.find("frame_base"), std::string::npos) << Text;
    // A general GPR is not known to hold a sign-extended word on entry.
    EXPECT_NE(Text.find("neverd_mips_require_word((uint64_t)(arg1))"),
              std::string::npos)
        << Text;
  }
}

TEST(MIPSWordChecks, LLVMSourceReusesOnlyProvedOperands) {
  for (Arch A :
       {Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL})
    for (bool Change : {false, true}) {
      SCOPED_TRACE(testing::Message() << getArchName(A) << Change);
      mips_test::ELFBytes File(
          isMIPSN32(A) ? (archLittleEndian(A) ? Arch::MIPS32EL : Arch::MIPS32)
                       : A);
      if (isMIPSN32(A))
        File.put(36, llvm::ELF::EF_MIPS_ARCH_64R2 | llvm::ELF::EF_MIPS_ABI2, 4);
      File.put(0x100, 0x00851021, 4);              // addu v0,a0,a1
      File.put(0x104, Change ? 0x00a6282d : 0, 4); // daddu a1,a1,a2 or nop
      File.put(0x108, 0x03e00008, 4);              // jr ra
      File.put(0x10c, 0x00451023, 4);              // subu v0,v0,a1
      auto Image = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      ASSERT_EQ(Image->Arch, A);
      Image->Symbols.push_back(Symbol::makeFunc(Image->Entry, 16));
      for (bool Source : {false, true}) {
        SCOPED_TRACE(Source);
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.LiftMode = true;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.SourceProjection = Source;
        Options.NoOpt = true;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        unsigned Checks = 0;
        for (const auto &Block : Result.MedFuncs[0].Blocks)
          for (const auto &Op : Block.Ops)
            if (Op.Opcode == NdOp::INTRINSIC && Op.Inputs[0].isConst() &&
                Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSRequireWord))
              ++Checks;
        EXPECT_EQ(Checks, 4u);
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        const auto *Trap = Result.LlvmModule->getFunction("llvm.trap");
        ASSERT_NE(Trap, nullptr);
        EXPECT_EQ(Trap->getNumUses(), Source ? (Change ? 3u : 2u) : 4u);
      }
    }
}

TEST_P(MIPSPipeline, ReturnSlotComputationReachesCAndLLVMWithCorrectABI) {
  mips_test::ELFBytes File(GetParam());
  File.put(0x100, 0x03e00008, 4);                          // jr ra
  File.put(0x104, File.Is64 ? 0x0085102d : 0x00851021, 4); // [d]addu v0,a0,a1
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto Function = Symbol::makeFunc(Image->Entry, 8);
  Function.Name = "mips_add";
  Image->Symbols.push_back(std::move(Function));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.LiftMode = LLVM;
    Options.EmitDumpOutput = false;
    auto Result = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_EQ(Result.MedFuncs[0].Params.size(), 2u);
    ASSERT_EQ(Result.FunctionAudits.size(), 1u);
    EXPECT_TRUE(Result.FunctionAudits[0].UnsupportedInstructions.empty());
    EXPECT_TRUE(Result.FunctionAudits[0].DecodeFailures.empty());
    EXPECT_TRUE(Result.FunctionAudits[0].TruncatedPaths.empty());
    EXPECT_EQ(Result.MedIRVerifierFailures, 0u);
    if (LLVM) {
      ASSERT_NE(Result.LlvmModule, nullptr);
      EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      const auto &Layout = Result.LlvmModule->getDataLayout();
      EXPECT_EQ(Layout.isLittleEndian(), File.Little);
      EXPECT_EQ(Layout.getPointerSize(), File.Is64 ? 8u : 4u);
      const auto *Body = Result.LlvmModule->getFunction("mips_add");
      ASSERT_NE(Body, nullptr);
      EXPECT_FALSE(Body->isDeclaration());
      EXPECT_EQ(Body->arg_size(), 2u);
    } else {
      ASSERT_EQ(Result.HighFuncs.size(), 1u);
      CEmitterOptions Emit;
      Emit.TheArch = GetParam();
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Image;
      std::string Text;
      llvm::raw_string_ostream Output(Text);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
      EXPECT_NE(Text.find("mips_add"), std::string::npos) << Text;
      EXPECT_NE(Text.find("return"), std::string::npos) << Text;
    }
  }
}

TEST_P(MIPSPipeline, O32WideReturnUsesTargetWordOrderInLLVM) {
  if (isMIPS64(GetParam()))
    return;
  MedFunc Function;
  Function.Name = "mips_wide_constant";
  Function.Entry = 0x1000;
  Function.ReturnType = NdType::makeInt(8, false);
  Function.Blocks.emplace_back();
  auto &Block = Function.Blocks.back();
  Block.Id = 0;
  Block.StartAddr = 0x1000;
  for (unsigned I = 0; I < 2; ++I) {
    MedOp Copy;
    Copy.Opcode = NdOp::COPY;
    Copy.Addr = 0x1000 + I * 4;
    Copy.Output.Kind = MedVar::Reg;
    Copy.Output.RegOff = I ? mipsreg::V1 : mipsreg::V0;
    Copy.Output.Size = 4;
    Copy.Output.TheArch = GetParam();
    Copy.Output.Id = I + 1;
    Copy.Output.SSAVer = 1;
    Copy.addInput(MedVar::makeConst(I ? 0x55667788u : 0x11223344u, 4));
    Block.Ops.push_back(Copy);
  }
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1008;
  Block.Ops.push_back(Return);
  llvm::LLVMContext Context;
  MedLLVMEmitter Emitter;
  const auto Module = Emitter.emit({Function}, Context, "wide", GetParam());
  ASSERT_NE(Module, nullptr);
  ASSERT_FALSE(llvm::verifyModule(*Module, &llvm::errs()));
  auto *Body = Module->getFunction("mips_wide_constant");
  ASSERT_NE(Body, nullptr);
  // The emitter deliberately materializes mutable register slots. Promote
  // them and fold the arithmetic before comparing the observable result.
  llvm::LoopAnalysisManager Loops;
  llvm::FunctionAnalysisManager Analyses;
  llvm::CGSCCAnalysisManager SCCs;
  llvm::ModuleAnalysisManager Modules;
  llvm::PassBuilder Passes;
  Passes.registerModuleAnalyses(Modules);
  Passes.registerCGSCCAnalyses(SCCs);
  Passes.registerFunctionAnalyses(Analyses);
  Passes.registerLoopAnalyses(Loops);
  Passes.crossRegisterProxies(Loops, Analyses, SCCs, Modules);
  llvm::FunctionPassManager Optimize;
  Optimize.addPass(llvm::PromotePass());
  Optimize.addPass(llvm::InstCombinePass());
  Optimize.run(*Body, Analyses);
  const auto *Ret =
      llvm::dyn_cast<llvm::ReturnInst>(Body->back().getTerminator());
  ASSERT_NE(Ret, nullptr);
  const auto *Value = llvm::dyn_cast<llvm::ConstantInt>(Ret->getReturnValue());
  std::string IR;
  llvm::raw_string_ostream IRStream(IR);
  Module->print(IRStream, nullptr);
  ASSERT_NE(Value, nullptr) << IR;
  EXPECT_EQ(Value->getZExtValue(), archLittleEndian(GetParam())
                                       ? 0x5566778811223344ull
                                       : 0x1122334455667788ull);
}

TEST(MIPSCallTarget, N32ZeroShiftKeepsTheRuntimeCallee) {
  for (Arch Container : {Arch::MIPS32, Arch::MIPS32EL}) {
    SCOPED_TRACE(int(Container));
    mips_test::ELFBytes File(Container);
    File.put(36, 0x80000020, 4); // MIPS64r2, n32
    const uint32_t Words[] = {
        0x27bdfff0, // addiu sp,sp,-16
        0xffbf0008, // sd ra,8(sp)
        0x0005c800, // sll t9,a1,0
        0x0320f809, // jalr t9
        0,          // nop
        0xdfbf0008, // ld ra,8(sp)
        0x03e00008, // jr ra
        0x27bd0010, // addiu sp,sp,16
    };
    for (unsigned I = 0; I < std::size(Words); ++I)
      File.put(0x100 + 4 * I, Words[I], 4);
    auto Image = ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    ASSERT_TRUE(isMIPSN32(Image->Arch));
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.EmitDumpOutput = false;
    Options.SourceProjection = true;
    Options.LiftMode = true;
    auto Result = Pipeline().run(*Image, Context, Options);
    EXPECT_TRUE(Result.Success) << Result.Error;
    if (!Result.Success)
      continue;
    ASSERT_TRUE(Result.LlvmModule);
    EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    unsigned Indirect = 0;
    for (const auto &F : *Result.LlvmModule)
      for (const auto &Block : F)
        for (const auto &I : Block)
          if (const auto *Call = llvm::dyn_cast<llvm::CallInst>(&I);
              Call && Call->isIndirectCall()) {
            ++Indirect;
            ASSERT_EQ(F.arg_size(), 2u);
            ASSERT_EQ(Call->arg_size(), 1u);
            EXPECT_EQ(Call->getArgOperand(0), F.getArg(0));
            const auto *Target = Call->getCalledOperand();
            while (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(Target))
              Target = Cast->getOperand(0);
            EXPECT_EQ(Target, F.getArg(1));
          }
    EXPECT_EQ(Indirect, 1u);
  }
}

TEST_P(MIPSPipeline, CapturedIndirectCalleeRetainsItsIncomingArguments) {
  for (bool WordWrite : {false, true}) {
    SCOPED_TRACE(WordWrite);
    mips_test::ELFBytes File(GetParam());
    File.Bytes.resize(0x148);
    const unsigned Width = File.Is64 ? 8 : 4;
    const size_t Load = File.Is64 ? 64 : 52;
    File.put(Load + (File.Is64 ? 32 : 16), File.Bytes.size(), Width);
    File.put(Load + (File.Is64 ? 40 : 20), File.Bytes.size(), Width);
    const uint32_t Words[] = {
        File.Is64 ? 0x67bdffe0u : 0x27bdffe8u, // [d]addiu sp,sp,-32/-24
        File.Is64 ? 0xffbf0018u : 0xafbf0014u, // s[d/w] ra,24/20(sp)
        0x3c190001,
        0x37390140, // t9 = 0x10140
        WordWrite ? 0x00042000u
                  : 0u, // sll a0,a0,0 truncates/sign-extends; NOP does not
        0x0320f809,
        0xafa40000, // jalr t9; slot stores a0 to frame
        File.Is64 ? 0xdfbf0018u : 0x8fbf0014u, // l[d/w] ra,24/20(sp)
        0x03e00008,                            // jr ra
        File.Is64 ? 0x67bd0020u : 0x27bd0018u};
    for (unsigned I = 0; I < std::size(Words); ++I)
      File.put(0x100 + I * 4, Words[I], 4);
    File.put(0x140, 0x03e00008, 4);
    File.put(0x144, File.Is64 ? 0x0085102d : 0x00851021, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Caller = Symbol::makeFunc(0x10100, sizeof(Words));
    Caller.Name = "captured_call";
    Image->Symbols.push_back(std::move(Caller));
    auto Callee = Symbol::makeFunc(0x10140, 8);
    Callee.Name = "mips_add";
    Image->Symbols.push_back(std::move(Callee));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      ASSERT_EQ(Result.MedFuncs[0].Params.size(), 2u);
      // The truncating write is part of the body, not an incoming extension
      // promise: inferred source parameters keep their complete carriers.
      EXPECT_EQ(Result.MedFuncs[0].Params[0].Size, Width);
      EXPECT_EQ(Result.MedFuncs[0].Params[1].Size, Width);
      ASSERT_EQ(Result.MedFuncs[0].CallInfos.size(), 1u);
      EXPECT_EQ(Result.MedFuncs[0].CallInfos[0].TargetAddr, 0x10140u);
      ASSERT_EQ(Result.MedFuncs[0].CallInfos[0].Args.size(), 2u);
      EXPECT_EQ(Result.MedFuncs[0].CallInfos[0].Args[0].Size, Width);
      if (LLVM) {
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        const auto *Body = Result.LlvmModule->getFunction("captured_call");
        ASSERT_NE(Body, nullptr);
        EXPECT_EQ(Body->arg_size(), 2u);
        EXPECT_TRUE(Body->getArg(0)->getType()->isIntegerTy(Width * 8));
      }
    }
  }
}

TEST_P(MIPSPipeline, DynamicCopyObjectIsAnExternalDependencyInC) {
  for (unsigned Access : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(Access);
    mips_test::ELFBytes File(GetParam());
    File.runtimeRelocation(126, true); // R_MIPS_COPY
    File.put(0x100, 0x3c040001, 4);
    File.put(0x104, 0x348403c0, 4);
    File.put(0x108, 0x8c820000, 4);
    if (Access == 0) {
      File.put(0x10c, 0x03e00008, 4);
      File.put(0x110, 0, 4);
    } else if (Access == 3) {
      File.put(0x100, 0x3c050001, 4); // lui a1,1
      File.put(0x104, 0x34a503c0, 4); // ori a1,a1,0x3c0
      File.put(0x108, File.Is64 ? 0x0085202d : 0x00852021, 4);
      File.put(0x10c, 0x03e00008, 4);
      File.put(0x110, 0x8c820000, 4); // indexed lw v0,0(a0)
    } else {
      File.put(0x108, Access == 1 ? 0x8c820000 : 0x24020000, 4);
      File.put(0x10c, 0x90830001, 4); // lbu v1,1(a0)
      File.put(0x110, 0x03e00008, 4);
      File.put(0x114, 0x00431021, 4); // add v0,v0,v1
    }
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Function =
        Symbol::makeFunc(Image->Entry, Access == 1 || Access == 2 ? 24 : 20);
    Function.Name = "read_copied_object";
    Image->Symbols.push_back(std::move(Function));
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.EmitDumpOutput = false;
    auto Result = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    if (Access == 3) {
      // Exercise the emitter's indexed-object contract with the COPY symbol
      // as an established address. Bare LUI/ORI immediates alone do not prove
      // address provenance for the full pipeline.
      unsigned Addresses = 0;
      auto MarkAddress = [&](auto &&Self, const ExprPtr &Expr) -> void {
        if (!Expr)
          return;
        if (Expr->Kind == ExprKind::Const && Expr->ConstVal == 0x103c0) {
          Expr->ConstProvenance = ConstantAddressProvenance::Address;
          ++Addresses;
        }
        Expr->forEachChildExpr(
            [&](const ExprPtr &Child) { Self(Self, Child); });
      };
      for (auto &High : Result.HighFuncs)
        walkStmts(High.Body, [&](HighStmt &Stmt) {
          forEachExpr(Stmt, [&](const ExprPtr &Expr) {
            MarkAddress(MarkAddress, Expr);
          });
        });
      ASSERT_GT(Addresses, 0u);
    }
    CEmitterOptions Emit;
    Emit.TheArch = GetParam();
    Emit.Format = BinaryFormat::ELF;
    Emit.Image = &*Image;
    std::string Text;
    llvm::raw_string_ostream Output(Text);
    if (Access) {
      EXPECT_THROW(HighCEmitter().emit(Result.HighFuncs, Output, Emit),
                   std::invalid_argument);
      continue;
    }
    ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
    EXPECT_NE(Text.find("extern int32_t fixture_import;"), std::string::npos)
        << Text;
    EXPECT_EQ(Text.find("fixture_import ="), std::string::npos) << Text;
  }
}

TEST(MIPSPipeline, O32CopyPointerUsesItsExternalHeaderDeclaration) {
  for (Arch Target : {Arch::MIPS32, Arch::MIPS32EL}) {
    for (const std::string Name : {"optarg", "stderr"}) {
      SCOPED_TRACE(Name);
      mips_test::ELFBytes File(Target);
      File.runtimeRelocation(126, true);
      std::fill(File.Bytes.begin() + 0x341, File.Bytes.begin() + 0x350, 0);
      std::copy(Name.begin(), Name.end(), File.Bytes.begin() + 0x341);
      File.put(0x100, 0x3c040001, 4);
      File.put(0x104, 0x348403c0, 4);
      File.put(0x108, 0x8c820000, 4);
      File.put(0x10c, 0x03e00008, 4);
      File.put(0x110, 0, 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      auto Function = Symbol::makeFunc(Image->Entry, 20);
      Function.Name = "read_header_object";
      Image->Symbols.push_back(std::move(Function));
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      CEmitterOptions Emit;
      Emit.TheArch = Target;
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Image;
      std::string Text;
      llvm::raw_string_ostream Output(Text);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
      EXPECT_NE(Text.find(Name), std::string::npos) << Text;
      EXPECT_NE(Text.find(Name == "stderr" ? "#include <stdio.h>"
                                           : "#include <unistd.h>"),
                std::string::npos)
          << Text;
      EXPECT_EQ(Text.find(Name + " ="), std::string::npos) << Text;
    }
  }
}

TEST_P(MIPSPipeline, ReadonlyAndWritableScalarsUseTheImageByteOrder) {
  for (bool Writable : {false, true}) {
    SCOPED_TRACE(Writable);
    mips_test::ELFBytes File(GetParam());
    File.Bytes.resize(0x308);
    const unsigned Width = File.Is64 ? 8 : 4;
    const size_t Head = File.Is64 ? 64 : 52;
    const size_t Data = File.Is64 ? 120 : 84;
    File.put(File.Is64 ? 56 : 44, 2, 2);
    File.put(Head + (File.Is64 ? 4 : 24), 5, 4); // RX code
    File.put(Data, 1, 4);
    File.put(Data + (File.Is64 ? 4 : 24), Writable ? 6 : 4, 4);
    File.put(Data + (File.Is64 ? 8 : 4), 0x300, Width);
    File.put(Data + (File.Is64 ? 16 : 8), 0x10300, Width);
    File.put(Data + (File.Is64 ? 32 : 16), 8, Width);
    File.put(Data + (File.Is64 ? 40 : 20), 8, Width);
    File.put(Data + (File.Is64 ? 48 : 28), 0x1000, Width);
    File.put(0x300, 0x12345678, 4);
    File.put(0x100, 0x3c040001, 4);                // lui a0,1
    File.put(0x104, 0x34840300, 4);                // ori a0,a0,0x300
    File.put(0x108, 0x8c820000, 4);                // lw v0,0(a0)
    File.put(0x10c, 0x03e00008, 4);                // jr ra
    File.put(0x110, Writable ? 0xac800000 : 0, 4); // sw zero,0(a0) / nop
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Function = Symbol::makeFunc(Image->Entry, 20);
    Function.Name = "read_image_scalar";
    Image->Symbols.push_back(std::move(Function));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      if (LLVM) {
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        EXPECT_EQ(Result.LlvmModule->getDataLayout().isLittleEndian(),
                  File.Little);
      } else {
        CEmitterOptions Emit;
        Emit.TheArch = GetParam();
        Emit.Format = BinaryFormat::ELF;
        Emit.Image = &*Image;
        std::string Text;
        llvm::raw_string_ostream Output(Text);
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
        EXPECT_TRUE(Text.find("305419896") != std::string::npos ||
                    Text.find("12345678") != std::string::npos)
            << Text;
        EXPECT_EQ(Text.find("2018915346"), std::string::npos) << Text;
      }
    }
  }
}

TEST_P(MIPSPipeline, MergeOnlyImageReadsBindTheOriginalByteSpan) {
  for (bool Writable : {false, true}) {
    SCOPED_TRACE(Writable);
    mips_test::ELFBytes File(GetParam());
    File.Bytes.resize(0x308);
    const unsigned Width = File.Is64 ? 8 : 4;
    const size_t Head = File.Is64 ? 64 : 52;
    const size_t Data = File.Is64 ? 120 : 84;
    File.put(File.Is64 ? 56 : 44, 2, 2);
    File.put(Head + (File.Is64 ? 4 : 24), 5, 4); // RX code
    File.put(Data, 1, 4);
    File.put(Data + (File.Is64 ? 4 : 24), Writable ? 6 : 4, 4);
    File.put(Data + (File.Is64 ? 8 : 4), 0x300, Width);
    File.put(Data + (File.Is64 ? 16 : 8), 0x10300, Width);
    File.put(Data + (File.Is64 ? 32 : 16), 8, Width);
    File.put(Data + (File.Is64 ? 40 : 20), 8, Width);
    File.put(Data + (File.Is64 ? 48 : 28), 0x1000, Width);
    File.put(0x300, 0x12345678, 4);
    File.put(0x100, 0x3c040001, 4); // lui a0,1
    File.put(0x104, 0x34840301, 4); // ori a0,a0,0x301
    File.put(0x108, 0x00001025, 4); // or v0,zero,zero
    File.put(0x10c, 0x88820000 | (File.Little ? 3 : 0), 4);
    File.put(0x110, 0x98820000 | (File.Little ? 0 : 3), 4);
    File.put(0x114, 0x03e00008, 4);
    File.put(0x118, 0, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto Function = Symbol::makeFunc(Image->Entry, 28);
    Function.Name = "read_image_merge";
    Image->Symbols.push_back(std::move(Function));
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      if (LLVM) {
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        EXPECT_EQ(Result.LlvmModule->getDataLayout().isLittleEndian(),
                  File.Little);
        unsigned Bytes = 0;
        for (const auto &Function : *Result.LlvmModule)
          for (const auto &Block : Function)
            for (const auto &Instruction : Block)
              if (const auto *Read =
                      llvm::dyn_cast<llvm::LoadInst>(&Instruction))
                if (Read->isVolatile()) {
                  ++Bytes;
                  EXPECT_TRUE(llvm::isa<llvm::GlobalVariable>(
                      llvm::getUnderlyingObject(Read->getPointerOperand())));
                }
        EXPECT_GE(Bytes, 2u);
      } else {
        unsigned ScalarAddresses = 0;
        for (auto &Function : Result.HighFuncs)
          walkStmts(Function.Body, [&](HighStmt &Statement) {
            forEachExpr(Statement, [&](const ExprPtr &Root) {
              std::vector<ExprPtr> Pending{Root};
              while (!Pending.empty()) {
                const auto E = Pending.back();
                Pending.pop_back();
                if (!E)
                  continue;
                if ((E->IntrinsicId == Intrinsic::MIPSLwl ||
                     E->IntrinsicId == Intrinsic::MIPSLwr) &&
                    E->Operands[0]->Kind == ExprKind::Const) {
                  E->Operands[0]->ConstProvenance =
                      ConstantAddressProvenance::Scalar;
                  ++ScalarAddresses;
                }
                Pending.insert(Pending.end(), E->Operands.begin(),
                               E->Operands.end());
              }
            });
          });
        ASSERT_GE(ScalarAddresses, 2u);
        CEmitterOptions Emit;
        Emit.TheArch = GetParam();
        Emit.Format = BinaryFormat::ELF;
        Emit.Image = &*Image;
        std::string Text;
        llvm::raw_string_ostream Output(Text);
        ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
        EXPECT_NE(Text.find("const volatile uint8_t"), std::string::npos)
            << Text;
        // Numeric value occurrences keep their spelling; actual memory
        // arguments must be projected through the collected backing.
        EXPECT_EQ(Text.find(")(66817)"), std::string::npos) << Text;
        EXPECT_EQ(Text.find(")(0x10301)"), std::string::npos) << Text;
        EXPECT_EQ(Text.find(")(66820)"), std::string::npos) << Text;
        EXPECT_EQ(Text.find(")(0x10304)"), std::string::npos) << Text;
      }
    }
  }
}

TEST_P(MIPSPipeline, MulDropsDeadAccumulatorsBeforeSourceABIRecovery) {
  mips_test::ELFBytes File(GetParam());
  File.put(0x100, 0x70851002, 4); // mul v0,a0,a1
  File.put(0x104, 0x03e00008, 4);
  File.put(0x108, 0, 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto FunctionSymbol = Symbol::makeFunc(Image->Entry, 12);
  FunctionSymbol.Name = "mips_mul";
  Image->Symbols.push_back(std::move(FunctionSymbol));
  for (bool LLVM : {false, true}) {
    llvm::LLVMContext Context;
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Image->Entry};
    Options.LiftMode = LLVM;
    Options.EmitDumpOutput = false;
    auto Result = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    EXPECT_EQ(Result.MedFuncs[0].Params.size(), 2u);
    for (const auto &Block : Result.MedFuncs[0].Blocks)
      for (const auto &Op : Block.Ops)
        if (!Op.Dead && Op.Opcode == NdOp::INTRINSIC)
          EXPECT_NE(Op.Inputs[0].ConstVal,
                    uint64_t(Intrinsic::MIPSUnpredictable));
    if (LLVM) {
      ASSERT_NE(Result.LlvmModule, nullptr);
      EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
    } else {
      CEmitterOptions Emit;
      Emit.TheArch = GetParam();
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Image;
      std::string Text;
      llvm::raw_string_ostream Output(Text);
      EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
      EXPECT_EQ(Text.find("unpredictable"), std::string::npos) << Text;
    }
  }
}

TEST_P(MIPSPipeline,
       MergePairsDiscardUnobservedImplementationDependentUpperWord) {
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    mips_test::ELFBytes File(GetParam());
    File.put(0x100, 0x00a01025, 4); // or v0,a1,zero: arbitrary incoming bits
    const uint32_t Left = 0x88820000 | (File.Little ? 3 : 0);
    const uint32_t Right = 0x98820000 | (File.Little ? 0 : 3);
    File.put(0x104, Reverse ? Right : Left, 4);
    File.put(0x108, Reverse ? Left : Right, 4);
    File.put(0x10c, 0x03e00008, 4);
    File.put(0x110, 0, 4);
    ELFLoader Loader;
    auto Image = Loader.loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    auto FunctionSymbol = Symbol::makeFunc(Image->Entry, 20);
    FunctionSymbol.Name = "mips_merge_pair";
    Image->Symbols.push_back(std::move(FunctionSymbol));
    for (bool LLVM : {false, true}) {
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      ASSERT_TRUE(Result.Success) << Result.Error;
      ASSERT_EQ(Result.MedFuncs.size(), 1u);
      EXPECT_EQ(Result.MedFuncs[0].Params.size(), 1u);
      EXPECT_FALSE(Result.MedFuncs[0].ReturnsNoValue);
      unsigned Loads = 0;
      for (const auto &Block : Result.MedFuncs[0].Blocks)
        for (const auto &Op : Block.Ops)
          if (!Op.Dead && Op.Opcode == NdOp::INTRINSIC) {
            EXPECT_NE(Op.Inputs[0].ConstVal, uint64_t(Intrinsic::MIPSLwrUpper));
            Loads += Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSLwl) ||
                     Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSLwr);
          }
      EXPECT_EQ(Loads, 2u);
      if (LLVM) {
        ASSERT_NE(Result.LlvmModule, nullptr);
        EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
        unsigned VolatileBytes = 0;
        for (const auto &Function : *Result.LlvmModule)
          for (const auto &Block : Function)
            for (const auto &Instruction : Block)
              if (const auto *Read =
                      llvm::dyn_cast<llvm::LoadInst>(&Instruction))
                VolatileBytes +=
                    Read->isVolatile() && Read->getType()->isIntegerTy(8);
        EXPECT_GE(VolatileBytes, 2u);
      } else {
        CEmitterOptions Emit;
        Emit.TheArch = GetParam();
        Emit.Format = BinaryFormat::ELF;
        Emit.Image = &*Image;
        std::string Text;
        llvm::raw_string_ostream Output(Text);
        EXPECT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
        EXPECT_NE(Text.find("const volatile uint8_t"), std::string::npos)
            << Text;
        EXPECT_EQ(Text.find("lwr_upper"), std::string::npos) << Text;
      }
    }
  }
}

TEST_P(MIPSPipeline, CompleteMergePairsDoNotReadAnUninitializedDestination) {
  for (unsigned Bytes : {4u, 8u}) {
    if (Bytes == 8 && !isMIPS64(GetParam()))
      continue;
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Bytes);
      SCOPED_TRACE(Reverse);
      mips_test::ELFBytes File(GetParam());
      const uint32_t Left = ((Bytes == 8 ? 26u : 34u) << 26) | (4u << 21) |
                            (2u << 16) | (File.Little ? Bytes - 1 : 0);
      const uint32_t Right = ((Bytes == 8 ? 27u : 38u) << 26) | (4u << 21) |
                             (2u << 16) | (File.Little ? 0 : Bytes - 1);
      File.put(0x100, Reverse ? Right : Left, 4);
      File.put(0x104, Reverse ? Left : Right, 4);
      File.put(0x108, 0x03e00008, 4);
      File.put(0x10c, 0, 4);
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      auto Symbol = Symbol::makeFunc(Image->Entry, 16);
      Symbol.Name = "mips_complete_pair";
      Image->Symbols.push_back(std::move(Symbol));
      for (bool LLVM : {false, true}) {
        llvm::LLVMContext Context;
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Image->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        auto Result = Pipeline().run(*Image, Context, Options);
        ASSERT_TRUE(Result.Success) << Result.Error;
        ASSERT_EQ(Result.MedFuncs.size(), 1u);
        EXPECT_EQ(Result.MedFuncs[0].Params.size(), 1u);
        unsigned Loads = 0;
        for (const auto &Block : Result.MedFuncs[0].Blocks)
          for (const auto &Op : Block.Ops)
            if (!Op.Dead && Op.Opcode == NdOp::INTRINSIC &&
                mips::mergeLoad(
                    static_cast<Intrinsic>(Op.Inputs[0].ConstVal))) {
              if (!Loads)
                EXPECT_TRUE(Op.Inputs[2].isConst());
              ++Loads;
            }
        EXPECT_EQ(Loads, 2u);
        if (LLVM) {
          ASSERT_NE(Result.LlvmModule, nullptr);
          EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
          EXPECT_EQ(
              Result.LlvmModule->getFunction("mips_complete_pair")->arg_size(),
              1u);
        } else {
          CEmitterOptions Emit;
          Emit.TheArch = GetParam();
          Emit.Format = BinaryFormat::ELF;
          Emit.Image = &*Image;
          std::string Text;
          llvm::raw_string_ostream Output(Text);
          ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Output, Emit));
          EXPECT_EQ(Text.find("unknown_register"), std::string::npos) << Text;
          EXPECT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
        }
      }
    }
  }
}

TEST_P(MIPSPipeline,
       MergePairsKeepOldBitsWhenTheAddressConsumesThePartialValue) {
  mips_test::ELFBytes File(GetParam());
  File.put(0x100, 0x00801025, 4);                         // or v0,a0,zero
  File.put(0x104, 0x88420000 | (File.Little ? 3 : 0), 4); // lwl v0,off(v0)
  File.put(0x108, 0x98420000 | (File.Little ? 0 : 3), 4); // lwr v0,off(v0)
  File.put(0x10c, 0x03e00008, 4);
  File.put(0x110, 0, 4);
  ELFLoader Loader;
  auto Image = Loader.loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto FunctionSymbol = Symbol::makeFunc(Image->Entry, 20);
  FunctionSymbol.Name = "mips_merge_address_alias";
  Image->Symbols.push_back(std::move(FunctionSymbol));
  llvm::LLVMContext Context;
  PipelineOptions Options;
  Options.OnlyFunctionEntries = {Image->Entry};
  Options.EmitDumpOutput = false;
  auto Result = Pipeline().run(*Image, Context, Options);
  ASSERT_TRUE(Result.Success) << Result.Error;
  ASSERT_EQ(Result.MedFuncs.size(), 1u);
  unsigned FirstLoads = 0;
  for (const auto &Block : Result.MedFuncs[0].Blocks)
    for (const auto &Op : Block.Ops)
      if (!Op.Dead && Op.Opcode == NdOp::INTRINSIC &&
          Op.Inputs[0].ConstVal == uint64_t(Intrinsic::MIPSLwl)) {
        EXPECT_FALSE(Op.Inputs[2].isConst());
        ++FirstLoads;
      }
  EXPECT_EQ(FirstLoads, 1u);
}

TEST_P(MIPSPipeline, ObservableMulAccumulatorsCannotBecomeStaleSourceValues) {
  for (bool Overwrite : {false, true}) {
    for (unsigned Read : {16u, 18u}) {
      mips_test::ELFBytes File(GetParam());
      File.put(0x100, 0x70851002, 4);                 // mul v0,a0,a1
      File.put(0x104, Overwrite ? 0x00850018 : 0, 4); // mult a0,a1
      File.put(0x108, 0x03e00008, 4);
      File.put(0x10c, 0x00001000 | Read, 4); // mfhi/mflo v0
      ELFLoader Loader;
      auto Image = Loader.loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
      auto FunctionSymbol = Symbol::makeFunc(Image->Entry, 16);
      FunctionSymbol.Name = "mul_accumulator";
      Image->Symbols.push_back(std::move(FunctionSymbol));
      llvm::LLVMContext Context;
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Image->Entry};
      Options.LiftMode = true;
      Options.EmitDumpOutput = false;
      auto Result = Pipeline().run(*Image, Context, Options);
      EXPECT_EQ(Result.Success, Overwrite) << Result.Error;
      if (!Overwrite)
        EXPECT_NE(Result.Error.find("unpredictable"), std::string::npos)
            << Result.Error;
    }
  }
}

TEST_P(MIPSPipeline,
       PartialAccumulatorHistoryMustBeProvenBeforeSourceEmission) {
  for (bool High : {false, true})
    for (unsigned Case = 0; Case != 4; ++Case) {
      // Case 0 observes an unread MULT result after a partial write; Case 1
      // consumes it via MFHI $zero; Case 2 overwrites both halves; Case 3 joins
      // the consumed/unconsumed histories and must conservatively refuse.
      std::vector<uint32_t> Words = {0x00850018};
      if (Case == 3)
        Words.insert(Words.end(), {0x10c00002, 0});
      if (Case == 1 || Case == 3)
        Words.push_back(0x00000010);
      Words.push_back(High ? 0x00800011 : 0x00800013);
      if (Case == 2)
        Words.push_back(High ? 0x00a00013 : 0x00a00011);
      Words.insert(Words.end(),
                   {High ? 0x00001012u : 0x00001010u, 0x03e00008, 0});
      mips_test::ELFBytes F(GetParam());
      for (unsigned N = 0; N < Words.size(); ++N)
        F.put(0x100 + N * 4, Words[N], 4);
      ELFLoader L;
      auto I = L.loadBuffer(F.buffer());
      ASSERT_TRUE(bool(I)) << llvm::toString(I.takeError());
      for (bool LLVM : {false, true}) {
        llvm::LLVMContext C;
        PipelineOptions O;
        O.OnlyFunctionEntries = {I->Entry};
        O.LiftMode = LLVM;
        O.EmitDumpOutput = false;
        auto R = Pipeline().run(*I, C, O);
        const bool Defined = Case == 1 || Case == 2;
        if (Defined)
          EXPECT_TRUE(R.Success) << R.Error;
        else if (LLVM || !R.Success)
          EXPECT_FALSE(R.Success);
        else {
          CEmitterOptions E;
          E.TheArch = GetParam();
          E.Format = BinaryFormat::ELF;
          E.Image = &*I;
          std::string Text;
          llvm::raw_string_ostream Out(Text);
          EXPECT_THROW(HighCEmitter().emit(R.HighFuncs, Out, E),
                       std::runtime_error);
        }
      }
    }
}

INSTANTIATE_TEST_SUITE_P(Profiles, MIPSPipeline,
                         ::testing::Values(Arch::MIPS32, Arch::MIPS32EL,
                                           Arch::MIPS64, Arch::MIPS64EL));

} // namespace
