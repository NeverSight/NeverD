//===- ModuleJumpTableBudgetTests.cpp - Bounded module inventory ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Separates retained evidence from repeated CFG work, whose allowance grows
/// with the code an inventory reads.
///
//===----------------------------------------------------------------------===//

#include "NeverDLiftFixture.h"
#include "PipelineLowIRDetail.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/support/Parallel.h"

#include "llvm/Support/Error.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <vector>

using namespace neverd;

namespace {

class ModuleJumpTableBudget : public NeverDLiftTest {
protected:
  struct Inputs {
    BinaryImage Image;
    std::vector<LowFunc> Functions;
  };

  void SetUp() override {
    NeverDLiftTest::SetUp();
    if (!hasCrossTargetClang())
      GTEST_SKIP() << "cross-target Clang is unavailable";
  }

  std::optional<Inputs> fixture(unsigned CodeReferences = 0,
                                bool PureAfterCall = false,
                                const std::string &ExtraAssembly = {}) {
    const auto Source = tmpFile("inventory.s");
    const auto Object = tmpFile("inventory.o");
    {
      std::ifstream Original(fs::path(TEST_SOURCE_DIR) /
                             "x86_64/test_module_address_owner_induction.s");
      if (!Original)
        return std::nullopt;
      std::ofstream Out(Source);
      if (PureAfterCall) {
        std::string Assembly((std::istreambuf_iterator<char>(Original)), {});
        const std::string Entry = "module_owner_safe_dispatch:\n";
        const auto At = Assembly.find(Entry);
        if (At == std::string::npos)
          return std::nullopt;
        Assembly.insert(At + Entry.size(),
                        "callq module_pure_intrinsic_callee\n"
                        "pdepq %rdx, %rcx, %r8\n");
        Out << Assembly;
        Out << "\n.text\n.globl module_pure_intrinsic_callee\n"
               ".type module_pure_intrinsic_callee,@function\n"
               "module_pure_intrinsic_callee:\nxorl %eax,%eax\nretq\n"
               ".size module_pure_intrinsic_callee,"
               ".-module_pure_intrinsic_callee\n";
      } else {
        Out << Original.rdbuf();
      }
      if (CodeReferences) {
        Out << "\n.section .text.module_inventory,\"ax\",@progbits\n"
               ".globl module_inventory\n"
               ".type module_inventory,@function\nmodule_inventory:\n";
        for (unsigned I = 0; I < CodeReferences; ++I)
          Out << "leaq module_owner_safe_dispatch(%rip), %rax\n";
        Out << "xorl %eax,%eax\nretq\n"
               ".size module_inventory,.-module_inventory\n";
      }
      Out << ExtraAssembly;
    }
    const auto Built =
        exec(NEVERD_TEST_CLANG, {"-target", "x86_64-linux-gnu", "-c",
                                 Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    if (!Built.ok())
      return std::nullopt;
    auto Image = loadBinary(Object);
    EXPECT_TRUE(static_cast<bool>(Image));
    if (!Image) {
      llvm::consumeError(Image.takeError());
      return std::nullopt;
    }
    Inputs Result{std::move(*Image), {}};
    std::vector<const char *> Names{"module_owner_safe_dispatch",
                                    "module_owner_mutated_dispatch",
                                    "module_owner_mutated_loop_writer",
                                    "module_owner_unrelated_pointer_induction"};
    if (CodeReferences)
      Names.push_back("module_inventory");
    if (PureAfterCall)
      Names.push_back("module_pure_intrinsic_callee");
    std::set<va_t> Entries;
    for (const char *Name : Names) {
      const Symbol *S = Result.Image.findSymbol(Name);
      EXPECT_NE(S, nullptr) << Name;
      if (!S)
        return std::nullopt;
      Entries.insert(S->Addr);
    }
    Decoder Dec;
    EXPECT_TRUE(Dec.init(Result.Image.Arch));
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    for (const char *Name : Names) {
      const Symbol *S = Result.Image.findSymbol(Name);
      Result.Functions.push_back(
          Builder.build(Result.Image, Dec, S->Addr, Name));
    }
    return Result;
  }

  // Insert a consumer after a genuine loader-backed table materialization.
  // Retain the original table certificate and source occurrence; these tests
  // exercise ordinary-use arbitration, not manufactured relocation evidence.
  static bool insertTableConsumer(Inputs &I, std::vector<LowOp> Uses) {
    LowFunc &F = I.Functions.front();
    if (F.JumpTables.size() != 1)
      return false;
    const auto Source = std::find_if(
        F.RelocatedInstructionAddressOccurrences.begin(),
        F.RelocatedInstructionAddressOccurrences.end(), [&](const auto &O) {
          return O.TargetVA == F.JumpTables.front().BaseAddr;
        });
    if (Source == F.RelocatedInstructionAddressOccurrences.end())
      return false;
    for (LowBlock &B : F.Blocks) {
      for (size_t Index = 0; Index < B.Ops.size(); ++Index) {
        const LowOp &Materialization = B.Ops[Index];
        if (Materialization.Addr != Source->InstructionAddr ||
            Materialization.Seq != Source->OpSeq ||
            Materialization.Output.Size != 8 ||
            (Source->DefinesOutput &&
             Materialization.Output != Source->OutputWitness))
          continue;
        LowOp Input;
        Input.Opcode = NdOp::COPY;
        Input.Output = NdVar::tmp(TmpBase + 0x40000, 8);
        Input.addInput(Materialization.Output);
        Uses.insert(Uses.begin(), Input);
        for (size_t U = 0; U < Uses.size(); ++U) {
          Uses[U].Addr = Materialization.Addr;
          Uses[U].Seq = 1000 + U;
        }
        B.Ops.insert(B.Ops.begin() + Index + 1, Uses.begin(), Uses.end());
        for (auto &Boundary : B.InstructionBoundaries) {
          if (Boundary.FirstOp > Index)
            Boundary.FirstOp += Uses.size();
          else if (Boundary.FirstOp + Boundary.OpCount > Index)
            Boundary.OpCount += Uses.size();
        }
        return true;
      }
    }
    return false;
  }

  static LowOp valueIntrinsic(Intrinsic Id = Intrinsic::Pdep) {
    LowOp Op;
    Op.Opcode = NdOp::INTRINSIC;
    Op.Output = NdVar::tmp(TmpBase + 0x40008, 8);
    Op.addInput(NdVar::cst(static_cast<uint64_t>(Id), 2));
    Op.addInput(NdVar::tmp(TmpBase + 0x40000, 8));
    Op.addInput(NdVar::cst(UINT64_MAX, 8));
    return Op;
  }

  static size_t opCount(const std::vector<LowFunc> &Functions) {
    size_t Count = 0;
    for (const LowFunc &F : Functions)
      for (const LowBlock &B : F.Blocks)
        Count += B.Ops.size();
    return Count;
  }

  static std::set<va_t> requested(const std::vector<LowFunc> &Functions) {
    std::set<va_t> Slots;
    for (const LowFunc &F : Functions)
      for (const JumpTable &JT : F.JumpTables)
        Slots.insert(JT.SuppressibleRelocationSlots.begin(),
                     JT.SuppressibleRelocationSlots.end());
    return Slots;
  }

  static LowFunc ordinaryPadding(size_t Ops) {
    LowFunc F;
    F.Entry = 0x70000000;
    F.Name = "ordinary_padding";
    LowBlock B;
    B.Id = 0;
    B.StartAddr = F.Entry;
    B.EndAddr = F.Entry + Ops;
    // Hand-built LowIR exercises inventory capacity without manufacturing any
    // relocation, address, call-result or table certificate.
    B.Ops.resize(Ops);
    for (LowOp &Op : B.Ops)
      Op.Opcode = NdOp::NOP;
    F.Blocks.push_back(std::move(B));
    return F;
  }

  // The visits every inventory may make, whatever it reads.  Passed as the
  // test budget it gives the transfer account its fixed sixteen times too.
  static constexpr size_t FixedAllowance =
      size_t{limits::kMaxJumpTableEvidenceWork} * limits::kMaxMultiStageRetries;

  // One block that advances the stack pointer and loops to itself: its frame
  // offsets gain one alternative a round until they widen.
  static LowFunc frameWalk(va_t Entry, const BinaryImage &Image) {
    LowFunc F = ordinaryPadding(1);
    F.Entry = Entry;
    LowBlock &B = F.Blocks.front();
    B.StartAddr = Entry;
    B.EndAddr = Entry + 1;
    B.Preds = {0};
    B.Succs = {0};
    LowOp &Advance = B.Ops.front();
    Advance.Opcode = NdOp::INT_ADD;
    Advance.Output = NdVar::reg(getTargetRegInfo(Image.Arch).StackPointer, 8);
    Advance.addInput(Advance.Output);
    Advance.addInput(NdVar::cst(1, 8));
    return F;
  }

  // A register that holds the frame address on the path from the entry and
  // nothing known on the path from a second root, walked round a loop: an
  // imprecise value that may lie outside the frame.
  static LowFunc impreciseFrameWalk(va_t Entry, const BinaryImage &Image) {
    const TargetRegInfo &TRI = getTargetRegInfo(Image.Arch);
    const NdVar Walker = NdVar::reg(TRI.IntReturnReg, 8);
    LowFunc F = ordinaryPadding(0);
    F.Entry = Entry;
    F.Blocks.resize(3);
    for (size_t Index = 0; Index < F.Blocks.size(); ++Index) {
      LowBlock &B = F.Blocks[Index];
      B.Id = static_cast<int>(Index);
      B.StartAddr = Entry + Index * 16;
      B.EndAddr = B.StartAddr + 16;
    }
    LowOp Copy;
    Copy.Opcode = NdOp::COPY;
    Copy.Output = Walker;
    Copy.addInput(NdVar::reg(TRI.StackPointer, 8));
    LowOp Advance;
    Advance.Opcode = NdOp::INT_ADD;
    Advance.Output = Walker;
    Advance.addInput(Walker);
    Advance.addInput(NdVar::cst(8, 8));
    F.Blocks[0].Ops = {Copy};
    F.Blocks[0].Succs = {2};
    F.Blocks[1].Succs = {2};
    F.Blocks[2].Ops = {Advance};
    F.Blocks[2].Preds = {0, 1, 2};
    F.Blocks[2].Succs = {2};
    for (LowBlock &B : F.Blocks)
      for (size_t Index = 0; Index < B.Ops.size(); ++Index) {
        B.Ops[Index].Addr = B.StartAddr + Index;
        B.Ops[Index].Seq = 0;
      }
    F.ModuleAnalysisRoots = {F.Blocks[0].StartAddr, F.Blocks[1].StartAddr};
    return F;
  }

  // The least test budget the arbitration of I completes with.
  static size_t leastCompletingBudget(const Inputs &I) {
    auto completes = [&](size_t Budget) {
      return pipeline_detail::arbitrateModuleJumpTablesForTesting(
                 I.Image, I.Functions, Budget)
          .AnalysisComplete;
    };
    size_t Low = 0, High = FixedAllowance;
    if (!completes(High))
      return SIZE_MAX;
    while (Low < High) {
      const size_t Mid = Low + (High - Low) / 2;
      if (completes(Mid))
        High = Mid;
      else
        Low = Mid + 1;
    }
    return Low;
  }

  // Builds one more function of the fixture's image, as fixture() builds its
  // own.
  static bool appendFunction(Inputs &I, const char *Name) {
    const Symbol *S = I.Image.findSymbol(Name);
    if (!S)
      return false;
    std::set<va_t> Entries{S->Addr};
    for (const LowFunc &F : I.Functions)
      Entries.insert(F.Entry);
    Decoder Dec;
    if (!Dec.init(I.Image.Arch))
      return false;
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    I.Functions.push_back(Builder.build(I.Image, Dec, S->Addr, Name));
    return true;
  }

  // Assembles a module of its own and builds the named functions.
  std::optional<Inputs> assembled(const std::string &Assembly,
                                  const std::vector<const char *> &Names) {
    const auto Source = tmpFile("assembled.s");
    const auto Object = tmpFile("assembled.o");
    {
      std::ofstream Out(Source);
      Out << Assembly;
    }
    const auto Built =
        exec(NEVERD_TEST_CLANG, {"-target", "x86_64-linux-gnu", "-c",
                                 Source.string(), "-o", Object.string()});
    EXPECT_TRUE(Built.ok()) << Built.err;
    if (!Built.ok())
      return std::nullopt;
    auto Image = loadBinary(Object);
    EXPECT_TRUE(static_cast<bool>(Image));
    if (!Image) {
      llvm::consumeError(Image.takeError());
      return std::nullopt;
    }
    Inputs Result{std::move(*Image), {}};
    for (const char *Name : Names)
      if (!appendFunction(Result, Name)) {
        ADD_FAILURE() << Name;
        return std::nullopt;
      }
    return Result;
  }

  static void expectAbandoned(const Inputs &I,
                              std::optional<size_t> Budget = std::nullopt) {
    const auto Slots = requested(I.Functions);
    ASSERT_FALSE(Slots.empty());
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I.Image, I.Functions, Budget);
    EXPECT_FALSE(Result.AnalysisComplete);
    EXPECT_EQ(Result.ProtectedRelocationSlots, Slots);
    for (const LowFunc &F : I.Functions)
      for (const JumpTable &JT : F.JumpTables)
        EXPECT_EQ(Result.UnsafeBranches.count(JT.InsnAddr), 1u);
  }
};

TEST_F(ModuleJumpTableBudget,
       PureIntrinsicAfterCallDoesNotDemandClobberedLanes) {
  // RCX/RDX are unknown after CALL. Resolving them merely because unused PDEP
  // reads them used to abandon the entire table-consumer completeness proof.
  auto I = fixture(0, true);
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  const auto Slots = requested({I->Functions.front()});
  ASSERT_FALSE(Slots.empty());
  const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Result.AnalysisComplete);
  for (va_t Slot : Slots)
    EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot), 0u);
}

TEST(ModuleIntrinsicEffects, ExplicitValueContractsValidateCompleteShapes) {
  const auto Unary = [](Intrinsic Id, uint16_t Size) {
    LowOp Op;
    Op.Opcode = NdOp::INTRINSIC;
    Op.Output = NdVar::tmp(TmpBase + 8, Size);
    Op.addInput(NdVar::cst(static_cast<uint64_t>(Id), 2));
    Op.addInput(NdVar::tmp(TmpBase, Size));
    return Op;
  };
  for (Intrinsic Id : {Intrinsic::ArmRbit, Intrinsic::A64_Rbit}) {
    LowOp Op = Unary(Id, 4);
    EXPECT_TRUE(lowIntrinsicHasOnlyValueEffects(Op));
    Op.Inputs[1].Size = 2;
    EXPECT_FALSE(lowIntrinsicHasOnlyValueEffects(Op));
  }
  for (uint16_t Size : {uint16_t{1}, uint16_t{4}, uint16_t{8}})
    EXPECT_TRUE(
        lowIntrinsicHasOnlyValueEffects(Unary(Intrinsic::A64_Rbit, Size)));
  LowOp Fxam = Unary(Intrinsic::X87Fxam, 10);
  Fxam.Output = NdVar::tmp(TmpBase + 16, 2);
  Fxam.addInput(Fxam.Output);
  EXPECT_TRUE(lowIntrinsicHasOnlyValueEffects(Fxam));
  Fxam.Inputs[1].Size = 8;
  EXPECT_FALSE(lowIntrinsicHasOnlyValueEffects(Fxam));
  EXPECT_FALSE(lowIntrinsicHasOnlyValueEffects(Unary(Intrinsic::Ldg, 8)));
}

TEST_F(ModuleJumpTableBudget, PureIntrinsicDoesNotEscapeItsUnusedInput) {
  for (Intrinsic Id : {Intrinsic::Pdep, Intrinsic::Pext}) {
    auto I = fixture();
    ASSERT_TRUE(I);
    const auto Slots = requested({I->Functions.front()});
    ASSERT_FALSE(Slots.empty());
    // RDX is an ABI argument register but is unrelated to the switch index.
    // A pure intrinsic must neither publish it nor erase its reaching value.
    LowOp Argument;
    Argument.Opcode = NdOp::COPY;
    Argument.Output =
        NdVar::reg(getTargetRegInfo(I->Image.Arch).IntParamRegs[2], 8);
    Argument.addInput(NdVar::tmp(TmpBase + 0x40000, 8));
    ASSERT_TRUE(insertTableConsumer(*I, {Argument, valueIntrinsic(Id)}));
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions);
    ASSERT_TRUE(Result.AnalysisComplete);
    for (va_t Slot : Slots)
      EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot), 0u);
  }
}

TEST_F(ModuleJumpTableBudget, PureIntrinsicResultKeepsLaterEscapeEvidence) {
  for (unsigned UseKind : {0u, 1u, 2u}) {
    SCOPED_TRACE(UseKind);
    auto I = fixture();
    ASSERT_TRUE(I);
    const auto Slots = requested({I->Functions.front()});
    ASSERT_FALSE(Slots.empty());
    LowOp Transform = valueIntrinsic();
    std::vector<LowOp> Uses{Transform};
    if (UseKind == 1) {
      LowOp Argument;
      Argument.Opcode = NdOp::COPY;
      Argument.Output =
          NdVar::reg(getTargetRegInfo(I->Image.Arch).IntParamRegs[2], 8);
      Argument.addInput(Transform.Output);
      Uses.push_back(Argument);
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.addInput(NdVar::codeAddress(I->Functions.back().Entry, 8));
      Uses.push_back(Call);
    } else {
      LowOp Store;
      Store.Opcode = NdOp::STORE;
      Store.addInput(
          NdVar::reg(getTargetRegInfo(I->Image.Arch).IntParamRegs[3], 8));
      // The second form checks that a pure operation is not a call barrier
      // which destroys the original address held in an instruction temporary.
      Store.addInput(UseKind == 0 ? Transform.Output : Transform.Inputs[1]);
      Uses.push_back(Store);
    }
    ASSERT_TRUE(insertTableConsumer(*I, std::move(Uses)));
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions);
    ASSERT_TRUE(Result.AnalysisComplete);
    for (va_t Slot : Slots)
      EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot), 1u);
  }
}

TEST_F(ModuleJumpTableBudget,
       EffectfulAndUnknownIntrinsicsRetainTheirOperands) {
  for (unsigned Mutation = 0; Mutation != 8; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto I = fixture();
    ASSERT_TRUE(I);
    const auto Slots = requested({I->Functions.front()});
    ASSERT_FALSE(Slots.empty());
    LowOp Op = valueIntrinsic();
    if (Mutation == 0) {
      Op.Inputs[0].Offset = static_cast<uint64_t>(Intrinsic::Clflush);
      Op.Output = {};
      Op.NumInputs = 2;
    } else if (Mutation == 1) {
      Op.Inputs[0].Offset = static_cast<uint64_t>(Intrinsic::MaskedLoadD);
      Op.Output.Size = 16;
      Op.Inputs[2] = NdVar::tmp(TmpBase + 0x50000, 16);
    } else if (Mutation == 2)
      Op.Inputs[0].Offset = static_cast<uint64_t>(Intrinsic::_Count);
    else if (Mutation == 3)
      Op.Inputs[0].Offset += UINT64_C(1) << 32;
    else if (Mutation == 4)
      Op.Inputs[0].Size = 8;
    else if (Mutation == 5)
      Op.Output.Size = 2;
    else if (Mutation == 6)
      Op.Inputs[2].Size = 4;
    else
      Op.Inputs[0] = NdVar::tmp(TmpBase + 0x50000, 2);
    // Only the explicit TEMP operand carries the table address: the test may
    // not pass merely because an unrelated ABI argument still holds its root.
    ASSERT_TRUE(insertTableConsumer(*I, {Op}));
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions);
    ASSERT_TRUE(Result.AnalysisComplete);
    for (va_t Slot : Slots)
      EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot), 1u);
  }
}

TEST_F(ModuleJumpTableBudget, ModuleSizeAloneDoesNotAbandonTheInventory) {
  auto I = fixture();
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  const auto Baseline = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Baseline.AnalysisComplete);
  const auto SafeSlots =
      I->Functions.front().JumpTables.front().SuppressibleRelocationSlots;
  ASSERT_FALSE(SafeSlots.empty());
  for (va_t Slot : SafeSlots)
    ASSERT_EQ(Baseline.ProtectedRelocationSlots.count(Slot), 0u);
  const size_t BaseOps = opCount(I->Functions);
  // Padding spends no retained evidence, and its size is no reason to give
  // up: the allowance for repeated work grows with the code read.
  for (size_t Total : {size_t{65537}, limits::kMaxSSAFunctionOps - 1,
                       limits::kMaxSSAFunctionOps,
                       limits::kMaxSSAFunctionOps + 1, size_t{1000000}}) {
    SCOPED_TRACE(Total);
    I->Functions.push_back(ordinaryPadding(Total - BaseOps));
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Reverse);
      if (Reverse)
        std::reverse(I->Functions.begin(), I->Functions.end());
      const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
          I->Image, I->Functions);
      EXPECT_TRUE(Result.AnalysisComplete);
      EXPECT_EQ(Result.ProtectedRelocationSlots,
                Baseline.ProtectedRelocationSlots);
      EXPECT_EQ(Result.UnsafeBranches, Baseline.UnsafeBranches);
      if (Reverse)
        std::reverse(I->Functions.begin(), I->Functions.end());
    }
    I->Functions.pop_back();
  }
}

TEST_F(ModuleJumpTableBudget, UnrelatedCodeOccurrencesUseTheScanAccount) {
  auto I = fixture(1100);
  ASSERT_TRUE(I);
  ASSERT_GE(I->Functions.back().RelocatedInstructionAddressOccurrences.size(),
            1100u);
  const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Result.AnalysisComplete);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  const auto Slots =
      I->Functions.front().JumpTables.front().SuppressibleRelocationSlots;
  ASSERT_FALSE(Slots.empty());
  for (va_t Slot : Slots)
    EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot), 0u);
}

TEST_F(ModuleJumpTableBudget, UnrelatedAbsoluteFieldsUseTheScanAccount) {
  const std::string Inventory =
      "\n.section .text.unexplored_inventory,\"ax\",@progbits\n"
      ".rept 12000\n"
      "movabsq $.Lmodule_owner_unrelated_data+8, %rax\n"
      "movabsq $module_owner_safe_dispatch, %rax\n"
      ".endr\n";
  for (bool ExposesTable : {false, true}) {
    SCOPED_TRACE(ExposesTable);
    auto I = fixture(
        0, false,
        Inventory +
            (ExposesTable ? "movabsq $.Lmodule_owner_safe_table, %rax\n" : ""));
    ASSERT_TRUE(I);
    ASSERT_GE(I->Image.DataAddressRelocOperands.size(), 12000u);
    ASSERT_GE(I->Image.CodeAddressRelocOperands.size(), 12000u);
    ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
    const auto &Table = I->Functions.front().JumpTables.front();
    const auto Slots = Table.SuppressibleRelocationSlots;
    ASSERT_FALSE(Slots.empty());
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Reverse);
      if (Reverse)
        std::reverse(I->Functions.begin(), I->Functions.end());
      const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
          I->Image, I->Functions);
      ASSERT_TRUE(Result.AnalysisComplete);
      for (va_t Slot : Slots)
        EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot),
                  ExposesTable ? 1u : 0u);
      if (Reverse)
        std::reverse(I->Functions.begin(), I->Functions.end());
    }
  }
}

TEST_F(ModuleJumpTableBudget, LargeRelevantPointerAndFieldScansRemainBounded) {
  for (bool Pointers : {false, true}) {
    SCOPED_TRACE(Pointers);
    auto I = fixture(
        0, false,
        Pointers ? "\n.section .data.unexplored_inventory,\"aw\",@progbits\n"
                   ".rept 65537\n.quad .Lmodule_owner_safe_table\n.endr\n"
                 : "\n.section .text.unexplored_inventory,\"ax\",@progbits\n"
                   ".rept 65537\n"
                   "movabsq $.Lmodule_owner_unrelated_data+8, %rax\n.endr\n");
    ASSERT_TRUE(I);
    expectAbandoned(*I);
  }
}

TEST_F(ModuleJumpTableBudget, DisjointOwnerGapsDoNotSpendSourceScanWork) {
  // These addresses lie between two complete physical table envelopes, in
  // the same section. A single module-wide min/max envelope cannot reject
  // them and used to exhaust the scan account before reaching a real use.
  const std::string Inventory =
      "\n.section .text.unexplored_inventory,\"ax\",@progbits\n"
      ".rept 15000\n"
      "movabsq $.Lmodule_owner_safe_table+17, %rax\n"
      "movabsq $.Lmodule_owner_safe_table+23, %rax\n"
      ".endr\n";
  for (int ExposedOffset : {-1, 8, 16}) {
    SCOPED_TRACE(ExposedOffset);
    auto I = fixture(1000, false,
                     Inventory + (ExposedOffset < 0
                                      ? ""
                                      : "movabsq $.Lmodule_owner_safe_table+" +
                                            std::to_string(ExposedOffset) +
                                            ", %rax\n"));
    ASSERT_TRUE(I);
    ASSERT_GE(I->Image.DataAddressRelocOperands.size(), 30000u);
    ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
    ASSERT_EQ(I->Functions[1].JumpTables.size(), 1u);
    const auto &Table = I->Functions.front().JumpTables.front();
    va_t End = Table.BaseAddr;
    for (const auto &Range : Table.StorageRanges) {
      ASSERT_TRUE(Range.storageEnd());
      End = std::max(End, *Range.storageEnd());
    }
    ASSERT_EQ(End, Table.BaseAddr + 16);
    ASSERT_EQ(I->Functions[1].JumpTables.front().BaseAddr, Table.BaseAddr + 24);
    const auto Slots = Table.SuppressibleRelocationSlots;
    ASSERT_FALSE(Slots.empty());
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Reverse);
      if (Reverse)
        std::reverse(I->Functions.begin(), I->Functions.end());
      const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
          I->Image, I->Functions);
      ASSERT_TRUE(Result.AnalysisComplete);
      for (va_t Slot : Slots)
        EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot),
                  ExposedOffset >= 0 ? 1u : 0u);
      if (Reverse)
        std::reverse(I->Functions.begin(), I->Functions.end());
    }
  }
}

TEST_F(ModuleJumpTableBudget, UnrelatedDataPointersDoNotRetainEvidence) {
  // Cover both the direct walk and an inventory larger than its scan budget.
  for (unsigned Count : {5000u, 65537u}) {
    SCOPED_TRACE(Count);
    const std::string Inventory =
        "\n.section .data.unexplored_inventory,\"aw\",@progbits\n"
        ".rept " +
        std::to_string(Count) +
        "\n"
        ".quad .Lmodule_owner_unrelated_data+8\n"
        ".endr\n";
    for (bool ExposesTable : {false, true}) {
      SCOPED_TRACE(ExposesTable);
      auto I = fixture(0, false,
                       Inventory + (ExposesTable
                                        ? ".quad .Lmodule_owner_safe_table\n"
                                        : ""));
      ASSERT_TRUE(I);
      ASSERT_GE(I->Image.DataPtrRelocSlots.size(), Count);
      ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
      const auto &Table = I->Functions.front().JumpTables.front();
      const auto Branch = Table.InsnAddr;
      const auto Slots = Table.SuppressibleRelocationSlots;
      ASSERT_FALSE(Slots.empty());
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(Reverse);
        if (Reverse)
          std::reverse(I->Functions.begin(), I->Functions.end());
        const auto Result =
            pipeline_detail::arbitrateModuleJumpTablesForTesting(I->Image,
                                                                 I->Functions);
        ASSERT_TRUE(Result.AnalysisComplete);
        for (va_t Slot : Slots)
          EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot),
                    ExposesTable ? 1u : 0u);
        EXPECT_EQ(Result.UnsafeBranches.count(Branch), ExposesTable ? 1u : 0u);
        if (Reverse)
          std::reverse(I->Functions.begin(), I->Functions.end());
      }
      // Even an unrelated inventory must be read completely. A malformed last
      // field cannot be discarded merely because earlier pointers were
      // disjoint.
      I->Image.DataPtrRelocSlots.insert(InvalidVA - 8);
      expectAbandoned(*I);
    }
  }
}

TEST_F(ModuleJumpTableBudget, CountedZeroStoresRetainOnlyTheCoveredBytes) {
  constexpr va_t Code = 0x10000, First = 0x21000, End = 0x22000;
  // The pointer, end and counter need not be ABI argument registers. Use
  // two pairs per iteration, and place distinct owners in the same segment.
  const std::vector<uint32_t> Words{
      0xb000008a, // adrp x10, 0x21000
      0xd000008b, // adrp x11, 0x22000
      0xcb0a016e, // sub x14, x11, x10
      0xa8817d5f, // stp xzr, xzr, [x10], #16
      0xa8817d5f, // stp xzr, xzr, [x10], #16
      0xf10081ce, // subs x14, x14, #32
      0x54ffffa1, // b.ne .-12
      0xd65f03c0  // ret
  };
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = Code;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Img.AArch64LinuxKernel = Kernel;
  Img.addSegment("data", First - 0x1000, 0x12000,
                 SegmentFlags::Readable | SegmentFlags::Writable)
      .Data.resize(0x12000);
  auto &Text =
      Img.addSegment("text", Code, Words.size() * 4,
                     SegmentFlags::Readable | SegmentFlags::Executable);
  Text.FileSz = Text.Size;
  Text.Data.resize(Text.Size);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img.Arch));
  auto Lift = [&](const std::vector<uint32_t> &Source) {
    for (size_t I = 0; I < Source.size(); ++I)
      writeLE<uint32_t>(&Text.Data[4 * I], Source[I]);
    CFGBuilder Builder;
    return Builder.build(Img, Dec, Code, "clear");
  };
  auto Unsafe = [&](const LowFunc &F, va_t Slot) {
    auto Owner = ordinaryPadding(1);
    auto &T = Owner.JumpTables.emplace_back();
    T.InsnAddr = Owner.Entry;
    T.StorageRanges.push_back({Slot, 4, 4, 1});
    auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {Owner, F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(Owner.Entry);
  };
  LowFunc F = Lift(Words);
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  ASSERT_EQ(F.Blocks.size(), 3u);
  EXPECT_FALSE(Unsafe(F, First - 8));
  EXPECT_TRUE(Unsafe(F, First));
  EXPECT_TRUE(Unsafe(F, End - 4)); // last lane of the last iteration
  EXPECT_FALSE(Unsafe(F, End));

  // The final recording pass charges image queries as well as operations.
  // Exhaustion is not a failed pattern match: otherwise a late parallel
  // worker could skip a charge already paid by an earlier one.
  auto Owner = ordinaryPadding(1);
  auto &Table = Owner.JumpTables.emplace_back();
  Table.InsnAddr = Owner.Entry;
  Table.StorageRanges.push_back({End, 4, 4, 1});
  Img.Sections.resize(4096);
  const auto Small = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      Img, {Owner, F}, 1024);
  EXPECT_FALSE(Small.AnalysisComplete);
  EXPECT_TRUE(Small.UnsafeBranches.contains(Owner.Entry));
  EXPECT_FALSE(Unsafe(F, End));
  Img.Sections.clear();

  Img.BytePatchRanges.emplace_back(Code + 4, 1);
  EXPECT_TRUE(Unsafe(F, End));
  Img.BytePatchRanges.clear();
  Kernel->AlternativeSites.emplace_back(Code + 16, Code + 20);
  EXPECT_TRUE(Unsafe(F, End));
  Kernel->AlternativeSites.clear();
  // Transfers from another function can bypass part of the preheader
  // without being a predecessor in this entry's CFG.
  Kernel->JumpLabels.push_back({Code - 8, Code + 4, 0, 0, true});
  EXPECT_TRUE(Unsafe(F, End));
  Kernel->JumpLabels.clear();
  Kernel->ReplacementTransfers.push_back({Code - 8, Code - 4, Code + 8, false});
  EXPECT_TRUE(Unsafe(F, End));
  Kernel->ReplacementTransfers.clear();
  Kernel->Alternatives.push_back({Code - 8, Code - 4, Code + 8, 0, 1, 4});
  EXPECT_TRUE(Unsafe(F, End));
  Kernel->Alternatives.clear();
  Kernel->ExceptionSites.push_back(
      {Code - 4, Code + 12, Code - 16, AArch64LinuxExceptionSite::Legacy});
  EXPECT_TRUE(Unsafe(F, End));
  Kernel->ExceptionSites.front().Fixup = Code;
  EXPECT_FALSE(Unsafe(F, End));
  Kernel->ExceptionSites.clear();
  Img.DataInCode.insert(Code + 5);
  EXPECT_TRUE(Unsafe(F, End));
  Img.DataInCode.clear();
  F.ModuleAnalysisRoots.insert(Code);
  F.ModuleAnalysisRoots.insert(Code + 12);
  EXPECT_TRUE(Unsafe(F, End));
  F.ModuleAnalysisRoots.erase(Code + 12);
  Img.addSymbol("second", Code + 4, 4, true);
  EXPECT_TRUE(Unsafe(F, End));
  Img.Symbols.pop_back();
  EXPECT_FALSE(Unsafe(F, End));

  auto Reject = [&](unsigned I, uint32_t Word) {
    auto Bad = Words;
    Bad[I] = Word;
    SCOPED_TRACE(Word);
    EXPECT_TRUE(Unsafe(Lift(Bad), First - 8));
  };
  Reject(1, 0xb000008b); // zero length: B.NE would underflow
  Reject(1, 0xb000010b); // 65536 bytes cannot fit in ModuleAddressUse
  Reject(1, 0x1009002b); // ADR to a non-multiple of the stride
  Reject(2, 0xcb0a016d); // count defined in another register
  Reject(4, 0xa881795f); // one source is not XZR
  Reject(4, 0xa8827d5f); // skips sixteen bytes
  Reject(5, 0xf10101ce); // decrements by 64, advances by 32
  Reject(6, 0x54ffffa0); // B.EQ instead of B.NE
}

TEST_F(ModuleJumpTableBudget, OmittedWritersCanChangeEmbeddedKernelOffsets) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Img.AArch64LinuxKernel = Kernel;
  constexpr va_t Table = 0x1100;
  Img.addSegment("Image", Table - 16, 32,
                 SegmentFlags::Readable | SegmentFlags::Executable);
  auto F = ordinaryPadding(1);
  auto &JT = F.JumpTables.emplace_back();
  JT.InsnAddr = F.Entry;
  JT.IsRelative = true;
  JT.HasBaseAddr = true;
  JT.BaseAddr = Table;
  JT.StorageRanges.push_back({Table, 1, 1, 4});
  auto Unsafe = [&] {
    const auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(F.Entry);
  };

  // The data object can start before the table. Neither neighbouring
  // data nor a read-only mapping makes this dispatch mutable.
  Kernel->EmbeddedData.emplace_back(Table - 4, 4);
  EXPECT_FALSE(Unsafe());
  Kernel->EmbeddedData.front().second = 8;
  EXPECT_TRUE(Unsafe());
  Img.Format = BinaryFormat::ELF;
  EXPECT_FALSE(Unsafe());
  Img.DataInCode.insert(Table - 4);
  EXPECT_TRUE(Unsafe());
}

TEST_F(ModuleJumpTableBudget, TraceSystemPointerMustNameTheAdjacentObject) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  constexpr va_t Table = 0x1000, String = Table + 16, Class = 0x1040;
  constexpr va_t Probe = 0x2000, Thunk = Probe + 8;
  Img.addSegment("text", Probe, 16,
                 SegmentFlags::Readable | SegmentFlags::Executable);
  auto &Data = Img.addSegment("data", Table, 128,
                              SegmentFlags::Readable | SegmentFlags::Writable)
                   .Data;
  Data.resize(128);
  Data[String - Table] = 'x';
  writeLE<uint64_t>(&Data[Class - Table], String);
  writeLE<uint64_t>(&Data[Class + 8 - Table], Probe);
  Img.addSymbol("str__x__trace_system_name", String, 2);
  Img.addSymbol("event_class_sample", Class, 64);
  Img.addSymbol("trace_event_raw_event_sample", Probe, 4, true);
  Img.DataPtrRelocSlots.insert(Class);
  Img.CodePtrRelocSlots.insert(Class + 8);
  auto F = ordinaryPadding(1);
  auto &JT = F.JumpTables.emplace_back();
  JT.InsnAddr = F.Entry;
  JT.StorageRanges.push_back({Table, 4, 4, 4});
  auto Unsafe = [&] {
    const auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(F.Entry);
  };
  EXPECT_FALSE(Unsafe());
  // Signed relative tables can describe each physical byte range separately.
  JT.StorageRanges.clear();
  for (va_t Slot = Table; Slot < String; Slot += 4)
    JT.StorageRanges.push_back({Slot, 4, 4, 1});
  EXPECT_FALSE(Unsafe());
  JT.StorageRanges.push_back({String, 4, 4, 1});
  EXPECT_TRUE(Unsafe());
  JT.StorageRanges.clear();
  JT.StorageRanges.push_back({Table, 4, 4, 4});
  Img.Symbols.back().Name = "trace_event_raw_event_other";
  EXPECT_TRUE(Unsafe());
  Img.Symbols.back().Name = "trace_event_raw_event_sample";
  Data[String - Table] = 'y';
  EXPECT_TRUE(Unsafe());
  Data[String - Table] = 'x';
  JT.StorageRanges.front().PhysicalSlotCount = 5;
  EXPECT_TRUE(Unsafe());
  JT.StorageRanges.front().PhysicalSlotCount = 4;
  // CFI takes the address of BTI c; B probe. Require both the real
  // callee and its exact LTO alias, not just the .cfi_jt spelling.
  auto &Text = Img.Segments.front();
  Text.FileSz = 16;
  Text.Data.resize(16);
  writeLE<uint32_t>(&Text.Data[8], 0xd503245f);  // bti c
  writeLE<uint32_t>(&Text.Data[12], 0x17fffffd); // b probe
  writeLE<uint64_t>(&Data[Class + 8 - Table], Thunk);
  const std::string Local =
      "trace_event_raw_event_sample.0123456789abcdef0123456789abcdef";
  Img.addSymbol("__cfi_jt_start", Thunk);
  Img.addSymbol("__cfi_jt_end", Thunk + 8);
  Img.addSymbol(Local + ".cfi_jt", Thunk, 8, true);
  EXPECT_TRUE(Unsafe());
  Img.addSymbol(Local, Probe, 4, true);
  EXPECT_FALSE(Unsafe());
  writeLE<uint32_t>(&Text.Data[12], 0x17fffffe); // wrong target
  EXPECT_TRUE(Unsafe());
  writeLE<uint32_t>(&Text.Data[12], 0x97fffffd); // bl probe
  EXPECT_TRUE(Unsafe());
  writeLE<uint32_t>(&Text.Data[12], 0x17fffffd);
  Img.Symbols.back().Name.back() = '0'; // conflicting LTO identity
  EXPECT_TRUE(Unsafe());
  Img.Symbols.back().Name = Local;
  // Some older Clang builds retain only the two $hash symbols. Dotted
  // aliases still need the plain name; mixed or conflicting hashes fail.
  Img.Symbols[2].Name = "unrelated";
  EXPECT_TRUE(Unsafe());
  const std::string Legacy =
      "trace_event_raw_event_sample$0123456789abcdef0123456789abcdef";
  Img.Symbols.back().Name = Legacy;
  EXPECT_TRUE(Unsafe());
  Img.Symbols[Img.Symbols.size() - 2].Name = Legacy + ".cfi_jt";
  EXPECT_FALSE(Unsafe());
  Img.Symbols.back().Name.back() = '0';
  EXPECT_TRUE(Unsafe());
  Img.Symbols[2].Name = "trace_event_raw_event_sample";
  Img.Symbols[Img.Symbols.size() - 2].Name = Local + ".cfi_jt";
  Img.Symbols.back().Name = Local;
  Img.addSymbol("trace_event_raw_event_other", Probe, 4, true);
  EXPECT_TRUE(Unsafe());
  Img.Symbols.pop_back();
  EXPECT_FALSE(Unsafe());
  auto Metadata = std::make_shared<AArch64LinuxKernelMetadata>();
  Metadata->JumpLabels.push_back({Thunk + 4, Probe + 4, 0, 0, true});
  Img.AArch64LinuxKernel = Metadata;
  EXPECT_TRUE(Unsafe());
  Metadata->JumpLabels.clear();
  // Non-control replacements and opaque callbacks remain physical
  // patch sites even if neither contributes a decoded alternative.
  Metadata->AlternativeSites.emplace_back(Thunk + 4, Thunk + 8);
  EXPECT_TRUE(Unsafe());
  Metadata->AlternativeSites.front() = {Thunk - 4, Thunk};
  EXPECT_FALSE(Unsafe());
  Metadata->AlternativeSites.clear();
  auto &Alt = Metadata->Alternatives.emplace_back();
  Alt.Site = Thunk - 4;
  Alt.Size = 8;
  EXPECT_TRUE(Unsafe());
  Alt.Size = 4;
  EXPECT_FALSE(Unsafe());
  // An independent pointer with the very same bits is still unclassified.
  writeLE<uint64_t>(&Data[Class + 16 - Table], String);
  Img.DataPtrRelocSlots.insert(Class + 16);
  EXPECT_TRUE(Unsafe());
}

TEST_F(ModuleJumpTableBudget, TraceEvalMapRequiresTheLinkedEnumAndClass) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  constexpr va_t Table = 0x1000, System = Table + 16, Enum = Table + 24;
  constexpr va_t Class = Table + 32, Map = Table + 104, Slot = Table + 128;
  constexpr va_t Probe = 0x2000;
  Img.addSegment("text", Probe, 4,
                 SegmentFlags::Readable | SegmentFlags::Executable);
  auto &Data = Img.addSegment("data", Table, 160,
                              SegmentFlags::Readable | SegmentFlags::Writable)
                   .Data;
  Data.resize(160);
  Data[System - Table] = 'x';
  Data[Enum - Table] = 'A';
  auto Pointer = [&](va_t Field, va_t Target) {
    writeLE<uint64_t>(&Data[Field - Table], Target);
    Img.DataPtrRelocSlots.insert(Field);
  };
  Img.addSymbol("str__x__trace_system_name", System, 2);
  Img.addSymbol("event_class_sample", Class, 72);
  Img.addSymbol("trace_event_raw_event_sample", Probe, 4, true);
  Pointer(Class, System);
  writeLE<uint64_t>(&Data[Class + 8 - Table], Probe);
  Img.CodePtrRelocSlots.insert(Class + 8);
  Img.addSymbol("__TRACE_SYSTEM_A", Map, 24);
  Pointer(Map, System);
  Pointer(Map + 8, Enum);
  Img.addSymbol("TRACE_SYSTEM_A", Slot, 8);
  Pointer(Slot, Map);
  auto F = ordinaryPadding(1);
  auto &JT = F.JumpTables.emplace_back();
  JT.InsnAddr = F.Entry;
  JT.StorageRanges.push_back({Table, 4, 4, 4});
  auto Unsafe = [&] {
    const auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(F.Entry);
  };
  EXPECT_TRUE(Unsafe());
  Img.addSymbol("__start_ftrace_eval_maps", Slot);
  Img.addSymbol("__stop_ftrace_eval_maps", Slot + 8);
  EXPECT_FALSE(Unsafe());
  Img.Symbols.back().Addr = Slot;
  EXPECT_TRUE(Unsafe());
  Img.Symbols.back().Addr = Slot + 8;
  Img.DataPtrRelocSlots.erase(Slot);
  EXPECT_TRUE(Unsafe());
  Img.DataPtrRelocSlots.insert(Slot);
  Img.DataPtrRelocSlots.erase(Map + 8);
  EXPECT_TRUE(Unsafe());
  Img.DataPtrRelocSlots.insert(Map + 8);
  Data[Enum - Table] = 'B';
  EXPECT_TRUE(Unsafe());
  Data[Enum - Table] = 'A';
  Img.Symbols[3].Name = "__TRACE_SYSTEM_B";
  EXPECT_TRUE(Unsafe());
  Img.Symbols[3].Name = "__TRACE_SYSTEM_A";
  // The linker array uses the token, not the expanded sizeof expression.
  // An adjacent numeric slot or a malformed spelling must still veto.
  constexpr va_t Expr = Table + 136;
  Img.Symbols[3].Name = "__TRACE_SYSTEM___u32";
  Img.Symbols[4].Name = "TRACE_SYSTEM___u32";
  Pointer(Map + 8, Expr);
  constexpr char SizeOf[] = "sizeof(__u32)";
  std::copy_n(SizeOf, sizeof(SizeOf), &Data[Expr - Table]);
  writeLE<uint64_t>(&Data[Map + 16 - Table], 4);
  EXPECT_FALSE(Unsafe());
  writeLE<uint64_t>(&Data[Map + 16 - Table], 8);
  EXPECT_TRUE(Unsafe());
  writeLE<uint64_t>(&Data[Map + 16 - Table], 4);
  for (size_t I :
       {size_t{0}, size_t{9}, sizeof(SizeOf) - 2, sizeof(SizeOf) - 1}) {
    Data[Expr + I - Table] ^= 1;
    EXPECT_TRUE(Unsafe()) << I;
    Data[Expr + I - Table] ^= 1;
  }
  Img.DataPtrRelocSlots.erase(Map + 8);
  EXPECT_TRUE(Unsafe());
  Pointer(Map + 8, Enum);
  Img.Symbols[3].Name = "__TRACE_SYSTEM_A";
  Img.Symbols[4].Name = "TRACE_SYSTEM_A";
  EXPECT_FALSE(Unsafe());
  // A missing class is not a second proof. Suppress its own pointer
  // so this negative case can only fail because of the map.
  Img.DataPtrRelocSlots.erase(Class);
  EXPECT_TRUE(Unsafe());
  Img.DataPtrRelocSlots.insert(Class);
  EXPECT_FALSE(Unsafe());
  Img.addSymbol("TRACE_SYSTEM_B", Slot, 8);
  EXPECT_TRUE(Unsafe());
  Img.Symbols.pop_back();
  // A hyphenated system can be spelled with '_' in its C identifier,
  // but only when the event group and exact separator agree.
  Img.Symbols[0].Name = "str__x_y__trace_system_name";
  Img.Symbols[0].Size = 4;
  Data[System + 1 - Table] = '-';
  Data[System + 2 - Table] = 'y';
  EXPECT_TRUE(Unsafe());
  Img.Symbols[1].Name = "event_class_x_sample";
  Img.Symbols[2].Name = "trace_event_raw_event_x_sample";
  EXPECT_FALSE(Unsafe());
  Data[System + 1 - Table] = 'y';
  Data[System + 2 - Table] = '-';
  EXPECT_TRUE(Unsafe());
  Data[System + 1 - Table] = '-';
  Data[System + 2 - Table] = 'y';
  Img.addSymbol("str__x_z__trace_system_name", System, 4);
  EXPECT_TRUE(Unsafe());
  Img.Symbols.pop_back();
  Img.addSymbol("str__x_y__trace_system_name", Table + 144, 4);
  EXPECT_TRUE(Unsafe());
  // Even an address already disqualified by another label participates
  // in the uniqueness check, regardless of ELF symbol order.
  Img.addSymbol("str__x_z__trace_system_name", Table + 144, 4);
  std::iter_swap(Img.Symbols.end() - 1, Img.Symbols.end() - 2);
  EXPECT_TRUE(Unsafe());
  Img.Symbols.pop_back();
  Img.Symbols.pop_back();
  EXPECT_FALSE(Unsafe());
  Pointer(Slot + 8, System);
  EXPECT_TRUE(Unsafe());
}

TEST_F(ModuleJumpTableBudget, MergedTraceFieldRequiresMatchingEventClass) {
  for (unsigned ClassSize : {64u, 72u}) {
    SCOPED_TRACE(ClassSize);
    BinaryImage Img;
    Img.Arch = Arch::AArch64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::ELF;
    Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
    constexpr va_t Table = 0x1000, System = Table + 16, Type = Table + 32;
    constexpr va_t Class = Table + 64, Array = Table + 144, Probe = 0x2000;
    Img.addSegment("text", Probe, 4,
                   SegmentFlags::Readable | SegmentFlags::Executable);
    auto &Data = Img.addSegment("data", Table, 256,
                                SegmentFlags::Readable | SegmentFlags::Writable)
                     .Data;
    Data.resize(256);
    Data[System - Table] = 'x';
    Data[Type - Table] = 'u';
    auto Pointer = [&](va_t Slot, va_t Address) {
      writeLE<uint64_t>(&Data[Slot - Table], Address);
      Img.DataPtrRelocSlots.insert(Slot);
    };
    // No system-string symbol remains after literal merging.
    Img.addSymbol("event_class_x_read", Class, ClassSize);
    Img.addSymbol("trace_event_raw_event_x_read", Probe, 4, true);
    Img.addSymbol("trace_event_fields_x_read", Array, 80);
    Pointer(Class, System);
    writeLE<uint64_t>(&Data[Class + 8 - Table], Probe);
    Img.CodePtrRelocSlots.insert(Class + 8);
    Pointer(Class + ClassSize - 40, Array);
    const auto Head = Class + ClassSize - 24;
    Pointer(Head, Head);
    Pointer(Head + 8, Head);
    Pointer(Array, Type);
    Pointer(Array + 8, System);
    writeLE<uint32_t>(&Data[Array + 16 - Table], 4);
    writeLE<uint32_t>(&Data[Array + 20 - Table], 4);
    auto F = ordinaryPadding(1);
    auto &JT = F.JumpTables.emplace_back();
    JT.InsnAddr = F.Entry;
    JT.StorageRanges.push_back({Table, 4, 4, 4});
    auto Unsafe = [&] {
      const auto R =
          pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {F});
      EXPECT_TRUE(R.AnalysisComplete);
      return R.UnsafeBranches.contains(F.Entry);
    };
    EXPECT_FALSE(Unsafe());
    for (va_t Link : {Head, Head + 8}) {
      Img.DataPtrRelocSlots.erase(Link);
      EXPECT_TRUE(Unsafe());
      Img.DataPtrRelocSlots.insert(Link);
    }
    Img.addSymbol("str__y__trace_system_name", System, 2);
    EXPECT_TRUE(Unsafe());
    Img.Symbols.pop_back();
    Img.Symbols.back().Name = "trace_event_fields_x_other";
    EXPECT_TRUE(Unsafe());
    Img.Symbols.back().Name = "trace_event_fields_x_read";
    Img.addSymbol("trace_event_fields_x_other", Array, Img.Symbols.back().Size);
    EXPECT_TRUE(Unsafe());
    Img.Symbols.pop_back();
    Img.addSymbol("event_class_other", Class, ClassSize);
    EXPECT_TRUE(Unsafe());
    Img.Symbols.pop_back();
    Data[Array + 40 - Table] = 1;
    EXPECT_TRUE(Unsafe());
    Data[Array + 40 - Table] = 0;
    Data[System - Table] = 'y';
    EXPECT_TRUE(Unsafe());
    Data[System - Table] = 'x';
    Img.DataPtrRelocSlots.erase(Array + 8);
    EXPECT_TRUE(Unsafe());
    Img.DataPtrRelocSlots.insert(Array + 8);
    EXPECT_FALSE(Unsafe());
    Pointer(Array + 80, System);
    EXPECT_TRUE(Unsafe());
  }
}

TEST_F(ModuleJumpTableBudget, KernelParamNameRequiresTheWholeRecord) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  constexpr va_t Table = 0x1000, Name = Table + 16, Param = Table + 64;
  constexpr va_t Ops = Table + 112, Arg = Table + 160;
  auto &Data = Img.addSegment("data", Table, 192,
                              SegmentFlags::Readable | SegmentFlags::Writable)
                   .Data;
  Data.resize(192);
  Section Params;
  Params.Name = "__param";
  Params.VA = Param;
  Params.Size = 40;
  Params.Flags = SegmentFlags::Readable;
  Img.Sections.push_back(Params);
  Img.addSymbol("__param_state", Param, 40);
  Img.addSymbol("param_ops_bool", Ops, 32);
  constexpr char Text[] = "device.state";
  Img.addSymbol("__param_str_state", Name, sizeof(Text));
  std::copy_n(Text, sizeof(Text), Data.begin() + (Name - Table));
  auto Pointer = [&](va_t Slot, va_t Address) {
    writeLE<uint64_t>(&Data[Slot - Table], Address);
    Img.DataPtrRelocSlots.insert(Slot);
  };
  Pointer(Param, Name);
  Pointer(Param + 16, Ops);
  Pointer(Param + 32, Arg);
  writeLE<uint16_t>(&Data[Param + 24 - Table], 0444);
  Data[Param + 26 - Table] = 0xff;
  Img.CodePtrRelocSlots.insert(Ops + 8);
  Img.CodePtrRelocSlots.insert(Ops + 16);
  auto F = ordinaryPadding(1);
  auto &JT = F.JumpTables.emplace_back();
  JT.InsnAddr = F.Entry;
  JT.StorageRanges.push_back({Table, 4, 4, 4});
  auto Unsafe = [&] {
    const auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(F.Entry);
  };
  EXPECT_FALSE(Unsafe());
  // module_param_call only emits a private table for this name. Its
  // get/set relocations, zero flags and absent free callback all matter.
  Img.Symbols[1].Name = "__param_ops_state";
  EXPECT_FALSE(Unsafe());
  Img.Symbols[1].Name = "__param_ops_other";
  EXPECT_TRUE(Unsafe());
  Img.Symbols[1].Name = "__param_ops_state";
  Data[Ops + 24 - Table] = 1;
  EXPECT_TRUE(Unsafe());
  Data[Ops + 24 - Table] = 0;
  Img.CodePtrRelocSlots.erase(Ops + 8);
  EXPECT_TRUE(Unsafe());
  Img.CodePtrRelocSlots.insert(Ops + 8);
  // The core_param spelling has no module prefix and requires typed
  // ops, level -1 and flags zero.
  constexpr char Core[] = "state";
  std::copy_n(Core, sizeof(Core), Data.begin() + (Name - Table));
  Img.Symbols.back().Size = sizeof(Core);
  EXPECT_TRUE(Unsafe());
  Img.Symbols[1].Name = "param_ops_bool";
  EXPECT_FALSE(Unsafe());
  Data[Param + 26 - Table] = 0;
  EXPECT_TRUE(Unsafe());
  Data[Param + 26 - Table] = 0xff;
  Data[Param + 27 - Table] = 1;
  EXPECT_TRUE(Unsafe());
  Data[Param + 27 - Table] = 0;
  std::copy_n(Text, sizeof(Text), Data.begin() + (Name - Table));
  Img.Symbols.back().Size = sizeof(Text);
  Img.Sections.front().Name = ".data";
  EXPECT_TRUE(Unsafe());
  Img.Sections.front().Name = "__param";
  Img.Symbols.back().Name = "__param_str_other";
  EXPECT_TRUE(Unsafe());
  Img.Symbols.back().Name = "__param_str_state";
  Data[Name - Table + sizeof(Text) - 2] = 'x';
  EXPECT_TRUE(Unsafe());
  Data[Name - Table + sizeof(Text) - 2] = 'e';
  Img.DataPtrRelocSlots.erase(Param + 16);
  EXPECT_TRUE(Unsafe());
  Img.DataPtrRelocSlots.insert(Param + 16);
  Img.addSymbol("__param_str_other", Name, sizeof(Text));
  EXPECT_TRUE(Unsafe());
  std::iter_swap(Img.Symbols.end() - 1, Img.Symbols.end() - 2);
  EXPECT_TRUE(Unsafe());
  std::iter_swap(Img.Symbols.end() - 1, Img.Symbols.end() - 2);
  Img.Symbols.pop_back();
  Img.addSymbol("__param_other", Param, 40);
  EXPECT_TRUE(Unsafe());
  Img.Symbols.pop_back();
  JT.StorageRanges.front().PhysicalSlotCount = 5;
  EXPECT_TRUE(Unsafe());
  JT.StorageRanges.front().PhysicalSlotCount = 4;
  EXPECT_FALSE(Unsafe());
  // Array parameters additionally require their element operations
  // and the matching kparam_array. The argument itself stays untyped.
  Data.resize(256);
  Img.Segments.back().Size = 256;
  constexpr va_t Type = Table + 192, Elements = Table + 224;
  Img.Symbols[1].Name = "param_array_ops";
  Img.CodePtrRelocSlots.insert(Ops + 24);
  Img.addSymbol("param_ops_int", Type, 32);
  Img.CodePtrRelocSlots.insert(Type + 8);
  Img.CodePtrRelocSlots.insert(Type + 16);
  Img.addSymbol("__param_arr_state", Arg, 32);
  writeLE<uint32_t>(&Data[Arg - Table], 8);
  writeLE<uint32_t>(&Data[Arg + 4 - Table], 4);
  Pointer(Arg + 16, Type);
  EXPECT_TRUE(Unsafe());
  Pointer(Arg + 24, Elements);
  EXPECT_FALSE(Unsafe());
  Img.Symbols.back().Name = "__param_arr_other";
  EXPECT_TRUE(Unsafe());
  Img.Symbols.back().Name = "__param_arr_state";
  Img.addSymbol("__param_arr_other", Arg, 32);
  EXPECT_TRUE(Unsafe());
  Img.Symbols.pop_back();
  Img.CodePtrRelocSlots.erase(Type + 8);
  EXPECT_TRUE(Unsafe());
  Img.CodePtrRelocSlots.insert(Type + 8);
  EXPECT_FALSE(Unsafe());
  // A descriptor can itself follow another dispatch. Its backing array
  // must have exactly max * elemsize bytes, not just the right address.
  JT.StorageRanges.front().BaseAddr = Arg - 16;
  EXPECT_TRUE(Unsafe());
  Img.addSymbol("__start___param", Param);
  Img.addSymbol("__stop___param", Param + 40);
  EXPECT_TRUE(Unsafe());
  Img.ExactDataObjects.push_back({Elements, 32});
  EXPECT_FALSE(Unsafe());
  Img.ExactDataObjects.push_back({Elements, 16});
  EXPECT_TRUE(Unsafe());
  Img.ExactDataObjects.pop_back();
  writeLE<uint32_t>(&Data[Arg - Table], 9);
  EXPECT_TRUE(Unsafe());
  writeLE<uint32_t>(&Data[Arg - Table], 8);
  Pointer(Arg + 24, Arg);
  Img.ExactDataObjects.push_back({Arg, 32});
  EXPECT_TRUE(Unsafe());
  Pointer(Arg + 24, Elements);
  EXPECT_FALSE(Unsafe());
  JT.StorageRanges.front().BaseAddr = Table;
  Pointer(Arg + 8, Name);
  EXPECT_TRUE(Unsafe());
  Img.DataPtrRelocSlots.erase(Arg + 8);

  // module_param_cb: a custom pair of callbacks is not evidence for
  // another section, a reserved spelling or an unrelated argument.
  Img.CodePtrRelocSlots.erase(Ops + 24);
  writeLE<uint64_t>(&Data[Ops + 8 - Table], 0x3000);
  writeLE<uint64_t>(&Data[Ops + 16 - Table], 0x3004);
  Img.Symbols[1].Name = "private_callbacks";
  Data[Param + 26 - Table] = 6;
  EXPECT_FALSE(Unsafe());
  Img.Symbols.back().Addr += 8;
  EXPECT_TRUE(Unsafe());
  Img.Symbols.back().Addr -= 8;
  Img.addSymbol("__start___param", Param);
  EXPECT_TRUE(Unsafe());
  Img.Symbols.pop_back();
  Data[Param + 27 - Table] = 1;
  EXPECT_TRUE(Unsafe());
  Data[Param + 27 - Table] = 0;
  Data[Param + 26 - Table] = 8;
  EXPECT_TRUE(Unsafe());
  Data[Param + 26 - Table] = 0xff;
  EXPECT_FALSE(Unsafe());
  Img.DataPtrRelocSlots.insert(Ops + 4);
  EXPECT_TRUE(Unsafe());
  Img.DataPtrRelocSlots.erase(Ops + 4);
  Img.Symbols[1].Name = "__param_ops_other";
  EXPECT_TRUE(Unsafe());
  Img.Symbols[1].Name = "private_callbacks";
  EXPECT_FALSE(Unsafe());
  Img.ExactDataObjects.pop_back();
  EXPECT_TRUE(Unsafe());
}

TEST_F(ModuleJumpTableBudget, SharedFieldKeepsEveryIndependentSource) {
  auto I = fixture();
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  const auto &JT = I->Functions.front().JumpTables.front();
  const auto Slots = JT.SuppressibleRelocationSlots;
  ASSERT_FALSE(Slots.empty());
  LowFunc Independent = I->Functions.front();
  const auto SourceIt =
      std::find_if(Independent.RelocatedInstructionAddressOccurrences.begin(),
                   Independent.RelocatedInstructionAddressOccurrences.end(),
                   [&](const auto &Occurrence) {
                     return Occurrence.FieldVA != InvalidVA &&
                            Occurrence.TargetVA == JT.BaseAddr;
                   });
  ASSERT_NE(SourceIt, Independent.RelocatedInstructionAddressOccurrences.end());
  const auto Source = *SourceIt;
  const auto BlockIt =
      std::find_if(Independent.Blocks.begin(), Independent.Blocks.end(),
                   [&](const LowBlock &B) {
                     return B.StartAddr <= Source.InstructionAddr &&
                            Source.InstructionAddr < B.EndAddr;
                   });
  ASSERT_NE(BlockIt, Independent.Blocks.end());
  const auto BoundaryIt = std::find_if(
      BlockIt->InstructionBoundaries.begin(),
      BlockIt->InstructionBoundaries.end(), [&](const auto &Boundary) {
        return Boundary.Address == Source.InstructionAddr;
      });
  ASSERT_NE(BoundaryIt, BlockIt->InstructionBoundaries.end());
  LowBlock Prefix = *BlockIt;
  const size_t PrefixOps = BoundaryIt->FirstOp + BoundaryIt->OpCount;
  ASSERT_LE(PrefixOps, Prefix.Ops.size());
  Prefix.Ops.resize(PrefixOps);
  Prefix.InstructionBoundaries.resize(
      BoundaryIt - BlockIt->InstructionBoundaries.begin() + 1);
  Prefix.Preds.clear();
  Prefix.Succs.clear();
  Prefix.ExceptionalPreds.clear();
  Prefix.ExceptionalSuccs.clear();
  Prefix.EndAddr = BoundaryIt->Address + BoundaryIt->Size + 1;
  LowOp Overwrite;
  Overwrite.Opcode = NdOp::COPY;
  Overwrite.Addr = Prefix.EndAddr - 1;
  Overwrite.Output =
      NdVar::reg(getTargetRegInfo(I->Image.Arch).IntReturnReg, 8);
  Overwrite.addInput(NdVar::cst(0, 8));
  Prefix.Ops.push_back(Overwrite);
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = Overwrite.Addr;
  Return.Seq = 1;
  Return.addInput(Overwrite.Output);
  Prefix.Ops.push_back(Return);
  for (const LowOp &Op : Prefix.Ops) {
    ASSERT_NE(Op.Opcode, NdOp::LOAD);
    ASSERT_NE(Op.Opcode, NdOp::STORE);
    ASSERT_NE(Op.Opcode, NdOp::CALL);
    ASSERT_NE(Op.Opcode, NdOp::INDIR_CALL);
  }
  // This context retains the exact materialization prefix, then overwrites
  // the pointer and returns a scalar. No ordinary use can independently veto
  // suppression; only the matching source inventory can protect the owner.
  Independent.Name = "independent_context_without_table_witness";
  Independent.JumpTables.clear();
  Independent.Blocks = {std::move(Prefix)};
  Independent.ModuleAnalysisRoots = {Independent.Entry};
  Independent.OrdinaryModuleAnalysisRoots = {Independent.Entry};
  Independent.RelocatedInstructionAddressOccurrences.clear();
  I->Functions.push_back(std::move(Independent));
  const auto WithoutSource =
      pipeline_detail::arbitrateModuleJumpTablesForTesting(I->Image,
                                                           I->Functions);
  ASSERT_TRUE(WithoutSource.AnalysisComplete);
  for (va_t Slot : Slots)
    ASSERT_EQ(WithoutSource.ProtectedRelocationSlots.count(Slot), 0u);
  I->Functions.back().RelocatedInstructionAddressOccurrences = {Source};
  // A published context is not a loader field. Keeping an unmatched index
  // key must neither bind it to a numerically related field nor grant the
  // independent context another source's occurrence permission.
  auto &IndependentSource =
      I->Functions.back().RelocatedInstructionAddressOccurrences.front();
  IndependentSource.FieldVA = InvalidVA - 1;
  const auto UnmatchedSource =
      pipeline_detail::arbitrateModuleJumpTablesForTesting(I->Image,
                                                           I->Functions);
  ASSERT_TRUE(UnmatchedSource.AnalysisComplete);
  for (va_t Slot : Slots)
    ASSERT_EQ(UnmatchedSource.ProtectedRelocationSlots.count(Slot), 0u);
  IndependentSource = Source;
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::reverse(I->Functions.begin(), I->Functions.end());
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions);
    ASSERT_TRUE(Result.AnalysisComplete);
    for (va_t Slot : Slots)
      EXPECT_EQ(Result.ProtectedRelocationSlots.count(Slot), 1u);
    if (Reverse)
      std::reverse(I->Functions.begin(), I->Functions.end());
  }
}

TEST_F(ModuleJumpTableBudget, MissingPCRelativeSourcesProtectTheirContainer) {
  auto I = fixture();
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  const auto &JT = I->Functions.front().JumpTables.front();
  const auto SourceIt = std::find_if(
      I->Functions.front().RelocatedInstructionAddressOccurrences.begin(),
      I->Functions.front().RelocatedInstructionAddressOccurrences.end(),
      [&](const auto &Source) { return Source.TargetVA == JT.BaseAddr; });
  ASSERT_NE(SourceIt,
            I->Functions.front().RelocatedInstructionAddressOccurrences.end());
  const va_t FieldVA = SourceIt->FieldVA;
  ASSERT_NE(FieldVA, InvalidVA);
  ASSERT_NE(I->Image.DataAddressRelocOperands.count(FieldVA), 0u);
  ASSERT_TRUE(I->Image.DataAddressRelocOperands.at(FieldVA)
                  .PCRelativeFromInstructionEnd);
  // This loader approximation lies outside every table envelope. Without a
  // published instruction end, only its container is authoritative.
  I->Image.DataAddressRelocOperands.at(FieldVA).TargetVA = 0;
  for (LowFunc &F : I->Functions)
    std::erase_if(
        F.RelocatedInstructionAddressOccurrences,
        [&](const auto &Source) { return Source.FieldVA == FieldVA; });
  const auto Slots = requested(I->Functions);
  ASSERT_FALSE(Slots.empty());
  for (bool Reverse : {false, true}) {
    if (Reverse)
      std::reverse(I->Functions.begin(), I->Functions.end());
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions);
    ASSERT_TRUE(Result.AnalysisComplete);
    EXPECT_EQ(Result.ProtectedRelocationSlots, Slots);
  }
}

TEST_F(ModuleJumpTableBudget,
       ScanAndSourceRetentionExhaustionProtectEverySlot) {
  for (unsigned Count : {5000u, 16400u}) {
    SCOPED_TRACE(Count);
    auto I = fixture(1);
    ASSERT_TRUE(I);
    auto &Sources = I->Functions.back().RelocatedInstructionAddressOccurrences;
    ASSERT_FALSE(Sources.empty());
    const auto Source = Sources.front();
    ASSERT_EQ(Source.Provenance, ConstantAddressProvenance::CodeAddress);
    Sources.assign(Count, Source);
    expectAbandoned(*I);
    std::reverse(I->Functions.begin(), I->Functions.end());
    expectAbandoned(*I);
  }
}

TEST_F(ModuleJumpTableBudget, QueueAndRepeatedLongBlockWorkRemainBounded) {
  auto I = fixture();
  ASSERT_TRUE(I);
  LowFunc Chain = ordinaryPadding(1);
  Chain.Blocks.clear();
  for (size_t Index = 0; Index < FixedAllowance / 2 + 1; ++Index) {
    LowBlock B;
    B.Id = static_cast<int>(Index);
    B.StartAddr = Chain.Entry + Index;
    B.EndAddr = B.StartAddr + 1;
    B.Ops.resize(1);
    B.Ops.front().Opcode = NdOp::NOP;
    if (Index)
      B.Preds.push_back(B.Id - 1);
    B.Succs.push_back(B.Id + 1);
    Chain.Blocks.push_back(std::move(B));
  }
  Chain.Blocks.back().Succs.clear();
  I->Functions.push_back(std::move(Chain));
  expectAbandoned(*I, FixedAllowance);
  I->Functions.pop_back();

  LowFunc Loop = ordinaryPadding(100000);
  LowBlock &B = Loop.Blocks.front();
  B.Preds = {0};
  B.Succs = {0};
  LowOp Advance;
  Advance.Opcode = NdOp::INT_ADD;
  Advance.Output = NdVar::reg(getTargetRegInfo(I->Image.Arch).StackPointer, 8);
  Advance.addInput(Advance.Output);
  Advance.addInput(NdVar::cst(1, 8));
  B.Ops.push_back(Advance);
  I->Functions.push_back(std::move(Loop));
  expectAbandoned(*I, FixedAllowance);
}

TEST_F(ModuleJumpTableBudget, FinalRecordingSpendsTheSameTransferAccount) {
  auto I = fixture();
  ASSERT_TRUE(I);
  // Entry SP needs two distinct input transfers. The unchanged third input
  // reuses its output, but recording still needs a complete third transfer.
  // Only that final pass exhausts the larger input.
  for (size_t Ops : {size_t{330000}, size_t{350000}}) {
    SCOPED_TRACE(Ops);
    LowFunc Loop = ordinaryPadding(Ops);
    Loop.Blocks.front().Preds = {0};
    Loop.Blocks.front().Succs = {0};
    I->Functions.push_back(std::move(Loop));
    if (Ops == 330000) {
      const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
          I->Image, I->Functions, FixedAllowance);
      EXPECT_TRUE(Result.AnalysisComplete);
    } else {
      expectAbandoned(*I, FixedAllowance);
    }
    I->Functions.pop_back();
  }
}

TEST_F(ModuleJumpTableBudget, UnchangedIncomingFactsReuseACompletedTransfer) {
  auto I = fixture();
  ASSERT_TRUE(I);
  const auto Baseline = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Baseline.AnalysisComplete);
  LowFunc Loop = ordinaryPadding(300000);
  Loop.Blocks.front().Preds = {0};
  Loop.Blocks.front().Succs = {0};
  I->Functions.push_back(std::move(Loop));
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse)
      std::reverse(I->Functions.begin(), I->Functions.end());
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions, FixedAllowance);
    ASSERT_TRUE(Result.AnalysisComplete);
    EXPECT_EQ(Result.ProtectedRelocationSlots,
              Baseline.ProtectedRelocationSlots);
    EXPECT_EQ(Result.UnsafeBranches, Baseline.UnsafeBranches);
    if (Reverse)
      std::reverse(I->Functions.begin(), I->Functions.end());
  }
}

TEST_F(ModuleJumpTableBudget, StableOutputStillRecordsTheLatestIncomingUse) {
  for (bool KillBeforeStore : {false, true}) {
    SCOPED_TRACE(KillBeforeStore);
    auto I = fixture();
    ASSERT_TRUE(I);
    ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
    const auto &Table = I->Functions.front().JumpTables.front();
    const va_t Branch = Table.InsnAddr;
    const auto *Section = I->Image.getSectionFor(Table.BaseAddr);
    ASSERT_NE(Section, nullptr);
    const NdVar Pointer =
        NdVar::reg(getTargetRegInfo(I->Image.Arch).IntReturnReg, 8);
    LowOp Kill;
    Kill.Opcode = NdOp::COPY;
    Kill.Output = Pointer;
    Kill.addInput(NdVar::cst(0, 8));
    LowOp Source = Kill;
    Source.Inputs[0] = NdVar::dataAddress(Table.BaseAddr, 8, Section->VA);
    LowOp Store;
    Store.Opcode = NdOp::STORE;
    Store.addInput(Pointer);
    Store.addInput(NdVar::cst(0, 8));

    // This small LowIR cycle isolates the solver: the first visit has no
    // table pointer. The backedge supplies the real fixture's table address;
    // consuming and then killing it leaves exactly the same outgoing state.
    LowFunc Loop = ordinaryPadding(0);
    Loop.Blocks.resize(3);
    Loop.ModuleAnalysisRoots = {Loop.Entry};
    for (size_t Index = 0; Index < Loop.Blocks.size(); ++Index) {
      auto &Block = Loop.Blocks[Index];
      Block.Id = Index;
      Block.StartAddr = Loop.Entry + Index * 16;
      Block.EndAddr = Block.StartAddr + 16;
    }
    Loop.Blocks[0].Succs = {2};
    Loop.Blocks[1].Preds = {2};
    Loop.Blocks[1].Succs = {2};
    Loop.Blocks[1].Ops = {Source};
    Loop.Blocks[2].Preds = {0, 1};
    Loop.Blocks[2].Succs = {1};
    Loop.Blocks[2].Ops = KillBeforeStore ? std::vector<LowOp>{Kill, Store}
                                         : std::vector<LowOp>{Store, Kill};
    for (auto &Block : Loop.Blocks)
      for (size_t Index = 0; Index < Block.Ops.size(); ++Index) {
        Block.Ops[Index].Addr = Block.StartAddr + Index;
        Block.Ops[Index].Seq = 0;
      }
    I->Functions.push_back(std::move(Loop));
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions);
    ASSERT_TRUE(Result.AnalysisComplete);
    EXPECT_EQ(Result.UnsafeBranches.count(Branch), KillBeforeStore ? 0u : 1u);
  }
}

TEST_F(ModuleJumpTableBudget, FunctionsShareTheTransferAccount) {
  auto I = fixture();
  ASSERT_TRUE(I);
  std::vector<LowFunc> Loops;
  for (va_t Entry : {va_t{0x70000000}, va_t{0x71000000}}) {
    LowFunc Loop = ordinaryPadding(180000);
    Loop.Entry = Entry;
    Loop.Blocks.front().StartAddr = Entry;
    Loop.Blocks.front().EndAddr = Entry + 180000;
    Loop.Blocks.front().Preds = {0};
    Loop.Blocks.front().Succs = {0};
    I->Functions.push_back(Loop);
    const auto Alone = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions, FixedAllowance);
    EXPECT_TRUE(Alone.AnalysisComplete);
    I->Functions.pop_back();
    Loops.push_back(std::move(Loop));
  }
  for (LowFunc &Loop : Loops)
    I->Functions.push_back(std::move(Loop));
  expectAbandoned(*I, FixedAllowance);
  std::reverse(I->Functions.begin(), I->Functions.end());
  expectAbandoned(*I, FixedAllowance);
}

TEST_F(ModuleJumpTableBudget, RepeatedCFGWorkGrowsWithTheCodeRead) {
  // A chain of one-operation blocks needs two visits a block, more than the
  // fixed allowance in all, and far fewer than its allowance per operation.
  auto I = fixture();
  ASSERT_TRUE(I);
  const auto Baseline = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Baseline.AnalysisComplete);
  LowFunc Chain = ordinaryPadding(1);
  Chain.Blocks.clear();
  for (size_t Index = 0; Index < FixedAllowance / 2 + 1; ++Index) {
    LowBlock B;
    B.Id = static_cast<int>(Index);
    B.StartAddr = Chain.Entry + Index;
    B.EndAddr = B.StartAddr + 1;
    B.Ops.resize(1);
    B.Ops.front().Opcode = NdOp::NOP;
    if (Index)
      B.Preds.push_back(B.Id - 1);
    B.Succs.push_back(B.Id + 1);
    Chain.Blocks.push_back(std::move(B));
  }
  Chain.Blocks.back().Succs.clear();
  I->Functions.push_back(std::move(Chain));
  expectAbandoned(*I, FixedAllowance);
  const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Result.AnalysisComplete);
  EXPECT_EQ(Result.ProtectedRelocationSlots, Baseline.ProtectedRelocationSlots);
  EXPECT_EQ(Result.UnsafeBranches, Baseline.UnsafeBranches);
}

TEST_F(ModuleJumpTableBudget, WorkBeyondTheAllowancePerOperationIsAbandoned) {
  // Each frame walk is one operation that takes over a hundred visits to
  // widen.  A few fit the fixed allowance; a thousand need more than both it
  // and their sixteen visits per operation.
  for (size_t Walks : {size_t{100}, size_t{1000}}) {
    SCOPED_TRACE(Walks);
    auto I = fixture();
    ASSERT_TRUE(I);
    for (size_t Index = 0; Index < Walks; ++Index)
      I->Functions.push_back(frameWalk(0x70000000 + Index * 0x100, I->Image));
    ASSERT_LT(opCount(I->Functions) *
                  ::neverd::limits::pipeline::kPipelineLowIRAddressVisitsPerOp,
              FixedAllowance);
    if (Walks == 100)
      EXPECT_TRUE(pipeline_detail::arbitrateModuleJumpTablesForTesting(
                      I->Image, I->Functions)
                      .AnalysisComplete);
    else
      expectAbandoned(*I);
  }
}

TEST_F(ModuleJumpTableBudget, ParallelSolvesChargeTheirWorkInFunctionOrder) {
  // Arbitration solves its functions in parallel, each with every account
  // whole, and charges them in function order afterwards.  On any number of
  // threads it completes at the same least budget, fails one below it, and
  // keeps the same answer.
  auto I = fixture();
  ASSERT_TRUE(I);
  for (size_t Index = 0; Index < 2 * limits::kMinParallelIRWorkItems; ++Index)
    I->Functions.push_back(frameWalk(0x70000000 + Index * 0x100, I->Image));
  struct ThreadCount {
    explicit ThreadCount(unsigned N) { setWorkerThreadCount(N); }
    ~ThreadCount() { setWorkerThreadCount(0); }
  };
  auto completes = [&](size_t Budget) {
    return pipeline_detail::arbitrateModuleJumpTablesForTesting(
               I->Image, I->Functions, Budget)
        .AnalysisComplete;
  };
  size_t Least = 0;
  {
    ThreadCount One(1);
    Least = leastCompletingBudget(*I);
  }
  ASSERT_GT(Least, size_t{4096});
  std::optional<pipeline_detail::ModuleJumpTableArbitrationTestResult> First;
  for (unsigned Threads : {1u, 4u, 16u}) {
    SCOPED_TRACE(Threads);
    ThreadCount Count(Threads);
    EXPECT_FALSE(completes(Least - 1));
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions, Least);
    ASSERT_TRUE(Result.AnalysisComplete);
    if (!First) {
      First = Result;
      continue;
    }
    EXPECT_EQ(Result.ProtectedRelocationSlots, First->ProtectedRelocationSlots);
    EXPECT_EQ(Result.UnsafeBranches, First->UnsafeBranches);
  }
}

// A relative table inside its function's code: no relocation slot to suppress,
// and the bytes are read-only unless the section says otherwise.
std::string relativeDispatch(const char *SectionDirective) {
  return std::string("        ") + SectionDirective + "\n" + R"(
        .globl  module_relative_dispatch
        .type   module_relative_dispatch,@function
module_relative_dispatch:
        cmpl    $3, %edi
        ja      .Lmodule_relative_default
        movl    %edi, %edi
        leaq    .Lmodule_relative_table(%rip), %rdx
        movslq  (%rdx,%rdi,4), %rax
        addq    %rdx, %rax
        jmpq    *%rax
.Lmodule_relative_case0:
        movl    $7100, %eax
        retq
.Lmodule_relative_case1:
        movl    $7101, %eax
        retq
.Lmodule_relative_case2:
        movl    $7102, %eax
        retq
.Lmodule_relative_case3:
        movl    $7103, %eax
        retq
.Lmodule_relative_default:
        xorl    %eax, %eax
        retq
        .p2align 2
.Lmodule_relative_table:
        .long   .Lmodule_relative_case0-.Lmodule_relative_table
        .long   .Lmodule_relative_case1-.Lmodule_relative_table
        .long   .Lmodule_relative_case2-.Lmodule_relative_table
        .long   .Lmodule_relative_case3-.Lmodule_relative_table
        .size   module_relative_dispatch, .-module_relative_dispatch
)";
}

TEST_F(ModuleJumpTableBudget, NothingToDecideNeedsNoModuleInventory) {
  auto I = assembled(relativeDispatch(".text"), {"module_relative_dispatch"});
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  ASSERT_TRUE(requested(I->Functions).empty());
  // A budget of zero cannot pay for the owner list, so any inventory abandons.
  const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions, 0);
  EXPECT_TRUE(Result.AnalysisComplete);
  EXPECT_TRUE(Result.ProtectedRelocationSlots.empty());
  EXPECT_TRUE(Result.UnsafeBranches.empty());
}

TEST_F(ModuleJumpTableBudget, AWritableOwnerStillTakesTheInventory) {
  auto I = assembled(
      relativeDispatch(
          ".section .text.module_relative_writable,\"awx\",@progbits"),
      {"module_relative_dispatch"});
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  ASSERT_TRUE(requested(I->Functions).empty());
  const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions, 0);
  EXPECT_FALSE(Result.AnalysisComplete);
  EXPECT_EQ(Result.UnsafeBranches,
            std::set<va_t>{I->Functions.front().JumpTables.front().InsnAddr});
}

TEST_F(ModuleJumpTableBudget, DenseSlotRunsKeepTheLastWriteAndTheHole) {
  // Identical dense storage may be published as a run or as one range per
  // selected slot. Only the retained physical index should affect its budget.
  auto I = assembled(
      relativeDispatch(
          ".section .text.module_relative_writable,\"awx\",@progbits") +
          "        .zero 4096\n",
      {"module_relative_dispatch"});
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  auto &JT = I->Functions.front().JumpTables.front();
  ASSERT_TRUE(JT.HasBaseAddr);
  const va_t Base = JT.BaseAddr;
  const auto *Section = I->Image.getSectionFor(Base);
  ASSERT_NE(Section, nullptr);
  constexpr unsigned Slots = 512;
  JT.ExactPhysicalStorageRange.reset();
  JT.StorageRanges = {{Base, 4, 4, Slots}};
  const size_t Packed = leastCompletingBudget(*I);
  ASSERT_LT(Packed, Slots);
  JT.StorageRanges.clear();
  for (unsigned N = 0; N < Slots; ++N)
    JT.StorageRanges.push_back({Base + 4 * N, 4, 4, 1});
  const auto Dense = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions, Packed);
  EXPECT_TRUE(Dense.AnalysisComplete);
  EXPECT_TRUE(Dense.UnsafeBranches.empty());

  const va_t Branch = JT.InsnAddr;
  JT.StorageRanges.erase(JT.StorageRanges.begin() + Slots / 2);
  I->Functions.push_back(ordinaryPadding(1));
  LowOp &Write = I->Functions.back().Blocks.front().Ops.front();
  Write.Opcode = NdOp::STORE;
  Write.addInput(NdVar::dataAddress(Base + 4 * (Slots / 2), 8, Section->VA));
  Write.addInput(NdVar::cst(0, 1));
  auto check = [&](bool Unsafe) {
    const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
        I->Image, I->Functions);
    ASSERT_TRUE(Result.AnalysisComplete);
    EXPECT_EQ(Result.UnsafeBranches.count(Branch), Unsafe ? 1u : 0u);
  };
  check(false);
  Write.Inputs[0].Offset = Base + 4 * Slots - 1;
  check(true);
}

TEST_F(ModuleJumpTableBudget, BranchRegisterNamesOnlyItsNormalLanding) {
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  // Raw images can map both instructions and tables in the same container.
  constexpr va_t Entry = 0x1000, Landing = Entry + 16, Table = Entry + 64;
  Img.addSegment("mapping", Entry, 128,
                 SegmentFlags::Readable | SegmentFlags::Writable |
                     SegmentFlags::Executable)
      .Data.resize(128);
  LowFunc F;
  F.Entry = Entry;
  F.Blocks.resize(3);
  LowBlock &Head = F.Blocks[0], &Case = F.Blocks[1], &Join = F.Blocks[2];
  Head.Id = 0;
  Head.StartAddr = Entry;
  Head.EndAddr = Entry + 4;
  Head.Succs = {1, 2};
  LowOp &Cond = Head.Ops.emplace_back();
  Cond.Opcode = NdOp::COND_BR;
  Cond.addInput(NdVar::cst(Landing, 8));
  Cond.addInput(NdVar::reg(0, 1));
  Case.Id = 1;
  Case.StartAddr = Head.EndAddr;
  Case.EndAddr = Landing;
  Case.Preds = {0};
  Case.Succs = {2};
  const NdVar X1 = NdVar::reg(8, 8);
  LowOp &Base = Case.Ops.emplace_back();
  Base.Opcode = NdOp::COPY;
  Base.Output = X1;
  Base.addInput(NdVar::address(Entry, 8));
  LowOp &Add = Case.Ops.emplace_back();
  Add.Opcode = NdOp::INT_ADD;
  Add.Output = X1;
  Add.addInput(X1);
  Add.addInput(NdVar::reg(16, 8));
  LowOp &Branch = Case.Ops.emplace_back();
  Branch.Addr = Landing - 4;
  Branch.Opcode = NdOp::INDIR_BR;
  Branch.addInput(X1);
  auto &JT = F.JumpTables.emplace_back();
  JT.InsnAddr = Branch.Addr;
  JT.IndexDomainAuthenticated = true;
  JT.Targets = {Landing, Landing};
  JT.StorageRanges.push_back({Table, 4, 4, 2});
  Join.Id = 2;
  Join.StartAddr = Landing;
  Join.EndAddr = Landing + 8;
  Join.Preds = {0, 1};
  LowOp &Call = Join.Ops.emplace_back();
  Call.Opcode = NdOp::CALL;
  Call.addInput(NdVar::cst(Entry + 96, 8));
  auto check = [&](bool Unsafe) {
    const auto Result =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {F});
    ASSERT_TRUE(Result.AnalysisComplete);
    EXPECT_EQ(Result.UnsafeBranches.count(Branch.Addr), Unsafe ? 1u : 0u);
  };
  check(false);
  // An exceptional transfer to the same PC need not have executed BR.
  Join.ExceptionalPreds.emplace_back(1, Landing);
  Case.ExceptionalSuccs.emplace_back(2, Landing);
  check(true);
  Join.ExceptionalPreds.clear();
  Case.ExceptionalSuccs.clear();
  // A later explicit calculation and a different argument must each be
  // checked, even when the landing register itself is harmless.
  LowOp Change;
  Change.Opcode = NdOp::INT_ADD;
  Change.Output = X1;
  Change.addInput(X1);
  Change.addInput(NdVar::scalar(Table - Landing, 8));
  Join.Ops.insert(Join.Ops.begin(), Change);
  check(true);
  Join.Ops.front().Opcode = NdOp::COPY;
  Join.Ops.front().Output = NdVar::reg(16, 8);
  Join.Ops.front().NumInputs = 1;
  Join.Ops.front().Inputs[0] = NdVar::dataAddress(Table, 8, Entry);
  check(true);
}

TEST_F(ModuleJumpTableBudget,
       CallbackAddressesStaySeparateFromUnknownArguments) {
  constexpr va_t Code = 0x1000, Table = 0x2800;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = Code;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Img.AArch64LinuxKernel = Kernel;
  Kernel->EmbeddedTextStarts = {0x1800, 0x1880, 0x2400, 0x2480};
  auto &Text = Img.addSegment("mapping", Code, 0x2000,
                              SegmentFlags::Readable | SegmentFlags::Writable |
                                  SegmentFlags::Executable);
  Text.FileSz = Text.Size;
  Text.Data.resize(Text.Size);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img.Arch));
  auto Lift = [&](const std::vector<uint32_t> &Words) {
    for (size_t I = 0; I < Words.size(); ++I)
      writeLE<uint32_t>(&Text.Data[4 * I], Words[I]);
    CFGBuilder Builder;
    return Builder.build(Img, Dec, Code, "publish");
  };
  auto Unsafe = [&](const LowFunc &F, va_t Storage) {
    auto Owner = ordinaryPadding(1);
    auto &JT = Owner.JumpTables.emplace_back();
    JT.InsnAddr = Owner.Entry;
    JT.StorageRanges.push_back({Storage, 4, 4, 1});
    const auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {Owner, F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(Owner.Entry);
  };
  // X2 is either an untracked live-in or a frame address. Its uncertainty
  // doesn't extend the alias set of the independent ADR in X1.
  const std::vector<uint32_t> Args{
      0xb4000043, // cbz x3, pass
      0x910003e2, // mov x2, sp
      0x10003fc1, // pass: adr x1, 0x1800
      0x9400017d, // bl 0x1600
      0xd65f03c0  // ret
  };
  auto Call = Lift(Args);
  ASSERT_TRUE(Call.hasCompleteLiftCoverage());
  EXPECT_FALSE(Unsafe(Call, Table));
  EXPECT_TRUE(Unsafe(Call, 0x1800));
  EXPECT_TRUE(Unsafe(Call, 0x17fc));
  auto Mixed = Args;
  Mixed[1] = 0x10003fe2; // adr x2, 0x1800, only on one edge
  EXPECT_TRUE(Unsafe(Lift(Mixed), Table));

  // The same code pointers can be spelled as ADR or as an ADRP/ADD pair.
  // Both predecessor arms and both sources of STP must participate.
  const std::vector<uint32_t> Pairs{
      0xb40000c3, // cbz x3, short
      0xb0000008, // adrp x8, 0x2000
      0x91100108, // add x8, x8, #0x400
      0xb0000009, // adrp x9, 0x2000
      0x91120129, // add x9, x9, #0x480
      0x14000004, // b join
      0x10003f48, // short: adr x8, 0x1800
      0xd503201f, // nop
      0x10004309, // adr x9, 0x1880
      0xa9022289, // join: stp x9, x8, [x20, #32]
      0xd65f03c0  // ret
  };
  auto F = Lift(Pairs);
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  EXPECT_FALSE(Unsafe(F, Table));
  for (va_t PC : Kernel->EmbeddedTextStarts) {
    EXPECT_TRUE(Unsafe(F, PC));
    EXPECT_TRUE(Unsafe(F, PC - 4));
    EXPECT_FALSE(Unsafe(F, PC - 8));
  }
  F.ModuleAnalysisRoots.insert(Code + 8);
  EXPECT_TRUE(Unsafe(F, Table));
  F.ModuleAnalysisRoots.clear();
  Kernel->AlternativeSites.emplace_back(Code + 12, Code + 16);
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->AlternativeSites.clear();
  Kernel->JumpLabels.push_back({Code + 0x100, Code + 16, 0, 0, false});
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->JumpLabels.clear();
  Img.BytePatchRanges.emplace_back(Code + 4, 1);
  EXPECT_TRUE(Unsafe(F, Table));
  Img.BytePatchRanges.clear();
  Kernel->EmbeddedTextStarts.pop_back();
  EXPECT_TRUE(Unsafe(F, Table));
  Img.Format = BinaryFormat::ELF;
  Img.addSymbol("callback", 0x2480, 4, true);
  EXPECT_FALSE(Unsafe(F, Table));
  EXPECT_TRUE(Unsafe(F, 0x2480));
  Img.ContinuationCodeStarts.insert(0x2480);
  EXPECT_TRUE(Unsafe(F, Table));
  Img.ContinuationCodeStarts.clear();
  Img.Symbols.pop_back();
  Img.Format = BinaryFormat::Raw;
  Kernel->EmbeddedTextStarts.push_back(0x2480);
  auto Reject = [&](unsigned I, uint32_t Word) {
    auto Bad = Pairs;
    Bad[I] = Word;
    SCOPED_TRACE(Word);
    EXPECT_TRUE(Unsafe(Lift(Bad), Table));
  };
  Reject(2, 0x8b010108); // add x8, x8, x1
  Reject(2, 0x11100108); // add w8, w8, #0x400
  Reject(2, 0x91100128); // add x8, x9, #0x400
  Reject(4, 0xd503201f); // no low half on the X9 path
  auto Clobber = Pairs;
  Clobber[3] = 0x1000a3a9; // adr x9, 0x2480
  Clobber[4] = 0xaa0203e8; // mov x8, x2 after the long X8 definition
  EXPECT_TRUE(Unsafe(Lift(Clobber), Table));
  // Replacing the only tracked ADR kills that occurrence. The other arm
  // still has only a page fragment; it cannot publish the dead ADR.
  Clobber = Pairs;
  Clobber[7] = 0xaa0203e8;
  EXPECT_FALSE(Unsafe(Lift(Clobber), 0x1800));
}

TEST_F(ModuleJumpTableBudget, VectorBaseJoinKeepsOnlyTheUnchangedAddress) {
  // The ADR arm supplies the only tracked address; the other arm replaces
  // it with a read from per-CPU storage. No function or data names are used.
  constexpr va_t Code = 0x1000, Vectors = 0x1800, End = 0x2000, Table = 0x2800;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = Code;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Img.AArch64LinuxKernel = Kernel;
  Kernel->VectorEnds.emplace(Vectors, End);
  auto &Text = Img.addSegment("mapping", Code, 0x2000,
                              SegmentFlags::Readable | SegmentFlags::Writable |
                                  SegmentFlags::Executable);
  Text.FileSz = Text.Size;
  Text.Data.resize(Text.Size);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img.Arch));
  const std::vector<uint32_t> Words{
      0x1000400b, // adr x11, vectors
      0xb4000063, // cbz x3, join
      0xd538d08b, // mrs x11, tpidr_el1
      0xf86c696b, // ldr x11, [x11, x12]
      0xaa1403e0, // join: mov x0, x20
      0xd518c00b, // msr vbar_el1, x11
      0xd65f03c0  // ret
  };
  auto Lift = [&](const std::vector<uint32_t> &Source) {
    for (size_t I = 0; I < Source.size(); ++I)
      writeLE<uint32_t>(&Text.Data[4 * I], Source[I]);
    CFGBuilder Builder;
    return Builder.build(Img, Dec, Code, "publish");
  };
  auto Unsafe = [&](const LowFunc &F, va_t Storage) {
    auto Owner = ordinaryPadding(1);
    auto &JT = Owner.JumpTables.emplace_back();
    JT.InsnAddr = Owner.Entry;
    JT.StorageRanges.push_back({Storage, 4, 4, 1});
    const auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {Owner, F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(Owner.Entry);
  };
  auto F = Lift(Words);
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  ASSERT_EQ(F.Blocks.size(), 3u);
  EXPECT_FALSE(Unsafe(F, Table));
  EXPECT_FALSE(Unsafe(F, Vectors - 8));
  EXPECT_TRUE(Unsafe(F, Vectors - 4)); // one past the writable table
  EXPECT_TRUE(Unsafe(F, Vectors + 128));
  EXPECT_TRUE(Unsafe(F, End)); // one past the vector object
  Kernel->VectorEnds.clear();
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->VectorEnds.emplace(Vectors, End);
  Img.BytePatchRanges.emplace_back(Vectors, 1);
  EXPECT_TRUE(Unsafe(F, Table));
  Img.BytePatchRanges.clear();
  Kernel->AlternativeSites.emplace_back(Code, Code + 4);
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->AlternativeSites.front() = {Code + 4, Code + 8};
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->AlternativeSites.clear();
  Kernel->JumpLabels.push_back({Code + 12, Code + 16, 0, 0, false});
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->JumpLabels.clear();
  F.ModuleAnalysisRoots.insert(Code + 16);
  EXPECT_TRUE(Unsafe(F, Table));
  F.ModuleAnalysisRoots.erase(Code + 16);
  auto &Head = F.Blocks.front();
  for (auto &B : F.Blocks)
    if (B.StartAddr == Code + 16) {
      Head.ExceptionalSuccs.emplace_back(B.Id, B.StartAddr);
      B.ExceptionalPreds.emplace_back(Head.Id, B.StartAddr);
    }
  EXPECT_TRUE(Unsafe(F, Table));

  auto Reject = [&](unsigned I, uint32_t Word) {
    auto Bad = Words;
    Bad[I] = Word;
    SCOPED_TRACE(Word);
    EXPECT_TRUE(Unsafe(Lift(Bad), Table));
  };
  Reject(4, 0x8b00016b); // add x11, x11, x0
  Reject(4, 0x2a0b03eb); // mov w11, w11
  Reject(4, 0x1000bf80); // adr x0, table: independent escape
  Reject(5, 0xd518410b); // msr sp_el0, x11: not a vector publication
  auto First = Words;
  First.erase(First.begin() + 4);
  EXPECT_FALSE(Unsafe(Lift(First), Table));

  // A scheduled guard read in the join is independent of the vector
  // register. Its input, destination, exceptional edges and patch sites
  // still matter. Use different registers from the compiled kernel.
  auto Canary = Words;
  Canary[4] = 0xd538410d;                        // mrs x13, sp_el0
  Canary.insert(Canary.begin() + 5, 0xf94011ae); // ldr x14, [x13, #32]
  auto Guard = Lift(Canary);
  EXPECT_FALSE(Unsafe(Guard, Table));
  EXPECT_TRUE(Unsafe(Guard, Vectors));
  Guard.ModuleAnalysisRoots.insert(Code + 20);
  EXPECT_TRUE(Unsafe(Guard, Table));
  Kernel->AlternativeSites.emplace_back(Code + 20, Code + 24);
  EXPECT_TRUE(Unsafe(Lift(Canary), Table));
  Kernel->AlternativeSites.clear();
  Kernel->ExceptionSites.push_back(
      {Code + 20, Code + 24, Table + 16, AArch64LinuxExceptionSite::Legacy});
  EXPECT_TRUE(Unsafe(Lift(Canary), Table));
  Kernel->ExceptionSites.clear();
  auto Patched = Canary;
  Patched[1] = 0xd503201f; // nop, replaced by b join
  Kernel->AlternativeSites.emplace_back(Code + 4, Code + 8);
  Kernel->Alternatives.push_back({.Site = Code + 4,
                                  .Replacement = Code + 128,
                                  .DirectTarget = Code + 16,
                                  .Capability = 7,
                                  .Size = 4,
                                  .BranchWhenApplied = true});
  auto Selector = Lift(Patched);
  ASSERT_EQ(Selector.Blocks.size(), 3u);
  EXPECT_FALSE(Unsafe(Selector, Table));
  EXPECT_TRUE(Unsafe(Selector, Vectors));
  Kernel->Alternatives.front().DirectTarget = Code + 20;
  EXPECT_TRUE(Unsafe(Selector, Table));
  Kernel->Alternatives.clear();
  Kernel->AlternativeSites.clear();
  Canary[5] = 0x2a0b03ec; // mov w12, w11: observes a narrow alias
  EXPECT_TRUE(Unsafe(Lift(Canary), Table));
  Canary[5] = 0xf940116e; // ldr x14, [x11, #32]
  EXPECT_TRUE(Unsafe(Lift(Canary), Table));
}

TEST_F(ModuleJumpTableBudget, KernelLinearAndHypAliasesPublishOneArray) {
  constexpr va_t Code = 0x1000, Array = 0x1800, Table = 0x2800;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::Raw;
  Img.Base = Code;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Img.AArch64LinuxKernel = Kernel;
  Kernel->LinkedTextBase = 0xffffffc080000000;
  Kernel->HypAlias = {{0x2000, 8}, {0x2010, 8}, {Array, 64}};
  auto &Text = Img.addSegment("mapping", Code, 0x2000,
                              SegmentFlags::Readable | SegmentFlags::Writable |
                                  SegmentFlags::Executable);
  Text.FileSz = Text.Size;
  Text.Data.resize(Text.Size);
  Decoder Dec;
  ASSERT_TRUE(Dec.init(Img.Arch));
  const std::vector<uint32_t> Words{
      0x10004013,             // adr x19, array
      0x54000100,             // b.eq test
      0xb0000008, 0xb0000009, // adrp x8/9, translation words
      0xf9400108, 0xf9400929, // ldr x8,[x8]; ldr x9,[x9,#16]
      0x8b090108, 0xcb080268, // add x8,x8,x9; sub x8,x19,x8
      0xb2596113,             // orr x19,x8,#PAGE_OFFSET
      0xb40000c3,             // test: cbz x3, pass
      0x92400273, 0x93d30673, 0x91000273, 0x91400273, 0x93d3fe73,
      0xaa1303e4,            // pass: mov x4,x19
      0xd4000002, 0xd65f03c0 // hvc #0; ret
  };
  const va_t Update = Code + 40;
  Kernel->HypVAUpdateSites.emplace_back(Update, 0x8001);
  Kernel->AlternativeSites.emplace_back(Update, Update + 20);
  auto Lift = [&](const std::vector<uint32_t> &Source) {
    for (size_t I = 0; I < Source.size(); ++I)
      writeLE<uint32_t>(&Text.Data[4 * I], Source[I]);
    CFGBuilder Builder;
    return Builder.build(Img, Dec, Code, "publish");
  };
  auto Unsafe = [&](const LowFunc &F, va_t Storage) {
    auto Owner = ordinaryPadding(1);
    auto &JT = Owner.JumpTables.emplace_back();
    JT.InsnAddr = Owner.Entry;
    JT.StorageRanges.push_back({Storage, 4, 4, 1});
    const auto R =
        pipeline_detail::arbitrateModuleJumpTablesForTesting(Img, {Owner, F});
    EXPECT_TRUE(R.AnalysisComplete);
    return R.UnsafeBranches.contains(Owner.Entry);
  };
  auto F = Lift(Words);
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  ASSERT_EQ(F.Blocks.size(), 5u);
  EXPECT_FALSE(Unsafe(F, Table));
  EXPECT_FALSE(Unsafe(F, Array - 8));
  EXPECT_TRUE(Unsafe(F, Array - 4));
  EXPECT_TRUE(Unsafe(F, Array + 16));
  EXPECT_TRUE(Unsafe(F, Array + 64));
  EXPECT_FALSE(Unsafe(F, Array + 68));
  F.ModuleAnalysisRoots.insert(Update + 20);
  EXPECT_TRUE(Unsafe(F, Table));
  F.ModuleAnalysisRoots.clear();
  Kernel->HypAlias.MemstartAddr.first += 8;
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->HypAlias.MemstartAddr.first -= 8;
  Kernel->AlternativeSites.insert(Kernel->AlternativeSites.begin(),
                                  {Code + 8, Code + 12});
  EXPECT_TRUE(Unsafe(F, Table));
  Kernel->AlternativeSites.erase(Kernel->AlternativeSites.begin());
  auto Reject = [&](unsigned I, uint32_t W) {
    auto Bad = Words;
    Bad[I] = W;
    SCOPED_TRACE(I);
    EXPECT_TRUE(Unsafe(Lift(Bad), Table));
  };
  Reject(5, 0xf9400529);  // adjacent translation slot
  Reject(6, 0xcb090108);  // subtract instead of adding the two offsets
  Reject(8, 0xb25a6513);  // different linear map
  Reject(15, 0x91002264); // shifted argument, not an unchanged alias
  Reject(16, 0xd4000022); // unrelated HVC immediate
  for (uint32_t Extra : {0xaa1303e3u, 0x2a0303f3u}) {
    // Also passed through x3, or clobbered via w19 before the argument move.
    auto Bad = Words;
    Bad.insert(Bad.begin() + 15, Extra);
    EXPECT_TRUE(Unsafe(Lift(Bad), Table)) << Extra;
  }
}

TEST_F(ModuleJumpTableBudget, AFrameStoreAfterAJoinLetsTheSolveSettle) {
  // The shape of rustc_demangle's hex-nibble iterator.  The join is first read
  // before its other predecessors, which marks the frame base imprecise, so
  // the frame address stored after it escapes; once every predecessor is read
  // the base is exact and nothing escapes.  The loop that follows used to
  // carry both states around until the fixed-point work ran out.
  auto I = fixture(0, false, R"(
        .text
        .globl  module_owner_frame_store_loop
        .type   module_owner_frame_store_loop,@function
module_owner_frame_store_loop:
        movq    %rsp, %rbp
        jb      .Lmodule_owner_frame_store
        jb      .Lmodule_owner_frame_store
        cmpb    $0xf8, %r9b
.Lmodule_owner_frame_store:
        leaq    -0x14(%rbp), %r9
        movq    %r9, -0x28(%rbp)
.Lmodule_owner_frame_store_loop:
        ja      .Lmodule_owner_frame_store_done
        jae     .Lmodule_owner_frame_store_done
        jne     .Lmodule_owner_frame_store_loop
.Lmodule_owner_frame_store_done:
        retq
        .size   module_owner_frame_store_loop, .-module_owner_frame_store_loop
)");
  ASSERT_TRUE(I);
  const auto Without = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Without.AnalysisComplete);
  ASSERT_TRUE(appendFunction(*I, "module_owner_frame_store_loop"));
  const auto With = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  EXPECT_TRUE(With.AnalysisComplete);
  EXPECT_EQ(With.ProtectedRelocationSlots, Without.ProtectedRelocationSlots);
  EXPECT_EQ(With.UnsafeBranches, Without.UnsafeBranches);
}

TEST_F(ModuleJumpTableBudget, MixedWidthStackArgumentsKeepTheirEscape) {
  // Two paths store a scalar and the safe table's address at the same
  // outgoing stack slot, at different widths.  The callee may read either,
  // so the address escapes and the writable table becomes unsafe.
  auto I = fixture(0, false, R"(
        .text
        .globl  module_owner_mixed_width_argument
        .type   module_owner_mixed_width_argument,@function
module_owner_mixed_width_argument:
        subq    $24, %rsp
        testl   %edi, %edi
        je      .Lmodule_owner_mixed_table
        movl    $1, (%rsp)
        jmp     .Lmodule_owner_mixed_call
.Lmodule_owner_mixed_table:
        leaq    .Lmodule_owner_safe_table(%rip), %rax
        movq    %rax, (%rsp)
.Lmodule_owner_mixed_call:
        callq   module_owner_unrelated_pointer_induction
        addq    $24, %rsp
        retq
        .size   module_owner_mixed_width_argument, .-module_owner_mixed_width_argument
)");
  ASSERT_TRUE(I);
  ASSERT_EQ(I->Functions.front().JumpTables.size(), 1u);
  const va_t SafeBranch = I->Functions.front().JumpTables.front().InsnAddr;
  const std::vector<va_t> SafeSlots =
      I->Functions.front().JumpTables.front().SuppressibleRelocationSlots;
  ASSERT_FALSE(SafeSlots.empty());
  const auto Without = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Without.AnalysisComplete);
  ASSERT_EQ(Without.UnsafeBranches.count(SafeBranch), 0u);
  auto Protected = Without.ProtectedRelocationSlots;
  Protected.insert(SafeSlots.begin(), SafeSlots.end());
  auto Unsafe = Without.UnsafeBranches;
  Unsafe.insert(SafeBranch);
  ASSERT_TRUE(appendFunction(*I, "module_owner_mixed_width_argument"));
  const auto With = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  EXPECT_TRUE(With.AnalysisComplete);
  EXPECT_EQ(With.ProtectedRelocationSlots, Protected);
  EXPECT_EQ(With.UnsafeBranches, Unsafe);
}

TEST_F(ModuleJumpTableBudget, AnImpreciseFrameWalkWidensAtOnce) {
  // Nothing reads the frame offsets of an imprecise value that may lie
  // outside the frame, so a loop walking one widens it at the first join
  // rather than gaining an offset a round: each walk adds a few visits to the
  // least budget the module completes with, not one per offset.
  auto I = fixture();
  ASSERT_TRUE(I);
  const auto Baseline = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Baseline.AnalysisComplete);
  const size_t Alone = leastCompletingBudget(*I);
  ASSERT_NE(Alone, SIZE_MAX);
  constexpr size_t Walks = 64;
  for (size_t Index = 0; Index < Walks; ++Index)
    I->Functions.push_back(
        impreciseFrameWalk(0x70000000 + Index * 0x100, I->Image));
  EXPECT_LE(leastCompletingBudget(*I), Alone + Walks * 16);
  const auto Result = pipeline_detail::arbitrateModuleJumpTablesForTesting(
      I->Image, I->Functions);
  ASSERT_TRUE(Result.AnalysisComplete);
  EXPECT_EQ(Result.ProtectedRelocationSlots, Baseline.ProtectedRelocationSlots);
  EXPECT_EQ(Result.UnsafeBranches, Baseline.UnsafeBranches);
}

} // namespace
